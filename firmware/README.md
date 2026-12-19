# Firmware

Apple's firmware is not in this repository. `extract-firmware.py` pulls what
the drivers need out of an IPSW you already have (it never ships the IPSW,
and needs 7-Zip and a decrypted DMG for the root filesystem):

- touch controller firmware (`N90.mtprops`), wrapped in the driver's `Z2FW`
  container
- Wi-Fi firmware for the BCM4329 (`brcmfmac4329-sdio.bin`/`.txt`, the Murata
  NVRAM by default)
- `iBSS.n90ap` from the iOS 4.1 IPSW, the image openiBoot's boot chain sends

```sh
./extract-firmware.py --ipsw /path/to/iPhone3,1_7.1.2_11D257_Restore.ipsw
```

The output directory (`firmware-out/` by default) is what `FIRMWARE_DIR`
points at in the other scripts.
