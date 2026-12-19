#!/usr/bin/env bash
# Bring WiFi up on the iPhone 4 (BCM4329 over the A4 SDHCI).
#
# Deploys the kernel modules and Apple's firmware (from the private iOS
# export, with a MAC address added to the NVRAM), powers the chip, loads the
# modules in the order the driver needs, associates and runs DHCP. The phone
# must already be booted into Linux with its shell reachable over USB.
#
#   WIFI_SSID="My Network" WIFI_PASS=secret ./wifi-up.sh
#   ./wifi-up.sh -s "My Network" -p secret
#
# The passphrase is only used to derive the PSK on the host and is never
# written to disk here. iw and wpa_supplicant are installed on the phone
# (into RAM) via apk when missing.
set -euo pipefail

PHONE=${PHONE:-10.0.0.2}
PORT=${PORT:-2323}
WORK=${WORK:-$HOME/.cache/phone-bench/n90}
MODS=$WORK/mods
FIRMWARE_DIR=${FIRMWARE_DIR:-$PWD/firmware-out}
N90=$(cd "$(dirname "$0")" && pwd)
TOOLS=$(cd "$N90/../.." && pwd)

SSID=${WIFI_SSID:-}
PASS=${WIFI_PASS:-}
while getopts "s:p:h" opt; do
  case $opt in
    s) SSID=$OPTARG ;;
    p) PASS=$OPTARG ;;
    h) sed -n 2,14p "$0"; exit 0 ;;
    *) exit 2 ;;
  esac
done
[ -n "$SSID" ] && [ -n "$PASS" ] ||
  { echo "need a network: -s SSID -p PASSPHRASE (or WIFI_SSID/WIFI_PASS)" >&2; exit 2; }

# One shell round trip on the phone. The remote shell closes the connection
# when the script ends in "exit", so nc's wait only covers the command itself.
phone() { # wait-seconds [command on stdin]
  local wait=$1
  timeout $((wait + 20)) nc -w "$wait" "$PHONE" "$PORT" | tr -d '\r'
}

log() { echo "== $*"; }

# Files staged into the initramfs by wifi-stage.sh are already on the phone;
# only deploy what is missing.
MODDIR=/tmp
if phone 20 <<'EOF' | grep -q brcmfmac.ko
ls /lib/modules/a4/brcmfmac.ko 2>/dev/null
exit
EOF
then
  log "modules already staged in the initramfs"
  MODDIR=/lib/modules/a4
else
  log "deploy modules"
  (cd "$TOOLS" && ./phone-bench apple-tools --host "$PHONE" --port "$PORT" \
    --from "$MODS" --file cfg80211.ko --file brcmutil.ko --file brcmfmac.ko \
    --file brcmfmac-wcc.ko --file sdhci-s5l8930.ko >/dev/null)
fi

if phone 20 <<'EOF' | grep -q brcmfmac4329-sdio.bin
ls /lib/firmware/brcm/brcmfmac4329-sdio.bin 2>/dev/null
exit
EOF
then
  log "firmware already staged in the initramfs"
  FIRMWARE_MOVE=""
else
  log "stage firmware with a MAC address"
  MACFILE=${MACFILE:-$FIRMWARE_DIR/brcm/mac}
  if [ -f "$MACFILE" ]; then
    MAC=$(cat "$MACFILE")
  else
    MAC=$(printf '02:90:4c:%02x:%02x:%02x' $((RANDOM % 256)) $((RANDOM % 256)) $((RANDOM % 256)))
    echo "$MAC" > "$MACFILE"
  fi
  FW=$(mktemp -d /tmp/wifi-fw.XXXXXX)
  trap 'rm -rf "$FW"' EXIT
  cp "$FIRMWARE_DIR/brcm/brcmfmac4329-sdio.bin" "$FW/brcmfmac4329-sdio.bin"
  cp "$FIRMWARE_DIR/brcm/brcmfmac4329-sdio.txt" "$FW/brcmfmac4329-sdio.txt"
  for key in macaddr il0macaddr; do
    grep -qi "^$key=" "$FW/brcmfmac4329-sdio.txt" ||
      echo "$key=$MAC" >> "$FW/brcmfmac4329-sdio.txt"
  done
  (cd "$TOOLS" && ./phone-bench apple-tools --host "$PHONE" --port "$PORT" \
    --from "$FW" --file brcmfmac4329-sdio.bin --file brcmfmac4329-sdio.txt >/dev/null)
  FIRMWARE_MOVE="mkdir -p /lib/firmware/brcm; mv /tmp/brcmfmac4329-sdio.bin /tmp/brcmfmac4329-sdio.txt /lib/firmware/brcm/"
fi

log "power the chip and load the modules (takes about two minutes)"
loaded=0
for attempt in 1 2; do
  phone 60 <<EOF | tail -4
$FIRMWARE_MOVE
cd $MODDIR
rmmod sdhci_s5l8930 2>/dev/null; sleep 12
rmmod brcmfmac_wcc 2>/dev/null; rmmod brcmfmac 2>/dev/null
grep -q cfg80211 /proc/modules || { insmod cfg80211.ko; insmod brcmutil.ko; }
i2c-probe write 0 0x74 0x58 0x0b
i2c-probe poke 0xbfa00018 0x212; sleep 0.05; i2c-probe poke 0xbfa00018 0x213; sleep 0.3
insmod sdhci-s5l8930.ko
sleep 4
insmod brcmfmac.ko
insmod brcmfmac-wcc.ko
for i in \$(seq 1 50); do [ -e /sys/class/net/wlan0 ] && break; sleep 4; done
[ -e /sys/class/net/wlan0 ] && echo WLAN0-OK || { dmesg | grep -E "brcmf_fwvid|brcmf_attach|download" | tail -3; echo WLAN0-FAILED; }
exit
EOF
  phone 30 <<'EOF' | grep -q WLAN0-OK && { loaded=1; break; }
[ -e /sys/class/net/wlan0 ] && echo WLAN0-OK
exit
EOF
  echo "attempt $attempt: no wlan0, retrying"
done
[ "$loaded" = 1 ] || { echo "wlan0 did not appear" >&2; exit 1; }

log "connect to $SSID"
PSK=$(wpa_passphrase "$SSID" "$PASS" | sed -n 's/^[[:space:]]*psk=\([0-9a-f]*\)$/\1/p')
if ! phone 30 <<'EOF' | grep -q /sbin/wpa_supplicant
command -v wpa_supplicant || true
exit
EOF
then
  log "install iw and wpa_supplicant on the phone"
  (cd "$N90" && python3 -I apk-proxy.py >/tmp/apk-proxy.log 2>&1 &)
  sleep 2
  phone 80 <<'EOF' | tail -2
apk --repository http://10.0.0.1:8000/v3.25/main --repository http://10.0.0.1:8000/v3.25/community --allow-untrusted add iw wpa_supplicant 2>&1 | tail -2
exit
EOF
fi

phone 60 <<EOF | tail -6
mkdir -p /var/run/wpa_supplicant
printf 'ctrl_interface=/var/run/wpa_supplicant\nnetwork={\n\tssid="%s"\n\tpsk=%s\n}\n' "$SSID" "$PSK" > /tmp/wpa.conf
pkill wpa_supplicant; sleep 1
ip link set wlan0 up
(wpa_supplicant -B -i wlan0 -c /tmp/wpa.conf -Dnl80211 >/tmp/wpa.log 2>&1 &)
sleep 20
wpa_cli -i wlan0 status | head -3
udhcpc -i wlan0 -n -q -t 5 2>&1 | tail -2
ip -4 addr show wlan0 | grep inet
exit
EOF
