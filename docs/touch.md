# Touchscreen (Nimbus / N1) on the iPhone 4

The panel's touch controller is the Nimbus (`F761586GZCKR`, iFixit: TI `343S0499`).
It runs Apple's own firmware, which has to be uploaded after every power-on, so
Linux touch is a bootloader upload plus a report loop.

Status: works. Under Linux the controller runs Apple's firmware, exposes the
input device "Apple N1 multitouch (iPhone 4)", and a finger produces real
frames (`ABS_MT_POSITION_X/Y`, pressure, size, `BTN_TOUCH`, slots) - first seen
2026-12-18 with `apple_z2` and the init sequence below.

## Wiring (from Apple's N90 device tree, via the reference `n90-touch` tool)

| Function | Where |
|---|---|
| Bus | SPI1, `0x82100000` (kernel driver `spi-s5l8930`) |
| Chip select | GPIO 49, active low |
| Reset | GPIO 20, active low, released as high-Z |
| Attention (ATN) | GPIO 21, active low |
| Power | PMU LDO12: register `0x16`, bit 1 (off at boot) |
| Clock enable | PMU GPIO 0: register `0x50` must read `0x53` |

`i2c-probe` sets the two PMU registers and the GPIO registers are plain
memory writes at `0xbfa00000 + pin * 4` (`0x212` drives low, `0x213` high,
`0x210` high-Z).

## Firmware

Apple's N1 firmware for this phone, key `N1F55,1` of
`/usr/share/firmware/multitouch/N90.mtprops` in the iOS root filesystem. It is
Apple's file and stays out of git; it lives in
`$FIRMWARE_DIR/apple/N90-fw.bin`
(57,880 bytes, version `0x0098`, sha256
`359b6154c8aaffb22eb6e9350be7c718be0bf00fbddbac257e9d10582e62428f`).

How it was obtained, from the public iOS 7.1.2 IPSW (`iPhone3,1_7.1.2_11D257`):

1. The root filesystem DMG (`058-4520-010.dmg`) is decrypted with the key the
   iPhone wiki publishes for this build.
2. `usr/share/firmware/multitouch/N90.mtprops` is extracted from the HFS+
   volume (`7z e`).
3. Its `N1F55,1` plist entry `Constructed Firmware` is the upload payload.

The reference's `extract_firmware.py` (in the ref pool checkout, see below) does
all three steps in one go, including the vfdecrypt block IVs.

## The bring-up tool

The reference checkout `ref-iphone4-linux/kernel/n90-touch` (a local ref-pool
copy, not part of this repo) has `n90-touch.c`, a userspace tool that drives
SPI1, the GPIOs and the PMU through `/dev/mem` and `/dev/i2c-0`, uploads the
firmware and serves touch through uinput. It is plain C for ARM Linux; build
it with any armhf toolchain, e.g. in Debian:

    arm-linux-gnueabihf-gcc -O2 -Wall -static -o n90-touch n90-touch.c

On the phone:

    n90-touch boot <fw.bin>     # upload and start the firmware, one round
    n90-touch serve <fw.bin>    # boot and serve touch as uinput input device

`CONFIG_INPUT_UINPUT=y` is needed for `serve`.

## Where it stands

- Firmware upload: ack `0x4bc1`, controller reports interface version 1,
  family `0x55`, 15x10 sensors, 5000x7500 (0.01 mm) surface.
- `serve` creates "Apple N1 multitouch (iPhone 4)" on `/dev/input/eventN`.
- A finger works: ATN toggles and finger frames arrive. Decoded with the
  reference parser: one contact (id 2, state 4 = moving) with x going
  366 -> 362 -> 356 -> 352 during a left drag, y varying. The coordinates are
  in controller units (0.01 mm surface, 5000 x 7500); the reference tool maps
  them to 640 x 960 screen pixels (Y flipped).
- `apple_z2` used to cover only the MacBook touch bars; see below for the
  N90 support that is now added to it.

## Kernel driver path (apple_z2)

The controller is a plain Z2, so mainline's `drivers/input/touchscreen/apple_z2.c`
is the driver; `kernel-touch-n90.patch` lets it build for `ARCH_S5L8930` and
adds the `apple,s5l8930-touch` compatible. It expects a firmware file in its
own container format (`firmware-name` in the touch node):

| offset | bytes | content |
|---|---|---|
| 0 | 4 | magic `Z2FW` (`0x5746325a` little-endian) |
| 4 | 4 | version, 1 |
| 8 | 4 | load command 0 = init payload, 1 = blob, 2 = calibration |
| 12 | 4 | payload size |
| 16 | n | the payload |

Command 0 sends its payload as one 8-bit SPI transfer followed by a 2-byte ack
read, which is exactly the reference's firmware upload, so the file is Apple's
`Constructed Firmware` blob behind that 16-byte header
(`$FIRMWARE_DIR/apple/n90-z2.bin`, built from
`N90-fw.bin`). Command 2 takes the calibration data from the
`apple,z2-cal-blob` DT property and sends it in 16-bit words, which the A4 SPI
driver does not support (`SPI_BPW_MASK(8)`), so no calibration is done.

What the A4 side needed:

- **GPIO interrupts** (`kernel-gpio-s5l8930.patch`): ATN is GPIO 21 and the
  data only arrives through its interrupt. The pin registers carry the trigger
  mode (bits 3..1: edge/level and polarity, from openiBoot's
  `gpio_register_interrupt`), and the interrupt block has one
  enable/disable/status register per 32 pins at `0x840`/`0x800`/`0x880` and one
  line on the VIC (openiBoot `GPIO_INTERRUPT` `0x74` = VIC3 line 20). Enable and
  disable are write-one strobes that do not read back, so the driver keeps the
  enabled mask itself. Once a pin is armed, register bit 1 is the polarity, not
  the direction, so `get_direction` reports such a pin as an input.
- The touch node replaces the old `spidev` node on SPI1:
  `reset-gpios = <&gpio 20 GPIO_ACTIVE_LOW>`,
  `interrupts-extended = <&gpio 21 IRQ_TYPE_EDGE_FALLING>`,
  `touchscreen-size-x/y = 5000/7500`, `touchscreen-inverted-y`. For raw SPI
  bring-up (`spi-probe dev`, `n90-touch`) put the `spidev@0` node back.
- Power: the controller stays off until userspace turns on PMU LDO12
  (`i2c-probe write 0 0x74 0x16 0x6e`) and the clock gate
  (`i2c-probe write 0 0x74 0x50 0x53`); there is no regulator driver for it yet.

The bootloader does not run the uploaded firmware by itself. After the blob
the driver now does what openiBoot's reference does (`n90_start_firmware()`):
read register `0x10008ffc`, patch four registers when it is not `0x5a020028`,
send `1f 01` for calibration (65 ms), then the execute packet `1d 53 ...`.
Each register write is acknowledged with `0x4ad1`; after the execute packet
ATN is released (pin reads high) and frames arrive. The long-name ack reads
return a 32-bit register value assembled from the mixed byte order the
protocol uses.

All bootloader traffic runs at 83 kHz with the reference's 10 ms chip-select
lead before the first clock.
