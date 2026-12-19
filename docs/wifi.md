# WiFi (BCM4329 on SDIO) on the iPhone 4

The WiFi chip is a Broadcom BCM4329 on the A4's SDIO bus. Mainline
`brcmfmac` drives it once the chip is powered, the bus enumerates it, and
Apple's firmware is loaded.

Status: works fully. The chip enumerates, `brcmfmac` downloads Apple's
firmware, `wlan0` appears, and the phone associates (`wpa_supplicant`), gets a
DHCP lease and reaches the internet. `brcmfmac`, `cfg80211`, `brcmutil` and the
host driver `sdhci-s5l8930` are modules loaded by hand (a built-in `brcmfmac`
once kept the phone from finishing its boot).

## Wiring

| Function | Where | How it was found |
|---|---|---|
| SDIO host | SDHCI at `0x80000000`, PMGR gate `0x24` (`0xbf1010a0`), IRQ 38 = VIC1 line 6 | openiBoot `plat-a4/sdio.c`/`sdio.h` (same register map as SDHCI); caps `0x69a530b0` read on the phone |
| Chip power | PMU GPIO 8, register `0x58`: bit 1, `0x09` -> `0x0b` | n90-wifi reference |
| WL_REG_ON | GPIO 6 (`0xbfa00018`): drive low 12 ms, high, wait 150 ms | n90-wifi reference; schematic `WLAN_RESET_L` = AP GPIO 6 |
| Chip | SDIO `02d0:4329`, functions 1-3 | bus scan on the phone |
| Clock | PMGR gate, 25 MHz max | caps read on the phone |

GPIO register convention (openiBoot `plat-a4/gpio.c`): one register per pin at
`0xbfa00000 + pin * 4`, `0x212` drives low, `0x213` high, `0x210` high-Z.

## Kernel side

`kernel-a4-sdio.patch` adds `sdhci-s5l8930`, a thin SDHCI platform driver (the
block is a standard SDHCI 3.00) that enables the PMGR gate. Three things are
needed before a card is detected, all from the n90-wifi reference:

- advertise 3.3 V (`ocr_avail`) when the device tree has no regulator,
- work around the core asking for a 0 Hz clock on a powered card
  (`set_clock`: use `f_max` instead) - without it the chip never answers CMD5,
- `SDHCI_QUIRK2_NO_1_8_V` and a 25 MHz `f_max`.

Device tree: `mmc@80000000` with `reg = <0x80000000 0x100>, <0xbf1010a0 0x04>`
and `interrupts = <6>` on VIC1.

The host driver has module parameters for bring-up experiments: `pio=1`
(no DMA), `one_bit=1`, `fmax=<Hz>` (default 12 MHz) and `hs=1`.

Two core changes are needed for this card (both in `kernel-a4-sdio.patch`):

- it has no function CIS, so `max_blksize` stays 0 and byte mode transfers
  nothing: `sdio_cis.c` falls back to 512,
- byte mode transfers longer than the function's block size (64) fail with a
  CRC error (`68:-110 72:-84 76:-84 ...`, measured), so `quirks.h` sets
  `MMC_QUIRK_BLKSZ_FOR_BYTE_MODE` for `02d0:4329`; the core then moves large
  chunks as blocks. Without it a 256 KB firmware takes minutes in 64 byte
  pieces; with it, well under a second.

`kernel-brcmfmac-bcm4329.patch` adapts `brcmfmac` to this Sonics-era chip and
its 2013 firmware (found by tracing the failures, not taken from a reference):

- `bcmsdh.c`: `brcmf_sdiod_ramrw` reset `sdaddr` to 0 after the first chunk, so
  every later chunk landed on the same address; the probe error path no longer
  removes a bus that `brcmf_sdio_probe()` already freed,
- `chip.c`: RAM size `0x48000` (the SOCRAM core is rev 1 and unreadable by the
  generic code); **do not read `capabilities_ext`** - the Sonics chip has no such
  register and reading it leaves every later backplane access in error,
- `cfg80211.c`: BSS info version 108 (only the trailing `SNR` is missing);
  `per_chan_info` and the frameburst command are rejected by the firmware and
  must not fail the interface,
- `common.c`: the scan channel/unassoc time commands are rejected too,
- `fweh.c`: the firmware tags its interface events (`PSK_SUP`, `SET_SSID`,
  `ROAM`) with bsscfg index `0xff`; the driver now maps that to the primary
  interface instead of dropping the events,
- `cfg80211.c`: after a PSK-offloaded connection the driver reports the port
  as authorized (`cfg80211_port_authorized`), without which
  `wpa_supplicant` waits for its handshake and drops the link again.

`brcmfmac-wcc.ko` (the vendor module) has to be loaded after `brcmfmac.ko`,
otherwise `brcmf_attach` fails with `brcmf_fwvid_attach failed`.

## Firmware

Apple's BCM4329 firmware and NVRAM come from the same decrypted iOS rootfs as
the touch firmware: `usr/share/firmware/wifi/4329b1/bachelor.bin` (4.221.54.30),
`bachelor-murata.txt` / `bachelor-usi.txt` (NVRAM; they differ in `boardtype`
and `rxpo2g`). They are kept in `$FIRMWARE_DIR/brcm/`
and installed as `/lib/firmware/brcm/brcmfmac4329-sdio.bin` / `.txt`.

The NVRAM carries no MAC address and the firmware then refuses to start
(`Failed to init wireless side, err: 21` on its console). Append
`macaddr=` and `il0macaddr=` lines (a locally administered address) to the
installed `.txt`.

## Bringing it up

    WIFI_SSID="SSID" WIFI_PASS="passphrase" ./wifi-up.sh

`wifi-up.sh` deploys the modules and the firmware (appending a MAC address to
the NVRAM; the MAC is kept in `$FIRMWARE_DIR/brcm/mac`), powers the
chip, loads the modules in order, associates and runs DHCP. `iw` and
`wpa_supplicant` are installed into RAM via `apk-proxy.py` when missing.

What it does, by hand:

    phone-bench apple-tools --from ~/.cache/phone-bench/n90/mods \
        --file cfg80211.ko --file brcmutil.ko --file brcmfmac.ko \
        --file brcmfmac-wcc.ko --file sdhci-s5l8930.ko
    # on the phone, after powering the chip (below):
    insmod cfg80211.ko; insmod brcmutil.ko; insmod sdhci-s5l8930.ko
    insmod brcmfmac.ko; insmod brcmfmac-wcc.ko
    ip link set wlan0 up
    wpa_supplicant -B -i wlan0 -c /tmp/wpa.conf -Dnl80211
    udhcpc -i wlan0

`brcmfmac-wcc.ko` has to be loaded right after `brcmfmac.ko`: the firmware
callback asks for it, and a missing `modprobe` on the phone cannot load it
later. The firmware download and `brcmf_attach` take about two minutes.

To keep the modules and firmware on the phone across boots, stage them into
the initramfs before the kernel build: `./wifi-stage.sh`, then rebuild
`zImage`. Afterwards `/lib/modules/a4`, `/lib/firmware/brcm` and the
`wifi-load` helper (powers the chip, loads the modules) are in the image, and
`wifi-up.sh` skips the deployment and goes straight to connecting.

The chip must be powered first (PMU `0x58` = `0x0b`, WL_REG_ON pulse) - the
state survives a kexec, since kexec resets no hardware, but not a real reboot.
Boot from DFU rather than kexec after a WiFi session: kexec hangs once the SDIO
host was active, even with the chip powered off again.
