#!/usr/bin/env bash
# Start Sxmo on an iPhone 4 that runs Linux with its shell reachable over USB.
#
#   ./sxmo-up.sh dtb     # build run/n90-drm.dtb (simpledrm instead of atoll-lcd)
#   ./sxmo-up.sh         # deploy the image and start Sxmo
#   ./sxmo-up.sh stop    # stop sway and unmount
#
# sway needs a DRM device. The default device tree drives the panel with the
# fbdev-only atoll-lcd driver (SGX 2D), so boot with the DRM tree first:
#   DTB=$WORK/run/n90-drm.dtb ../boot-linux.sh
# The image comes from build-rootfs.sh; it is mounted read-only from /tmp with
# a tmpfs overlay on top, so nothing persists across a reboot.
set -euo pipefail

PHONE=${PHONE:-10.0.0.2}
PORT=${PORT:-2323}
WORK=${WORK:-$HOME/.cache/phone-bench/n90}
HERE=$(cd "$(dirname "$0")" && pwd)
N90=$(cd "$HERE/.." && pwd)
TOOLS=$(cd "$N90/../.." && pwd)

phone() { # wait-seconds, script on stdin (end it with "exit")
  timeout $(($1 + 20)) nc "$PHONE" "$PORT" | tr -d '\r'
}
log() { echo "== $*"; }

make_dtb() {
  local src=$WORK/run/n90-drm.dts
  python3 -I - "$N90/n90.dts" "$src" <<'EOF'
import re, sys
s = open(sys.argv[1]).read()
s = "\n".join(l for l in s.splitlines() if "linux,initrd" not in l) + "\n"
start = s.index("\tdisplay@f700000 {")
end = s.index("\t};\n", start) + 4
s = s[:start] + s[end:]
start = s.index("\t\tsgx-carveout@8000000 {")
end = s.index("\t\t};\n", start) + 5
s = s[:start] + s[end:]
fb = """
		framebuffer@f700000 {
			compatible = "simple-framebuffer";
			reg = <0xf700000 0x258000>;
			width = <0x280>;
			height = <0x3c0>;
			stride = <0xa00>;
			format = "x8r8g8b8";
		};
"""
i = s.index("bootargs", s.index("chosen {"))
i = s.index(";\n", i) + 2
s = s[:i] + fb + s[i:]
open(sys.argv[2], "w").write(s)
EOF
  dtc -q -I dts -O dtb -o "$WORK/run/n90-drm.dtb" "$src"
  echo "$WORK/run/n90-drm.dtb"
}

case ${1:-up} in
  dtb) make_dtb; exit 0 ;;
  stop)
    phone 30 <<'EOF' | tail -3
pkill sway; sleep 2
kill $(ps -o pid,user | awk '$2 == "10000" || $2 == "user" { print $1 }') 2>/dev/null; sleep 1
pkill seatd; pkill udevd; pkill dbus-daemon; sleep 1
# Exiting processes can hold a mount for a moment; retry.
for try in 1 2 3; do
  for m in dev/shm dev/pts dev sys proc run/host-etc run tmp; do umount /mnt/sxmo/$m 2>/dev/null; done
  for m in /mnt/sxmo /mnt/sxmo-ro /mnt/sxmo-rw; do umount $m 2>/dev/null; done
  grep -q " /mnt/sxmo" /proc/mounts || break
  sleep 2
done
grep -q " /mnt/sxmo" /proc/mounts && grep " /mnt/sxmo" /proc/mounts || { rm -f /tmp/sxmo.squashfs; echo stopped; }
exit
EOF
    exit 0 ;;
  up) ;;
  *) sed -n 2,13p "$0"; exit 2 ;;
esac

IMG=$WORK/sxmo/sxmo.squashfs
[ -f "$IMG" ] || { echo "no image, run build-rootfs.sh first" >&2; exit 1; }

phone 20 <<'EOF' | grep -q card0 || { echo "no /dev/dri/card0: boot with DTB=\$WORK/run/n90-drm.dtb (./sxmo-up.sh dtb)" >&2; exit 1; }
ls /dev/dri
exit
EOF

if ! phone 20 <<'EOF' | grep -q MOUNTED
grep -q " /mnt/sxmo " /proc/mounts && echo MOUNTED
exit
EOF
then
  log "deploy image and modules"
  (cd "$TOOLS" && ./phone-bench apple-tools --host "$PHONE" --port "$PORT" \
    --from "$WORK/mods" --file squashfs.ko --file overlay.ko >/dev/null)
  (cd "$TOOLS" && ./phone-bench apple-tools --host "$PHONE" --port "$PORT" \
    --from "$WORK/sxmo" --file sxmo.squashfs >/dev/null)

  log "mount"
  phone 40 <<'EOF' | tail -3
cd /tmp
grep -q squashfs /proc/modules || insmod squashfs.ko
grep -q overlay /proc/modules || insmod overlay.ko
mkdir -p /mnt/sxmo-ro /mnt/sxmo-rw /mnt/sxmo
mount -t squashfs -o loop,ro /tmp/sxmo.squashfs /mnt/sxmo-ro
mount -t tmpfs -o size=64m tmpfs /mnt/sxmo-rw
mkdir -p /mnt/sxmo-rw/upper /mnt/sxmo-rw/work
mount -t overlay overlay -o lowerdir=/mnt/sxmo-ro,upperdir=/mnt/sxmo-rw/upper,workdir=/mnt/sxmo-rw/work /mnt/sxmo
mount -t proc proc /mnt/sxmo/proc
mount -t sysfs sys /mnt/sxmo/sys
mount -t devtmpfs dev /mnt/sxmo/dev
mkdir -p /mnt/sxmo/dev/pts /mnt/sxmo/dev/shm
mount -t devpts devpts /mnt/sxmo/dev/pts
mount -t tmpfs run /mnt/sxmo/run
mount -t tmpfs tmp /mnt/sxmo/tmp
mkdir -p /mnt/sxmo/run/host-etc
mount -o bind,ro /etc /mnt/sxmo/run/host-etc
grep -c /mnt/sxmo /proc/mounts
exit
EOF
fi

log "touch"
# The Nimbus stays unpowered until PMU LDO12 and its clock gate are on;
# apple_z2 then runs Apple's firmware and polls ATN. The firmware is Apple's,
# so it comes from the private iOS export, wrapped in the driver's container
# format (see touch.md).
KO=$WORK/kernel/drivers/input/touchscreen/apple_z2.ko
FIRMWARE_DIR=${FIRMWARE_DIR:-$PWD/firmware-out}
FW_SRC=${FW_SRC:-$FIRMWARE_DIR/apple/N90-fw.bin}
FW=${FW:-$FIRMWARE_DIR/apple/n90-z2.bin}
if [ -f "$KO" ] && [ -f "$FW_SRC" ]; then
  if [ ! -f "$FW" ] || [ "$FW_SRC" -nt "$FW" ]; then
    size=$(stat -c %s "$FW_SRC")
    { printf 'Z2FW\1\0\0\0\0\0\0\0'; printf "\\x%02x\\x%02x\\x%02x\\x%02x" \
        $((size & 255)) $(((size >> 8) & 255)) $(((size >> 16) & 255)) $(((size >> 24) & 255))
      cat "$FW_SRC"; } > "$FW"
  fi
  (cd "$TOOLS" && ./phone-bench apple-tools --host "$PHONE" --port "$PORT" \
    --from "$(dirname "$KO")" --file apple_z2.ko >/dev/null)
  (cd "$TOOLS" && ./phone-bench apple-tools --host "$PHONE" --port "$PORT" \
    --from "$(dirname "$FW")" --file n90-z2.bin >/dev/null)
  phone 40 <<'EOF' | tail -1
mkdir -p /lib/firmware/apple; mv /tmp/n90-z2.bin /lib/firmware/apple/ 2>/dev/null
i2c-probe write 0 0x74 0x16 0x6e >/dev/null
i2c-probe write 0 0x74 0x50 0x53 >/dev/null
i2c-probe poke 0xbfa00050 0x212 >/dev/null; i2c-probe poke 0xbfa00050 0x213 >/dev/null
grep -q apple_z2 /proc/modules || insmod /tmp/apple_z2.ko
grep -q apple_z2 /proc/modules && echo TOUCH
exit
EOF
else
  echo "touch skipped: no apple_z2.ko or firmware" >&2
fi

log "start Sxmo"
phone 30 <<'EOF' | tail -4
pidof sway >/dev/null && echo "sway already running" || {
  (setsid chroot /mnt/sxmo /usr/local/bin/sxmo-session </dev/null >/dev/null 2>&1 &)
  sleep 15
}
pidof sway seatd udevd | tr ' ' '\n' | wc -l
tail -5 /mnt/sxmo/var/log/sxmo-session.log
exit
EOF
