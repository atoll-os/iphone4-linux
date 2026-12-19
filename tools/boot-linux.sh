#!/usr/bin/env bash
# Boot Linux on the iPhone 4 (N90AP) and open the bring-up shell.
#
# Full chain: wait for fresh DFU, run the limera1n exploit via loadibec, load
# openiBoot, upload kernel + DTB + entry stub over the OiBC console, jump, then
# wait for the USB Ethernet gadget and connect to the shell on port 2323.
#
# The decompressor derives PHYS_OFFSET from where the zImage runs (pc rounded
# down to 128 MiB, CONFIG_AUTO_ZRELADDR) and the kernel ignores all RAM below
# it. A zImage at 0x10000000 therefore cost half of the 512 MiB ("OF: fdt:
# Ignoring memory range 0x0 - 0x10000000"); at 0x04000000 the kernel starts at
# 0x8000 and sees all of it. openiBoot itself only occupies 0x0-0x70000 and
# its heap from 0x06200000, so the upload lands between the two, clear of the
# decompressed image (~27 MiB from 0x8000). The initramfs stays built in
# (CONFIG_INITRAMFS_SOURCE).
#
# Everything the chain needs lives in $WORK (default /tmp/opencode/n90):
#   kernel/arch/arm/boot/zImage   kernel with the bring-up initramfs built in
#   run/n90-builtin.dtb          device tree without initrd properties  (override with DTB=)
#   run/stub.bin                 20-byte entry stub (from stub.S)
#   run/loadibec, ref/openiboot-archeyr.bin, OiBC/oibc
# The host side of the interface is a NetworkManager profile with 10.0.0.1/24.
set -u
WORK="${WORK:-/tmp/opencode/n90}"
PHONE_BENCH=${PHONE_BENCH:-phone-bench}
cd "$WORK/run"

# The initramfs is built into the zImage, so an init.c edit only reaches the
# phone after rebuilding both; a stale init once booted for days unnoticed.
SRC_DIR="$(cd "$(dirname "$0")/.." && pwd)"
for pair in "initramfs/init.c:init" "initramfs/kexec-boot.c:sbin/kexec-boot" \
            "tools/i2c-probe.c:sbin/i2c-probe" "tools/spi-probe.c:sbin/spi-probe"; do
  src="$SRC_DIR/${pair%%:*}" bin="$WORK/userland/rootfs/${pair#*:}"
  if [ "$src" -nt "$bin" ] || [ "$bin" -nt "$WORK/kernel/arch/arm/boot/zImage" ]; then
    echo "${pair%%:*} is newer than rootfs/${pair#*:}, or that newer than the zImage:"
    echo "rebuild it (arm-none-eabi-gcc -Os -march=armv7-a -marm -ffreestanding"
    echo "-fno-builtin -nostdlib -static), install it into userland/rootfs, rebuild zImage"
    exit 1
  fi
done

if ! LANGUAGE=C "$PHONE_BENCH" apple-status --json \
    | python3 -c 'import json,sys; sys.exit(0 if any(d["state"]=="dfu" for d in json.load(sys.stdin)["devices"]) else 1)'; then
  LANGUAGE=C "$PHONE_BENCH" apple-watch --until fresh_dfu --wait-timeout 1800 || exit 0
fi

echo "== loadibec"
gdb -batch -ex run --args "$WORK/syringe/utilities/loadibec" "$WORK/ref/openiboot-archeyr.bin" 2>&1 \
  | grep -aE "detected|injected|Loaded payload|Starting transfer|Uploaded|error|Failed|No stack" \
  | tail -n 10

for i in $(seq 1 30); do
  lsusb | grep -q "0525:1280" && { echo "openiBoot USB after ${i}s"; break; }
  sleep 1
done
lsusb | grep -i "0525:1280" || { echo "openiBoot USB not found"; exit 1; }

echo "== upload kernel, dtb, stub and jump"
# The openiBoot console parses only the first line of each USB packet and
# drops the rest, so commands sent back to back get garbled or eaten as file
# data. One command per oibc session, with time for the device to digest it.
# stdin stays open during the settle time: on EOF oibc can exit mid-upload.
cd "$WORK/OiBC"
pkill -x oibc 2>/dev/null && sleep 1
oib_send() { # command, settle seconds, timeout seconds
  { printf '%s\n' "$1"; sleep "$2"; } | timeout "$3" ./oibc >> "$WORK/run/oibc-linux.log" 2>&1
  pkill -x oibc 2>/dev/null
  sleep 2
}
: > "$WORK/run/oibc-linux.log"
# The USB console appears before openiBoot has finished initialising; a file
# sent then is lost. Wait until a command is actually executed.
for i in $(seq 1 12); do
  { printf 'echo oibready\n'; sleep 4; } | timeout 20 ./oibc > "$WORK/run/oibc-ready.log" 2>&1
  pkill -x oibc 2>/dev/null
  grep -aq "ACM: Done" "$WORK/run/oibc-ready.log" && { echo "openiBoot console ready"; break; }
  sleep 2
done
grep -aq "ACM: Done" "$WORK/run/oibc-ready.log" || { echo "openiBoot console does not answer"; exit 1; }
oib_send "!$WORK/kernel/arch/arm/boot/zImage@0x04000000" 25 240
oib_send "!${DTB:-$WORK/run/n90-builtin.dtb}@0x0f000000" 6 60
oib_send "!$WORK/run/stub.bin@0x0d000000" 6 60
oib_send "go 0x0d000000" 15 60

echo "== wait for the USB Ethernet gadget"
# The interface of the phone's gadget, not any other Ethernet-like device:
# find the 0525:a4a2 USB device, then the netdev under one of its interfaces.
iface=""
for i in $(seq 1 60); do
  oib=""
  for d in /sys/bus/usb/devices/*; do
    [ "$(cat "$d/idVendor" 2>/dev/null)" = 0525 ] && [ "$(cat "$d/idProduct" 2>/dev/null)" = a4a2 ] && oib=$(basename "$d") && break
  done
  if [ -n "$oib" ]; then
    for n in /sys/bus/usb/devices/"$oib":*/net/*; do
      [ -e "$n" ] && iface=$(basename "$n") && break 2
    done
  fi
  sleep 1
done
if [ -z "$iface" ]; then
  echo "no USB Ethernet interface appeared"
  lsusb | grep -iE "05ac|0525" || echo "no USB device"
  exit 1
fi
echo "interface: $iface"
grep -aE "File length|sendfile|Jumping|Booting|error|failed|Error" "$WORK/run/oibc-linux.log" | tail -n 12
ip link show "$iface" | head -n 1
sleep 2

echo "== shell over TCP"
python3 - <<'PY'
import socket, time
for attempt in range(10):
    try:
        s = socket.create_connection(("10.0.0.2", 2323), timeout=3)
        break
    except OSError as exc:
        print("attempt", attempt + 1, exc)
        time.sleep(2)
else:
    raise SystemExit("could not connect to 10.0.0.2:2323")
s.sendall(b"uname -a; id; cat /proc/version; ip addr 2>/dev/null || ifconfig -a\n")
s.settimeout(4)
data = b""
deadline = time.time() + 8
while time.time() < deadline:
    try:
        part = s.recv(4096)
    except socket.timeout:
        break
    if not part:
        break
    data += part
print(data.decode("utf-8", "replace"))
s.close()
PY
