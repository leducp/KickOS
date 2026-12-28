#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A client of a served UART that waits and never polls (user/apps/common/uartwatch): its bytes come
# back in order through a driver that queues less than it sends, so it waited for bytes and for room;
# and, where the driver has a task of its own, it is told of the driver's end and opens the restarted
# one. A wait nothing ends fails by the client's own deadline.
#
#   check_uartwatch.sh <image> <2|1>, the driver instances the client opens

set -u
. "$(dirname "$0")/../lib/gate.sh"
_usage="usage: check_uartwatch.sh <image> <2|1>"
IMAGE="${1:?$_usage}"
OPENS="${2:?$_usage}"

run_image "$IMAGE"
assert_no_panic "a panic in uartwatch"
if has_e '^\[uartwatch\] FAIL'; then
    fail "uartwatch reported a failure"
fi
printf '%s\n' "$OUT" | grep -qxF '[uartwatch] PASS' || fail "uartwatch did not reach its last line"
_opens="$(printf '%s\n' "$OUT" | grep -c -E '^\[uartwatch\] PASS open')" || _opens=0
[ "$_opens" -eq "$OPENS" ] || fail "the client opened $_opens driver instance(s), not $OPENS"
echo "PASS: a client waited on the UART it watches"
