# iphone4-linux

Linux and Sxmo on the **iPhone 4** (`N90AP`, Apple A4 / S5L8930), booted through
[openiBoot](https://github.com/archeYR/openiBoot) instead of iOS.

This is the source and build material behind the releases: the kernel patches
and device tree, the freestanding initramfs, the Sxmo userland and the tooling
that talks to the phone.

## What works

- openiBoot boots a mainline-style ARM Linux kernel from SecureROM DFU
  (limera1n) or from a running openiBoot console.
- Display through a DRM/KMS driver on the SGX535 (Sway renders with the
  pixman renderer), framebuffer fallback.
- Touchscreen (Apple's N1 controller, firmware extracted from your own IPSW).
- Wi-Fi (BCM4329, SDIO) with the firmware from your own IPSW.
- Buttons (home, power, volume, ringer), PMU (backlight, ADC, battery, USB
  power), accelerometer.
- Sxmo (Sway/Swaybar) from a squashfs image that runs entirely from RAM.

Battery calibration, power management (cpuidle) and a few peripheral drivers
are still work in progress.

## Hardware

- iPhone 4 (`N90AP`, A4), with its USB cable.
- A host with a USB port and `arm-none-eabi-` tools.

Apple firmware (iBSS, touch, Wi-Fi) is **not** part of this repository or of
the releases: it is Apple's. `firmware/extract-firmware.py` pulls what is
needed out of an IPSW you already have.

## Layout

| Path | Content |
|---|---|
| `kernel/patches/` | kernel drivers and fixes (GPIO, SDIO, SPI, I2C/PMU, touch, brcmfmac, SGX 2D console) |
| `kernel/n90.dts` | device tree for `s5l8930-apple-n90` |
| `kernel/kernel-fragment.config` | kernel options the boot relies on |
| `kernel/initramfs-devnodes.list` | `/dev` entries for the built-in initramfs |
| `initramfs/init.c` | freestanding init: configures every netdev, serves a shell on 2323 |
| `initramfs/kexec-boot.c` | `/sbin/kexec-boot`: loads a new zImage + DTB from the running kernel |
| `initramfs/apk-proxy.py` | host-side HTTP proxy so `apk` in the phone chroot reaches the Alpine CDN |
| `tools/boot-linux.sh` | the whole chain up to a shell: DFU → limera1n → openiBoot → upload → jump |
| `tools/stub.S` | 20-byte entry stub: `r0=0, r1=0, r2=DTB`, jump to the zImage |
| `tools/wifi-up.sh`, `tools/wifi-stage.sh` | Wi-Fi end to end, or staged into an initramfs |
| `tools/i2c-probe.c`, `tools/spi-probe.c` | `/dev/mem` register probes for the A4 buses |
| `tools/build-openiboot.sh` | builds openiBoot at a pinned commit |
| `tools/build-syringe-payloads.sh` | assembles syringe's limera1n shellcode at a pinned commit |
| `sxmo/build-rootfs.sh` | builds the Sxmo squashfs image |
| `sxmo/sxmo-up.sh` | deploys, mounts, starts and stops it on the phone |
| `docs/touch.md`, `docs/wifi.md` | wiring and driver notes for the touchscreen and Wi-Fi |

## Firmware

Extract from an IPSW you own into `firmware-out/`:

```sh
firmware/extract-firmware.py --ipsw iPhone3,1_7.1.2_11D257_Restore.ipsw
```

The scripts read `FIRMWARE_DIR` (default `./firmware-out`):

- Wi-Fi: `brcm/brcmfmac4329-sdio.bin`, `brcm/brcmfmac4329-sdio.txt`
  (and `brcm/mac` with your device's MAC address, or pass `MACFILE=`)
- Touch: `apple/n90-z2.bin`
- iBSS: `ibss/iBSS.n90ap`

## Build

1. **Kernel**: the `apple-n90` work of
   [archeYR/linux](https://github.com/archeYR/linux), configured with
   `s5l8930_defconfig`, built with `arm-none-eabi-`. Apply the patches in
   `kernel/patches/` (each header explains what it adds), use `kernel/n90.dts`
   and merge `kernel/kernel-fragment.config`. The zImage is loaded at
   `0x04000000`: the decompressor rounds its own address down to 128 MiB for
   `PHYS_OFFSET`, and anything above loses half of the 512 MiB of RAM.

   ```sh
   git apply kernel/patches/*.patch
   ./scripts/config --set-str INITRAMFS_SOURCE "$PWD/rootfs $PWD/kernel/initramfs-devnodes.list"
   make ARCH=arm CROSS_COMPILE=arm-none-eabi- olddefconfig
   make ARCH=arm CROSS_COMPILE=arm-none-eabi- -j"$(nproc)" zImage
   ```

2. **Rootfs**: an Alpine armhf rootfs (3.25) with `initramfs/init.c` as
   `/init`, built static (`arm-none-eabi-gcc -marm -march=armv7-a
   -mfloat-abi=soft -nostdlib -static -O2 -ffreestanding -fno-builtin-memset
   -fno-pie -no-pie -Wl,-Ttext=0x10000`) and `kexec-boot.c` as
   `/sbin/kexec-boot`. The kernel brings `usb0` up from
   `ip=10.0.0.2:10.0.0.1::255.255.255.0::usb0:off`.

3. **Boot**: put the phone in DFU (Power+Home ~10 s until the screen is
   black, release Power, hold Home ~10 s more) and run `tools/boot-linux.sh`
   with `WORK` pointing at your build directory. It ends in a shell on
   `10.0.0.2:2323`.

4. **Sxmo**: `sxmo/build-rootfs.sh`, then `sxmo/sxmo-up.sh dtb` for the DRM
   device tree, boot it, and `sxmo/sxmo-up.sh` to mount and start the session.
   `sxmo/sxmo-up.sh stop` leaves it.

With [phone-bench](https://github.com/JumpLink/phone-bench) the same chain is
one command per stage (`phone-bench apple-boot --stage … --exploit`,
`phone-bench apple-kexec --zimage … --dtb … --stub … --exploit`) instead of the
script.

## Made with AI

Most of the code here was written by AI agents: Claude (Anthropic) did most of the building and
debugging, and models from other providers, run through [OpenCode](https://opencode.ai), took over
searching, reading and smaller tasks. Every result was checked on the phone itself, but the
patches have had no independent human review: read them before you rely on them.

## Credits

This stands on the work of others:

- [kpoxo6op/iphone4-linux](https://github.com/kpoxo6op/iphone4-linux) and
  [archeYR/linux](https://github.com/archeYR/linux) (`apple-n90`): the A4
  platform support that most of the kernel patches build on.
- [openiBoot](https://github.com/archeYR/openiBoot) and
  [syringe](https://github.com/archeYR/syringe): the bootloader and the
  limera1n payload.
- [Sxmo](https://sxmo.org) and [postmarketOS](https://postmarketos.org): the
  mobile userland.

## Licensing

- The kernel patches, the device tree and the initramfs code are
  kernel-derived and under **GPL-2.0** (see `LICENSE`).
- openiBoot and syringe are **GPL-3.0**; the releases include binaries built
  from their pinned sources, and `tools/build-*.sh` fetch and build them.
- Sxmo is **AGPL-3.0**; the Sxmo image is built by `sxmo/build-rootfs.sh`.
- Apple's firmware is not distributed here.
