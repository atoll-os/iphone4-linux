#!/usr/bin/env bash
# Build the Sxmo (sway) userland for the iPhone 4 as one squashfs image.
#
# Alpine armhf packages are installed on the host: a user namespace provides
# the fake root for apk, binfmt + qemu-arm-static runs the ARM binaries. The
# result is mounted read-only on the phone under a tmpfs overlay (sxmo-up.sh).
#
#   ./build-rootfs.sh            # -> $WORK/sxmo/sxmo.squashfs
#
# There is no GPU driver for the SGX535 3D core, so sway renders with pixman.
# wlroots still links libEGL and libGLESv2; those are replaced by stubs that
# never get called, which drops Mesa and LLVM (~210 MB) from the image.
set -euo pipefail

WORK=${WORK:-$HOME/.cache/phone-bench/n90}
OUT=$WORK/sxmo
HERE=$(cd "$(dirname "$0")" && pwd)
ALPINE=${ALPINE:-v3.25}
MINI=$WORK/dl/alpine-minirootfs-3.25.1-armhf.tar.gz

PACKAGES=(
  sxmo-utils sway seatd eudev dbus jq
  foot bemenu wvkbd swaybg swayidle wl-clipboard wlr-randr wob wtype grim
  lisgd superd inotify-tools brightnessctl dunst evtest wlopm
  font-dejavu font-dejavu-sans-mono-nerd
  iw wpa_supplicant dropbear
)

[ -f "$MINI" ] || { echo "missing $MINI" >&2; exit 1; }
command -v mksquashfs >/dev/null || { echo "needs mksquashfs (squashfs-tools)" >&2; exit 1; }
[ -e /proc/sys/fs/binfmt_misc/qemu-arm ] || { echo "needs binfmt for qemu-arm" >&2; exit 1; }

# Run a command as fake root inside one of the build trees.
in_root() { # dir command...
  local dir=$1; shift
  unshare -r chroot "$dir" /usr/bin/env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root \
    /bin/sh -c "$*"
}

fresh_root() { # dir
  rm -rf "$1"
  mkdir -p "$1"
  tar xzf "$MINI" -C "$1"
  cp /etc/resolv.conf "$1/etc/resolv.conf"
  printf 'https://dl-cdn.alpinelinux.org/alpine/%s/main\nhttps://dl-cdn.alpinelinux.org/alpine/%s/community\n' \
    "$ALPINE" "$ALPINE" > "$1/etc/apk/repositories"
}

mkdir -p "$OUT"
ROOT=$OUT/root
BUILD=$OUT/build

echo "== install ${#PACKAGES[@]} packages"
fresh_root "$ROOT"
in_root "$ROOT" "apk add -q ${PACKAGES[*]}" 2>&1 | grep -vE '^ +\*|^\(' || true

echo "== build the EGL/GLES stubs"
if ! [ -x "$BUILD/usr/bin/gcc" ]; then
  fresh_root "$BUILD"
  in_root "$BUILD" "apk add -q gcc musl-dev"
fi
mkdir -p "$BUILD/stub"
syms=$(nm -D --undefined-only "$ROOT"/usr/lib/libwlroots-*.so | awk '{print $2}')
{ for s in $(grep '^egl[A-Z]' <<<"$syms"); do echo "long $s(void) { return 0; }"; done; } > "$BUILD/stub/egl.c"
{ for s in $(grep '^gl[A-Z]' <<<"$syms"); do echo "long $s(void) { return 0; }"; done; } > "$BUILD/stub/gles.c"
in_root "$BUILD" "cd /stub &&
  gcc -O2 -shared -fPIC -nostdlib -Wl,-soname,libEGL.so.1 -o libEGL.so.1 egl.c &&
  gcc -O2 -shared -fPIC -nostdlib -Wl,-soname,libGLESv2.so.2 -o libGLESv2.so.2 gles.c"

echo "== drop Mesa, LLVM and what a 3.5\" screen does not need"
L=$ROOT/usr/lib
rm -f "$L"/libEGL.so.1* "$L"/libGLESv2.so.2* "$L"/libGLESv1_CM.so* "$L"/libgallium-*.so \
  "$L"/libLLVM.so* "$L"/libSPIRV-Tools*.so* "$L"/gbm/dri_gbm.so
cp "$BUILD/stub/libEGL.so.1" "$BUILD/stub/libGLESv2.so.2" "$L/"
S=$ROOT/usr/share
rm -rf "$S"/icons/Adwaita "$S"/backgrounds/sway "$S"/doc "$S"/man "$S"/info
find "$S/fonts/dejavu-sans-mono-nerd" -type f ! -name 'DejaVuSansMNerdFont-Regular.ttf' \
  ! -name 'DejaVuSansMNerdFont-Bold.ttf' -delete
find "$S/fonts/dejavu" -type f ! -name 'DejaVuSans.ttf' ! -name 'DejaVuSans-Bold.ttf' \
  ! -name 'DejaVuSansMono.ttf' ! -name 'DejaVuSansMono-Bold.ttf' -delete
find "$S/terminfo" -type f ! -name 'foot*' ! -name 'linux' ! -name 'vt100' ! -name 'xterm*' -delete
rm -rf "$ROOT"/var/cache/apk/*

echo "== device profile and session"
install -Dm755 "$HERE/sxmo_deviceprofile_apple,n90.sh" "$ROOT/usr/local/bin/sxmo_deviceprofile_apple,n90.sh"
install -Dm755 "$HERE/sxmo-session" "$ROOT/usr/local/bin/sxmo-session"
echo n90 > "$ROOT/etc/hostname"
# The network monitor reads NetworkManager (nmcli), which the image does not
# carry: it exits at once and superd restarts it forever, which kept the
# single A8 core busy. Without nmcli it now idles.
cat > "$ROOT/usr/local/bin/sxmo_networkmonitor_idle.sh" <<'EOF'
#!/bin/sh
command -v nmcli >/dev/null && exec sxmo_networkmonitor.sh
exec sleep 2147483647
EOF
chmod 755 "$ROOT/usr/local/bin/sxmo_networkmonitor_idle.sh"
sed -i 's|^ExecStart=.*|ExecStart=/usr/local/bin/sxmo_networkmonitor_idle.sh|' \
  "$ROOT/usr/share/superd/services/sxmo_networkmonitor.service"
# bonsaid is not in Alpine and conky is not installed: the start hook would
# have superd fail on them at every session start. Start them only if present.
H=$ROOT/usr/share/sxmo/default_hooks/sxmo_hook_start.sh
sed -i -e 's|^\(\s*\)superctl start bonsaid$|\1command -v bonsaid >/dev/null \&\& superctl start bonsaid|' \
  -e 's|^superctl start sxmo_conky$|command -v conky >/dev/null \&\& superctl start sxmo_conky|' "$H"
# sxmo_migrate.sh copies this template to ~/.config/sxmo/sway on first start.
# Home opens the system menu and leaves a menu again; the image has no Xwayland.
T=$ROOT/usr/share/sxmo/appcfg/sway_template
grep -q XF86HomePage "$T" || {
  sed -i '/^mode "menu" {/a\    bindsym XF86HomePage exec wtype -k Escape' "$T"
  printf '\nxwayland disable\nbindsym --locked XF86HomePage exec sxmo_appmenu.sh sys\n' >> "$T"
}
# Sxmo refuses to run as root. The user's password stays locked; doas without
# one is how Sxmo's own scripts reach root (brightness, power, wifi).
mkdir -p "$ROOT/etc/doas.d"
echo "permit nopass :wheel" > "$ROOT/etc/doas.d/sxmo.conf"
in_root "$ROOT" "adduser -D -s /bin/sh -u 10000 user &&
  for g in video input seat wheel audio; do addgroup user \$g 2>/dev/null || true; done;
  fc-cache -f >/dev/null 2>&1; sway --version"

echo "== pack"
# DNS comes from the phone: sxmo-up.sh binds the initramfs /etc (where
# udhcpc writes, by rename) to /run/host-etc. This also keeps the build
# host's resolver settings out of the image.
ln -sf ../run/host-etc/resolv.conf "$ROOT/etc/resolv.conf"
rm -f "$OUT/sxmo.squashfs"
# The user namespace maps only root, so every file belongs to root; sxmo-session
# hands the home directory to the user at start.
mksquashfs "$ROOT" "$OUT/sxmo.squashfs" -comp xz -all-root -noappend -quiet -no-progress
du -sm "$ROOT" | awk '{print "rootfs " $1 " MB"}'
ls -l "$OUT/sxmo.squashfs" | awk '{printf "image %.1f MB: %s\n", $5/1048576, $NF}'
