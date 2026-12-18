#!/usr/bin/env python3
"""Extract the iPhone 4 touch and Wi-Fi firmware from Apple's own iOS image.

The firmware the touch controller and the Wi-Fi chip run is Apple's and is
not redistributed with this project. This script fetches it from the public
iOS 7.1.2 restore image for the iPhone 4 (GSM, iPhone3,1) on Apple's server,
the same way Asahi Linux takes the firmware of a Mac from macOS:

1. Only the root filesystem DMG is read from the IPSW, with HTTP range
   requests, so about 1.1 GB of the 1.2 GB are transferred, and nothing
   else of Apple's ends up on disk.
2. The DMG is decrypted with the published FileVault key of that build.
3. 7-Zip reads the HFS+ volume and pulls out three files: N90.mtprops (touch)
   and the BCM4329 firmware with its NVRAM (Wi-Fi).
4. The touch firmware is taken out of the property list and wrapped in the
   container the apple_z2 driver loads.

Separately, Apple's iBSS for the boot chain (syringe's loadibec) is fetched
from the public iOS 4.1 restore image, also over HTTP range requests; its
size and SHA-256 are pinned.

Output (default ./firmware-out):
  apple/n90-z2.bin              -> /lib/firmware/apple/n90-z2.bin
  brcm/brcmfmac4329-sdio.bin    -> /lib/firmware/brcm/
  brcm/brcmfmac4329-sdio.txt    -> /lib/firmware/brcm/ (add a MAC, see README)
  ibss/iBSS.n90ap               -> next to loadibec, for the boot chain

Needs python3 with `cryptography` (or `pycryptodome`) and 7z (p7zip).
Pass --ipsw FILE to use an IPSW that is already downloaded.
"""

from __future__ import annotations

import argparse
import hashlib
import hmac
import io
import os
import plistlib
import shutil
import struct
import subprocess
import sys
import tempfile
import urllib.request
import zipfile
from pathlib import Path

IPSW_URL = ("https://secure-appldnld.apple.com/iOS7.1/031-4812.20140627.cq6y8/"
            "iPhone3,1_7.1.2_11D257_Restore.ipsw")
ROOTFS = "058-4520-010.dmg"
# The FileVault key of the root filesystem of 11D257, as published on The
# Apple Wiki: 16 bytes AES-128 key, then 20 bytes HMAC-SHA1 key.
ROOTFS_KEY = "38d0320d099b9dd34ffb3308c53d397f14955b347d6a433fe173acc2ced1ae78756b3684"

TOUCH_PLIST = "N90.mtprops"
TOUCH_KEY = "N1F55,1"
TOUCH_SHA256 = "359b6154c8aaffb22eb6e9350be7c718be0bf00fbddbac257e9d10582e62428f"
WIFI_FW = "bachelor.bin"
# syringe's loadibec sends Apple's iBSS after the exploit; it looks for it as
# iBSS.n90ap in the current directory. The chain was verified with the iBSS of
# iOS 4.1 (iBoot-931.18.27); the one inside 7.1.2 is a different build and is
# not known to work, so it comes from that smaller, older IPSW instead.
IBSS = "Firmware/dfu/iBSS.n90ap.RELEASE.dfu"
IBSS_IPSW_URL = ("http://appldnld.apple.com/iPhone4/061-7939.20100908.Lcyg3/"
                 "iPhone3,1_4.1_8B117_Restore.ipsw")
IBSS_SHA256 = "fe45bf803a01277936c77276037c583022d180a4056d7a5a28b03a3fcd58a849"
IBSS_BYTES = 153988
WIFI_NVRAM = ("bachelor-murata.txt", "bachelor-usi.txt")


class RangeFile(io.RawIOBase):
    """A read-only, seekable view of a remote file over HTTP range requests."""

    def __init__(self, url: str):
        self.url = url
        self.pos = 0
        request = urllib.request.Request(url, method="HEAD")
        with urllib.request.urlopen(request, timeout=60) as response:
            self.size = int(response.headers["Content-Length"])
            if response.headers.get("Accept-Ranges", "").lower() != "bytes":
                raise SystemExit("the server does not serve byte ranges; use --ipsw")

    def seekable(self) -> bool:
        return True

    def readable(self) -> bool:
        return True

    def tell(self) -> int:
        return self.pos

    def seek(self, offset: int, whence: int = 0) -> int:
        base = {0: 0, 1: self.pos, 2: self.size}[whence]
        self.pos = max(0, base + offset)
        return self.pos

    def read(self, size: int = -1) -> bytes:
        if self.pos >= self.size:
            return b""
        end = self.size if size < 0 else min(self.size, self.pos + size)
        request = urllib.request.Request(
            self.url, headers={"Range": f"bytes={self.pos}-{end - 1}"})
        with urllib.request.urlopen(request, timeout=120) as response:
            data = response.read()
        self.pos += len(data)
        return data

    def readinto(self, buffer) -> int:
        data = self.read(len(buffer))
        buffer[:len(data)] = data
        return len(data)


def aes_cbc_decrypt(key: bytes, iv: bytes, data: bytes) -> bytes:
    try:
        from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
    except ImportError:
        from Crypto.Cipher import AES  # pycryptodome
        return AES.new(key, AES.MODE_CBC, iv).decrypt(data)
    decryptor = Cipher(algorithms.AES(key), modes.CBC(iv)).decryptor()
    return decryptor.update(data) + decryptor.finalize()


def vfdecrypt(src, dst, key_hex: str, total: int) -> None:
    """Decrypt a FileVault v2 ("encrcdsa") image chunk by chunk.

    Each chunk is AES-128-CBC with its own IV: the first 16 bytes of
    HMAC-SHA1(hmac_key, chunk number as big-endian uint32).
    """
    key = bytes.fromhex(key_hex)
    aes_key, hmac_key = key[:16], key[16:36]
    header = src.read(0x48)
    if header[:8] != b"encrcdsa":
        raise SystemExit("the root filesystem is not a FileVault v2 image")
    blocksize, datasize, dataoffset = struct.unpack(">IQQ", header[52:72])
    src.read(dataoffset - len(header))
    written = 0
    chunk_no = 0
    while written < datasize:
        chunk = src.read(blocksize)
        if len(chunk) < blocksize:
            raise SystemExit("the root filesystem ended early")
        iv = hmac.new(hmac_key, struct.pack(">I", chunk_no), hashlib.sha1).digest()[:16]
        plain = aes_cbc_decrypt(aes_key, iv, chunk)
        keep = min(blocksize, datasize - written)
        dst.write(plain[:keep])
        written += keep
        chunk_no += 1
        if chunk_no % 8192 == 0:
            print(f"\r  decrypted {written >> 20} of {datasize >> 20} MiB", end="", flush=True)
    print(f"\r  decrypted {written >> 20} of {datasize >> 20} MiB")


class Reader:
    """Read sequentially from a zip member in large blocks, with progress."""

    def __init__(self, member, total: int):
        self.member = member
        self.total = total
        self.done = 0
        self.buffer = b""

    def read(self, size: int) -> bytes:
        while len(self.buffer) < size:
            block = self.member.read(4 << 20)
            if not block:
                break
            self.buffer += block
        data, self.buffer = self.buffer[:size], self.buffer[size:]
        self.done += len(data)
        return data


def seven_zip() -> str:
    for name in ("7z", "7za", "7zz"):
        if shutil.which(name):
            return name
    raise SystemExit("7z is missing (install p7zip or 7zip)")


def extract_files(dmg: Path, names: list[str], into: Path) -> None:
    tool = seven_zip()
    listing = subprocess.run([tool, "l", "-slt", str(dmg)], capture_output=True, text=True,
                             check=True).stdout
    # 7-Zip opens the HFS+ volume inside the DMG directly.
    paths = [line[7:] for line in listing.splitlines() if line.startswith("Path = ")]
    wanted = [p for p in paths if Path(p).name in names and "firmware" in p]
    if not wanted:
        raise SystemExit("none of the firmware files found in the root filesystem")
    subprocess.run([tool, "e", "-y", f"-o{into}", str(dmg), *wanted], check=True,
                   stdout=subprocess.DEVNULL)


def z2_container(blob: bytes) -> bytes:
    # apple_z2 firmware file: magic, version 1, command 0, payload size, payload.
    return b"Z2FW" + struct.pack("<III", 1, 0, len(blob)) + blob


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--ipsw", help="a local copy of iPhone3,1_7.1.2_11D257_Restore.ipsw")
    parser.add_argument("--out", default="firmware-out", help="output directory")
    parser.add_argument("--nvram", choices=WIFI_NVRAM, default=WIFI_NVRAM[0],
                        help="Wi-Fi NVRAM variant (Murata or USI module; both work here)")
    parser.add_argument("--keep-dmg", action="store_true", help="keep the decrypted DMG")
    parser.add_argument("--dmg", help="reuse a decrypted root filesystem DMG (from --keep-dmg)")
    args = parser.parse_args()

    out = Path(args.out)
    (out / "apple").mkdir(parents=True, exist_ok=True)
    (out / "brcm").mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix="n90-fw-") as tmp:
        work = Path(tmp)
        ibss_target = out / "ibss" / "iBSS.n90ap"
        if not ibss_target.is_file():
            print(f"reading {IBSS} from {IBSS_IPSW_URL}")
            with zipfile.ZipFile(RangeFile(IBSS_IPSW_URL)) as ipsw:
                ibss = ipsw.read(IBSS)
            if len(ibss) != IBSS_BYTES or hashlib.sha256(ibss).hexdigest() != IBSS_SHA256:
                raise SystemExit("the iBSS of iOS 4.1 does not match the pinned hash")
            ibss_target.parent.mkdir(exist_ok=True)
            ibss_target.write_bytes(ibss)
        if args.dmg:
            dmg = Path(args.dmg)
        else:
            dmg = (out / "rootfs.dmg") if args.keep_dmg else (work / "rootfs.dmg")
            source = open(args.ipsw, "rb") if args.ipsw else RangeFile(IPSW_URL)
            print(f"reading {ROOTFS} from {args.ipsw or IPSW_URL}")
            with zipfile.ZipFile(source) as ipsw:
                with ipsw.open(ROOTFS) as member, open(dmg, "wb") as dst:
                    size = ipsw.getinfo(ROOTFS).file_size
                    vfdecrypt(Reader(member, size), dst, ROOTFS_KEY, size)
            source.close()

        print("extracting the firmware files")
        extract_files(dmg, [TOUCH_PLIST, WIFI_FW, *WIFI_NVRAM], work)

        with open(work / TOUCH_PLIST, "rb") as f:
            props = plistlib.load(f)
        touch = props[TOUCH_KEY]["Constructed Firmware"]
        digest = hashlib.sha256(touch).hexdigest()
        if digest != TOUCH_SHA256:
            print(f"warning: touch firmware sha256 {digest}, expected {TOUCH_SHA256}",
                  file=sys.stderr)
        (out / "apple" / "n90-z2.bin").write_bytes(z2_container(touch))
        shutil.copy(work / WIFI_FW, out / "brcm" / "brcmfmac4329-sdio.bin")
        shutil.copy(work / args.nvram, out / "brcm" / "brcmfmac4329-sdio.txt")

    for path in sorted(p for p in out.rglob("*") if p.is_file()):
        print(f"  {path}  {path.stat().st_size} bytes")
    print("Copy these into /lib/firmware of the phone, or pass the directory to the scripts "
          "with FIRMWARE_DIR=" + str(out.resolve()))
    return 0


if __name__ == "__main__":
    sys.exit(main())
