#!/usr/bin/env bash
# Build openiBoot for the iPhone 4 (N90AP) as the raw image iBSS jumps to.
#
# archeYR's openiBoot fork is GPLv3, so the bench builds it at a pinned commit
# into its library instead of keeping a copy here. Needs the packages
# arm-none-eabi-gcc-cs, arm-none-eabi-binutils-cs, arm-none-eabi-newlib and
# python3-scons.
#
# The build stops at mk8900image, a host tool that needs libxpwn, which the
# raw image does not need: the linked ELF is complete at that point. The
# toolchain in Fedora is called arm-none-eabi-*; openiBoot expects arm-elf-*,
# and scons only searches /usr/bin and /bin for it.
#
#   ./apple-linux/build-openiboot.sh            # build and install
#   ./apple-linux/build-openiboot.sh --print    # only show the target
set -euo pipefail

COMMIT=0e6178b235068c29a3289131049467e8ae90124e
OUT=${OUT:-$PWD/out}
WORK="${TMPDIR:-/tmp}/phone-bench-openiboot-$COMMIT"
LIBRARY="$OUT/openiboot"

if [[ "${1:-}" == "--print" ]]; then
  ls "$LIBRARY"/*/iphone_4_openiboot.bin 2>/dev/null || echo "(not built)"
  exit 0
fi

for tool in arm-none-eabi-gcc arm-none-eabi-objcopy scons gcc; do
  command -v "$tool" >/dev/null || { echo "$tool is missing" >&2; exit 1; }
done

if [[ ! -d "$WORK/.git" ]]; then
  rm -rf "$WORK"
  git clone --quiet --depth 1 https://github.com/archeYR/openiBoot "$WORK"
fi
test "$(git -C "$WORK" rev-parse HEAD)" = "$COMMIT" || { echo "unexpected openiBoot commit" >&2; exit 1; }

# scons inherits the shell's PATH through this one line of the clone.
grep -q 'henv\["ENV"\]\["PATH"\]' "$WORK/SConstruct" || \
  sed -i 's/^henv = Environment()$/henv = Environment()\nimport os; henv["ENV"]["PATH"] = os.environ["PATH"]/' "$WORK/SConstruct"

# The sources assume 32-bit enums (the old arm-elf and Linux toolchains), but
# arm-none-eabi defaults to -fshort-enums. That shrinks enum fields in the USB
# structures, so the image builds and links yet never brings its USB up.
grep -q 'fno-short-enums' "$WORK/scons/ARMEnvironment.SConscript" || \
  sed -i "s/'-fno-stack-protector'\]/'-fno-stack-protector', '-fno-short-enums']/" "$WORK/scons/ARMEnvironment.SConscript"
grep -q 'fno-short-enums' "$WORK/scons/ARMEnvironment.SConscript" || { echo "could not add -fno-short-enums" >&2; exit 1; }

mkdir -p "$WORK/toolchain"
for tool in gcc g++ as ar ld objcopy objdump size strip nm ranlib; do
  ln -sf "/usr/bin/arm-none-eabi-$tool" "$WORK/toolchain/arm-elf-$tool"
done

ELF="$WORK/iphone_4_openiboot"
rm -f "$ELF" "$ELF.bin"
PATH="$WORK/toolchain:$PATH" scons -C "$WORK" -Q iphone_4_openiboot.bin >/dev/null 2>&1 || true
[[ -f "$ELF" ]] || { echo "openiBoot did not link; run scons in $WORK to see why" >&2; exit 1; }
arm-none-eabi-objcopy -O binary "$ELF" "$ELF.bin"

TARGET="$LIBRARY/$(sha256sum "$ELF.bin" | cut -c1-16)"
mkdir -p "$TARGET"
cp "$ELF.bin" "$TARGET/iphone_4_openiboot.bin"
echo "$TARGET/iphone_4_openiboot.bin"
