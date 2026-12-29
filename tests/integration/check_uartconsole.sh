#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A silicon capture of uartconsole (user/apps/common/uartconsole): the constructor's line, then main's word
# that the kernel console refused it, which it does only where a service holds the console, then main's and
# the worker's lines, all in that order. A build with UARTCONSOLE_SCRAMBLE_TEST is judged after that word by
# its panic verdict reaching the wire, reclaimed from the published console.
#
#   KOS_CAPTURE=<log> check_uartconsole.sh <board-build> <kickos-source> <cmake>

set -u
. "$(dirname "$0")/../lib/gate.sh"

USAGE="usage: KOS_CAPTURE=<log> check_uartconsole.sh <board-build> <kickos-source> <cmake>"
BUILD="${1:?$USAGE}"
[ -f "$BUILD/CMakeCache.txt" ] || jfail no-cache "no $BUILD/CMakeCache.txt to read the build's mode from"
judge_capture uartconsole may-panic

if has_e '^\[uartconsole\] ERROR'; then
    jfail error "uartconsole reported an error"
fi
jafter ctor-line 1 '[init] constructor line' "constructor line"
jafter route "$AT" '[main] the kernel console refuses a line, a service holds it' "refusal of the kernel console"
if grep -q '^UARTCONSOLE_SCRAMBLE_TEST:BOOL=ON' "$BUILD/CMakeCache.txt"; then
    jafter verdict "$AT" 'KERNEL PANIC: [uartconsole] PASS: the dead channel came back' "reclaimed panic verdict"
    echo "PASS: uartconsole's panic reached the wire out of the published console"
    exit 0
fi
assert_no_panic "a panic in uartconsole"
jafter main-line "$AT" '[main] line via the userspace driver' "main's line through the driver"
for _i in 0 1 2 3 4; do
    jafter worker-line "$AT" "[worker] line $_i via the userspace console driver" "worker line $_i"
done
jafter worker-done "$AT" '[worker] done' "worker's last line"
echo "PASS: uartconsole printed through its console driver, in order"
