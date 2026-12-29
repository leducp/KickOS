#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A UART that is not the console, served by the packaged UART driver or driven by the program itself, for
# uartserve (user/apps/common/uartserve) under QEMU. The emulator's second serial must carry the client's bytes
# and nothing else: no start line of the driver, no carriage return it adds, and not one byte of the
# console. The bytes this gate sends there must come back. The program that drives the UART links nothing
# of a service's client, and the client nothing of the engine.
#
#   check_uartserve.sh <image> <kernel|driver> <service|own> <nm>, who holds the console and who drives
#   the UART

set -u
. "$(dirname "$0")/../lib/gate.sh"
_usage="usage: check_uartserve.sh <image> <kernel|driver> <service|own> <nm>"
elf="${1:?$_usage}"
CONSOLE="${2:?$_usage}"
case "${3:?$_usage}" in
    service) clients=1 ;;
    own) clients=0 ;;
    *) fail "$_usage" ;;
esac
NM="${4:?$_usage}"
[ -f "$elf" ] || fail "no image at $elf"
need_qemu_machine
need_qemu
scratch_dir
require_one_way_each "$NM" "$elf" uart "$clients"

RX="0123456789ABCDEF"
mkfifo "$TMP/u.in" "$TMP/u.out" || fail "mkfifo failed in $TMP"
QEMU_EXTRA="${QEMU_EXTRA:-} -serial mon:stdio -chardev pipe,id=kosu,path=$TMP/u,logfile=$TMP/wire -serial chardev:kosu"

# Opened read-write: a write-only open of a pipe the emulator has left blocks for good.
FED=0
feed_then_last_line() { # <log>
    if [ "$FED" -eq 0 ] && grep -q -F -e '[uartserve] rx ready' "$1"; then
        printf '%s' "$RX" 1<>"$TMP/u.in"
        FED=1
    fi
    grep -q -E '^\[uartserve\] (PASS|FAIL).$|^\[uartserve\] (PASS|FAIL)$' "$1"
}
KOS_POLL_UNTIL=feed_then_last_line

poll_image "$elf" '^\[uartserve\]'
assert_no_panic "a panic in uartserve"
if has_e '^\[uartserve\] FAIL'; then
    fail "uartserve reported a failure"
fi
printf '%s\n' "$OUT" | grep -qxF '[uartserve] PASS' || fail "uartserve did not reach its last line"

_up="$(printf '%s\n' "$OUT" | grep -c -F 'device up')" || _up=0
_want=0
if [ "$CONSOLE" = "driver" ]; then
    _want=1
fi
[ "$_up" -eq "$_want" ] || fail "$_up driver(s) announced themselves on the console, and $_want hold it"

printf 'framed\nraw\n%s' "$RX" > "$TMP/want"
if ! cmp -s "$TMP/want" "$TMP/wire"; then
    od -c "$TMP/wire" | head -n 20
    fail "the UART's wire carries other bytes than the client's own"
fi
echo "PASS: /dev/uart1 used beside the console, its wire carrying the client's bytes alone"
