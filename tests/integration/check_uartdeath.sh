#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# The uart program as a console that dies with its queue full, for uartdeath (user/apps/common/uartdeath):
# the kernel takes the console back and says so, the restarted program prints what comes next, and the bytes
# queued at the death reach no wire.
#
#   check_uartdeath.sh <image>

set -u
. "$(dirname "$0")/../lib/gate.sh"
IMAGE="${1:?usage: check_uartdeath.sh <image>}"

run_image "$IMAGE"
assert_no_panic "a panic in uartdeath"
if has_e '^\[uartdeath\] FAIL'; then
    fail "uartdeath reported a failure"
fi
_at=0
for _line in "[uartdeath] served by the first" "kernel: console driver task ended, console reclaimed" \
             "[uartdeath] served by the second" "[uartdeath] PASS"; do
    _n="$(printf '%s\n' "$OUT" | grep -nF -e "$_line" | head -1 | cut -d: -f1)"
    [ -n "$_n" ] || fail "no line '$_line'"
    [ "$_n" -gt "$_at" ] || fail "'$_line' came too early"
    _at="$_n"
done
if has_f 'qqq'; then
    fail "bytes queued at the program's death reached the wire"
fi
echo "PASS: a console program that died with a full queue was started again"
