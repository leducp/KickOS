#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Two SPI buses in one program for spiboth (user/apps/common/spiboth) under QEMU, one its own and one
# served. The emulator puts a flash on one PL022 only, the board's /dev/spi0, which holds random bytes
# this gate wrote; the other bus reads zeros, and the two images give the flash to each side in turn.
#
#   check_spiboth.sh <image> <own|served>, how the program reaches the flash

set -u
. "$(dirname "$0")/../lib/gate.sh"
_usage="usage: check_spiboth.sh <image> <own|served>"
elf="${1:?$_usage}"
case "${2:?$_usage}" in
    own) flash=own nothing=served ;;
    served) flash=served nothing=own ;;
    *) fail "$_usage" ;;
esac
[ -f "$elf" ] || fail "no image at $elf"
need_qemu_machine
need_qemu
scratch_dir

# The 2 MiB of an m25p16, and the bytes the program reads: 128 from 0x1F3 on.
head -c 2097152 /dev/urandom > "$TMP/flash"
tail -c +500 "$TMP/flash" | head -c 128 | od -An -v -tx1 | sed 's/^ *//' > "$TMP/want"
require_nonempty "$TMP/want" "the flash bytes the program must print"
QEMU_EXTRA="${QEMU_EXTRA:-} -drive if=none,id=kosflash,format=raw,file=$TMP/flash -device m25p16,drive=kosflash"

run_image "$elf"
printf '%s\n' "$OUT"
assert_no_panic "a panic in spiboth"
if has_e '^\[spiboth\] FAIL'; then
    fail "spiboth reported a failure"
fi

_up="$(printf '%s\n' "$OUT" | grep -c -F '[pl022spi] SPI service up')" || _up=0
[ "$_up" -eq 1 ] || fail "$_up PL022 service(s) came up, and this image has 1"

for _line in "/dev/spi0 is $flash" "/dev/spi1 is $nothing" 'PASS an open of the served bus refused (-13)' \
             'PASS a connect to the own bus refused (-2)' 'PASS identity, the buses in turn (0)' \
             'identity 20 20 15' 'PASS data, the buses in turn (0)' \
             'PASS a transfer on the closed bus refused (-22)' 'PASS a transfer on the other bus (5)' \
             'PASS second close (0)' 'PASS'; do
    printf '%s\n' "$OUT" | grep -qxF "[spiboth] $_line" || fail "no line [spiboth] $_line"
done

printf '%s\n' "$OUT" | sed -n 's/^\[spiboth\] data //p' > "$TMP/got"
if ! cmp -s "$TMP/want" "$TMP/got"; then
    diff "$TMP/want" "$TMP/got"
    fail "the program read other bytes than the flash holds"
fi
echo "PASS: 128 flash bytes in one read, with transfers of the other bus between its pieces"
