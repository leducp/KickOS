#!/usr/bin/env bash
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Build the fip.bin that starts a Milk-V Duo (CV1800B, 64 MB) at a U-Boot prompt in machine mode.
#
#   CROSS_COMPILE=riscv64-linux- tools/uboot/milkv-duo/build.sh <stock fip.bin> <out> [<work dir>]
#
# <stock fip.bin> is the one on the card of a Duo that boots: its first stage and DDR settings are
# kept. The compiler targets Linux, because U-Boot links as a position-independent executable.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
URL=https://github.com/u-boot/u-boot.git
TAG=v2026.10
COMMIT=5508406582f6f7120dce0c4b3059819a41788db2
UBOOT_BASE=0x80200000

die() { printf 'build.sh: %s\n' "$*" >&2; exit 1; }
[ $# -ge 2 ] || die "usage: CROSS_COMPILE=<prefix> build.sh <stock fip.bin> <out> [<work dir>]"
[ -f "$1" ] || die "no $1"
: "${CROSS_COMPILE:?set it to the prefix of a riscv64 Linux compiler}"
stock=$(realpath "$1")
out=$(realpath -m "$2")
work=$(realpath -m "${3:-build/uboot-milkv-duo}")
mkdir -p "$work"

[ -d "$work/u-boot" ] || git clone -q --depth 1 -b "$TAG" "$URL" "$work/u-boot"
[ "$(git -C "$work/u-boot" rev-parse HEAD)" = "$COMMIT" ] || die "$work/u-boot is not $TAG ($COMMIT)"

uboot() { make -s -C "$work/u-boot" O="$work/out" CROSS_COMPILE="$CROSS_COMPILE" -j"$(nproc)" "$@"; }
uboot milkv_duo_defconfig
"$work/u-boot/scripts/kconfig/merge_config.sh" -O "$work/out" -m "$work/out/.config" "$HERE/uboot.config" >/dev/null
uboot olddefconfig
grep '^CONFIG_' "$HERE/uboot.config" | while read -r line; do
    grep -qxF -- "$line" "$work/out/.config" || die "U-Boot did not take $line"
done
uboot u-boot-dtb.bin

"${CROSS_COMPILE}gcc" -march=rv64imac -mabi=lp64 -nostdlib -static -DUBOOT_BASE=$UBOOT_BASE \
    -Wl,-Ttext=0x80000000,--build-id=none -o "$work/monitor.elf" "$HERE/monitor.S"
"${CROSS_COMPILE}objcopy" -O binary -j .text "$work/monitor.elf" "$work/monitor.bin"
python3 "$HERE/fip.py" "$stock" "$work/monitor.bin" "$work/out/u-boot-dtb.bin" "$out"
printf 'build.sh: wrote %s\n' "$out"
