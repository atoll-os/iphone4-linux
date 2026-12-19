#!/usr/bin/env bash
# Stage the WiFi modules, firmware and a load helper into the initramfs rootfs.
#
# The initramfs is built into the kernel (CONFIG_INITRAMFS_SOURCE), so after
# this and a kernel rebuild the phone boots with everything WiFi needs already
# in place: the modules under /lib/modules/a4, Apple's firmware under
# /lib/firmware/brcm (with the MAC address) and `wifi-load` to power the chip
# and load the modules in the right order. Staging is idempotent.
#
#   ./wifi-stage.sh [rootfs dir]
#
# The firmware and the MAC come from $FIRMWARE_DIR (firmware/extract-firmware.py).
# and never enter git.
set -euo pipefail

WORK=${WORK:-$HOME/.cache/phone-bench/n90}
FIRMWARE_DIR=${FIRMWARE_DIR:-$PWD/firmware-out}
ROOT=${1:-$WORK/userland/rootfs}
MODS=$WORK/mods

[ -d "$ROOT" ] || { echo "no rootfs at $ROOT" >&2; exit 1; }
for mod in cfg80211 brcmutil brcmfmac brcmfmac-wcc sdhci-s5l8930; do
  [ -f "$MODS/$mod.ko" ] || { echo "missing $MODS/$mod.ko" >&2; exit 1; }
done
[ -f "$FIRMWARE_DIR/brcm/brcmfmac4329-sdio.bin" ] && [ -f "$FIRMWARE_DIR/brcm/brcmfmac4329-sdio.txt" ] ||
  { echo "Apple's Wi-Fi firmware is not in $FIRMWARE_DIR; run firmware/extract-firmware.py" >&2; exit 1; }

# One MAC for the phone: created once, then reused by wifi-up.sh as well.
MACFILE=${MACFILE:-$FIRMWARE_DIR/brcm/mac}
if [ -f "$MACFILE" ]; then
  MAC=$(cat "$MACFILE")
else
  MAC=$(printf '02:90:4c:%02x:%02x:%02x' $((RANDOM % 256)) $((RANDOM % 256)) $((RANDOM % 256)))
  echo "$MAC" > "$MACFILE"
fi

mkdir -p "$ROOT/lib/modules/a4" "$ROOT/lib/firmware/brcm" "$ROOT/usr/local/bin"
for mod in cfg80211 brcmutil brcmfmac brcmfmac-wcc sdhci-s5l8930; do
  cp "$MODS/$mod.ko" "$ROOT/lib/modules/a4/"
done

cp "$FIRMWARE_DIR/brcm/brcmfmac4329-sdio.bin" "$ROOT/lib/firmware/brcm/brcmfmac4329-sdio.bin"
cp "$FIRMWARE_DIR/brcm/brcmfmac4329-sdio.txt" "$ROOT/lib/firmware/brcm/brcmfmac4329-sdio.txt"
for key in macaddr il0macaddr; do
  grep -qi "^$key=" "$ROOT/lib/firmware/brcm/brcmfmac4329-sdio.txt" ||
    echo "$key=$MAC" >> "$ROOT/lib/firmware/brcm/brcmfmac4329-sdio.txt"
done

cat > "$ROOT/usr/local/bin/wifi-load" <<'EOF'
#!/bin/sh
# Power the BCM4329 and load its modules (staged by wifi-stage.sh).
# Firmware: /lib/firmware/brcm/brcmfmac4329-sdio.{bin,txt}. Takes ~2 minutes.
mods=/lib/modules/a4
[ -e /sys/class/net/wlan0 ] && { echo "wlan0 already there"; exit 0; }
i2c-probe write 0 0x74 0x58 0x0b
i2c-probe poke 0xbfa00018 0x212; sleep 0.05; i2c-probe poke 0xbfa00018 0x213; sleep 0.3
grep -q cfg80211 /proc/modules || { insmod $mods/cfg80211.ko; insmod $mods/brcmutil.ko; }
insmod $mods/sdhci-s5l8930.ko
sleep 4
insmod $mods/brcmfmac.ko
insmod $mods/brcmfmac-wcc.ko
for i in $(seq 1 50); do [ -e /sys/class/net/wlan0 ] && break; sleep 4; done
[ -e /sys/class/net/wlan0 ] && ip link set wlan0 up && echo "wlan0 ready" ||
  { dmesg | grep -E "brcmf_fwvid|brcmf_attach|download" | tail -3; echo "wlan0 did not appear"; }
EOF
chmod +x "$ROOT/usr/local/bin/wifi-load"

echo "staged into $ROOT:"
ls -l "$ROOT/lib/modules/a4" "$ROOT/lib/firmware/brcm" | sed -n '2,20p' | cut -c30-
