#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A serial flash read through the PL022 for spiflash (user/apps/common/spiflash) under QEMU, whose
# flash holds random bytes this gate wrote. The identity, the two rates and every data byte the program
# prints must be the flash's and the divider's own. The program that drives the controller links nothing
# of a service's client, and the client nothing of the engine.
#
#   check_spiflash.sh <image> <service|own> <nm>, who drives the controller

set -u
. "$(dirname "$0")/../lib/gate.sh"
_usage="usage: check_spiflash.sh <image> <service|own> <nm>"
elf="${1:?$_usage}"
WHO="${2:?$_usage}"
NM="${3:?$_usage}"
case "$WHO" in
    service) want_up=1 no_select=-13 ;;
    own) want_up=0 no_select=-95 ;;
    *) fail "$_usage" ;;
esac
[ -f "$elf" ] || fail "no image at $elf"
need_qemu_machine
need_qemu
scratch_dir
require_one_way_each "$NM" "$elf" spi "$want_up"

# The 2 MiB of an m25p16, and the bytes the program reads: 200 from 0x1F3 on.
head -c 2097152 /dev/urandom > "$TMP/flash"
tail -c +500 "$TMP/flash" | head -c 200 | od -An -v -tx1 | sed 's/^ *//' > "$TMP/want"
require_nonempty "$TMP/want" "the flash bytes the program must print"
QEMU_EXTRA="${QEMU_EXTRA:-} -drive if=none,id=kosflash,format=raw,file=$TMP/flash -device m25p16,drive=kosflash"

run_image "$elf"
printf '%s\n' "$OUT"
assert_no_panic "a panic in spiflash"
if has_e '^\[spiflash\] FAIL'; then
    fail "spiflash reported a failure"
fi
printf '%s\n' "$OUT" | grep -qxF '[spiflash] PASS' || fail "spiflash did not reach its last line"

_up="$(printf '%s\n' "$OUT" | grep -c -F '[pl022spi] SPI service up')" || _up=0
[ "$_up" -eq "$want_up" ] || fail "$_up PL022 service(s) came up, and this image has $want_up"

# 25 MHz over 26, the first even divider at or above 25, and over 2.
for _line in 'PASS device open at 1000000 Hz (961538)' 'PASS device open at the fastest (12500000)' \
             'PASS least significant bit first refused (-95)' "PASS a chip select refused ($no_select)" \
             'PASS a rate under the slowest refused (-95)' 'PASS no rate refused (-22)' \
             'PASS identity in 20 bytes (20)' 'identity 20 20 15' 'PASS identity in 3 bytes (3)' \
             'PASS one byte (1)' 'PASS three bytes (3)' \
             'PASS the same identity at the fastest (8)' 'PASS read data (204)'; do
    printf '%s\n' "$OUT" | grep -qxF "[spiflash] $_line" || fail "no line [spiflash] $_line"
done

printf '%s\n' "$OUT" | sed -n 's/^\[spiflash\] data //p' > "$TMP/got"
if ! cmp -s "$TMP/want" "$TMP/got"; then
    diff "$TMP/want" "$TMP/got"
    fail "the program read other bytes than the flash holds"
fi
echo "PASS: 200 flash bytes in one transfer, each the flash's own"
