#!/usr/bin/env bash
# Assemble greenpois0n syringe's limera1n shellcode for the phone-bench library.
#
# syringe ships the shellcode as source (syringe/exploits/limera1n/limera1n.S,
# GPLv3), so the bench assembles it at a pinned commit instead of keeping a
# copy in this repository. Needs arm-none-eabi-as and arm-none-eabi-objcopy
# (dnf install arm-none-eabi-binutils-cs).
#
#   ./apple-linux/build-syringe-payloads.sh            # build and install
#   ./apple-linux/build-syringe-payloads.sh --print    # only show the target
set -euo pipefail

COMMIT=2918b6e03dfa92fad766959c9f62747d903bfcdc
SHA256=9a2774ff8e1a5110459d30aeb8779d8f09831132c36a529d3bb75ae388aa5902
OUT=${OUT:-$PWD/out}
WORK="${TMPDIR:-/tmp}/phone-bench-syringe-$COMMIT"
TARGET="$OUT/syringe/${SHA256:0:16}/limera1n.bin"

if [[ "${1:-}" == "--print" ]]; then
  echo "$TARGET"
  exit 0
fi

command -v arm-none-eabi-as >/dev/null || { echo "arm-none-eabi-as is missing: dnf install arm-none-eabi-binutils-cs" >&2; exit 1; }
if [[ ! -d "$WORK/.git" ]]; then
  rm -rf "$WORK"
  git clone --quiet --depth 1 https://github.com/archeYR/syringe "$WORK"
fi
test "$(git -C "$WORK" rev-parse HEAD)" = "$COMMIT" || { echo "unexpected syringe commit $(git -C "$WORK" rev-parse HEAD)" >&2; exit 1; }

mkdir -p "$(dirname "$TARGET")"
arm-none-eabi-as -mthumb -o "$WORK/limera1n_payload.o" "$WORK/syringe/exploits/limera1n/limera1n.S"
arm-none-eabi-objcopy -O binary "$WORK/limera1n_payload.o" "$TARGET.part"
echo "$SHA256  $TARGET.part" | sha256sum --check --quiet || { echo "assembled payload differs from the pinned SHA-256" >&2; rm -f "$TARGET.part"; exit 1; }
mv "$TARGET.part" "$TARGET"
echo "$TARGET"
