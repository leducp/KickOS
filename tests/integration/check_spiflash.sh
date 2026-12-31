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
    service) clients=1 call=connect no_select=-13 bytes=232 ;;
    own) clients=0 call=open no_select=-134 bytes=1000 ;;
    *) fail "$_usage" ;;
esac
[ -f "$elf" ] || fail "no image at $elf"
need_qemu_machine
need_qemu
scratch_dir
require_one_way_each "$NM" "$elf" spi "$clients"

# The 2 MiB of an m25p16, and the bytes the program reads, from 0x1F3 on: what one message
# holds, or more where the task drives the bus itself.
head -c 2097152 /dev/urandom > "$TMP/flash"
tail -c +500 "$TMP/flash" | head -c "$bytes" | od -An -v -tx1 | sed 's/^ *//' > "$TMP/want"
require_nonempty "$TMP/want" "the flash bytes the program must print"
QEMU_EXTRA="${QEMU_EXTRA:-} -drive if=none,id=kosflash,format=raw,file=$TMP/flash -device m25p16,drive=kosflash"

run_image "$elf"
printf '%s\n' "$OUT"
assert_no_panic "a panic in spiflash"
if has_e '^\[spiflash\] FAIL'; then
    fail "spiflash reported a failure"
fi
printf '%s\n' "$OUT" | grep -qxF '[spiflash] PASS' || fail "spiflash did not reach its last line"

# 25 MHz over 26, the first even divider at or above 25, and over 2.
for _line in "PASS bus $call (0)" 'PASS device open at 1000000 Hz (961538)' 'PASS device open at the fastest (12500000)' \
             'PASS least significant bit first refused (-134)' "PASS a chip select refused ($no_select)" \
             'PASS a rate under the slowest refused (-134)' 'PASS no rate refused (-22)' \
             'PASS identity in 20 bytes (0)' 'identity 20 20 15' 'PASS identity in 3 bytes (0)' \
             'PASS one byte (0)' 'PASS three bytes (0)' \
             'PASS the same identity at the fastest (0)' 'PASS read data (0)'; do
    printf '%s\n' "$OUT" | grep -qxF "[spiflash] $_line" || fail "no line [spiflash] $_line"
done

if [ "$WHO" = service ]; then
    for _line in 'PASS no deadline refused (-22)' 'PASS a byte past the longest refused (-122)'; do
        printf '%s\n' "$OUT" | grep -qxF "[spiflash] $_line" || fail "no line [spiflash] $_line"
    done
fi

printf '%s\n' "$OUT" | sed -n 's/^\[spiflash\] data //p' > "$TMP/got"
if ! cmp -s "$TMP/want" "$TMP/got"; then
    diff "$TMP/want" "$TMP/got"
    fail "the program read other bytes than the flash holds"
fi
echo "PASS: $bytes flash bytes in one transfer, each the flash's own"
