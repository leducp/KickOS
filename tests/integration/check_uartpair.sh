#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# One task that drives two UARTs itself and waits for both in one call (user/apps/common/uartpair): each
# must return its own bytes in order while the other works, and an idle one must raise nothing.
#
#   check_uartpair.sh <image>

set -u
. "$(dirname "$0")/../lib/gate.sh"
run_image "${1:?usage: check_uartpair.sh <image>}"
assert_no_panic "a panic in uartpair"
if has_e '^\[uartpair\] FAIL'; then
    fail "uartpair reported a failure"
fi
for _arm in "[uartpair] ok - told of a byte that came before the first wait" "[uartpair] ok - the open took neither" \
            "[uartpair] ok - both at once" "[uartpair] ok - both before each wait" "[uartpair] ok - the second alone" \
            "[uartpair] ok - sent with nothing read" "[uartpair] ok - the others counted lost" \
            "[uartpair] ok - flushed"; do
    has_f "$_arm" || fail "no line for '$_arm'"
done
printf '%s\n' "$OUT" | grep -qxF '[uartpair] PASS' || fail "uartpair did not reach its last line"
echo "PASS: one task drives two UARTs on one wait"
