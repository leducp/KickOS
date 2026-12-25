#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A silicon capture of clockretune (user/apps/common/clockretune): from its start line to its last
# line, each line of the run whole and in order with nothing between two of them, so a byte the
# console sent at another baud than the host's is refused. Then what the lines report: the CPU clock
# lower after the retune to LOW and back at its boot rate after the one to MAX, the spin's time in
# the ratio of the two rates, and the sleep at LOW neither short nor 5 percent long.
#
#   KOS_CAPTURE=<log> check_clockretune.sh <board-build> <kickos-source> <cmake>

set -u
. "$(dirname "$0")/../lib/gate.sh"

judge_capture clockretune

if has_f '=== THREAD FAULT ==='; then
    jfail fault "a thread was killed"
fi
if has_e '^\[clockretune\] MONOTONIC FAIL'; then
    jfail monotonic "the clock stepped backward or jumped across the retune"
fi
if has_f '[clockretune] NO RETUNE'; then
    jfail refused "the chip has no clock change, or refused the one to LOW"
fi
jafter start 1 '[clockretune] START privileged retune harness' "start line"

# <n> <ERE>: line <n> of the run, as LINE, is whole.
run_line() {
    LINE="$(printf '%s\n' "$OUT" | sed -n "$((AT + $1))p")"
    printf '%s\n' "$LINE" | grep -qE "^\[clockretune\] $2\$" \
        || jfail line "line $1 of the run is [$LINE], not [$2]"
}

# The last number LINE reports.
last_number() {
    printf '%s\n' "$LINE" | sed 's/[^0-9]*$//; s/.*[^0-9]//'
}

run_line 1 'boot: cpu_clock_hz = [0-9]+  now t0 = [0-9]+ ns'
BOOT="$(printf '%s\n' "$LINE" | sed 's/.*cpu_clock_hz = \([0-9]*\) .*/\1/')"
run_line 2 'spin MAX: [0-9]+ iters in [0-9]+ ns'
run_line 3 'after set\(LOW\): cpu_clock_hz = [0-9]+'
LOW="$(last_number)"
run_line 4 'now around retune: pre=[0-9]+ r0=[0-9]+ r1=[0-9]+ r2=[0-9]+ r3=[0-9]+'
run_line 5 'seam-crossing delta r0-pre = [0-9]+ ns'
run_line 6 'MONOTONIC OK: no backward step, no phantom jump'
run_line 7 'spin LOW: [0-9]+ iters in [0-9]+ ns'
run_line 8 'spin ratio LOW/MAX x100 = [0-9]+ \(expect ~ [0-9]+ = hz_MAX/hz_LOW\)'
RATIO="$(printf '%s\n' "$LINE" | sed 's/.*x100 = \([0-9]*\) .*/\1/')"
run_line 9 'sleep_for\([0-9]+ ns\) at LOW measured [0-9]+ ns'
ASKED="$(printf '%s\n' "$LINE" | sed 's/.*sleep_for(\([0-9]*\) ns).*/\1/')"
SLEPT="$(last_number)"
run_line 10 'after set\(MAX\): cpu_clock_hz = [0-9]+'
MAX="$(last_number)"
run_line 11 'console still readable after both retunes \(this line proves baud\)'
run_line 12 'clock retune test done'

if [ "$LOW" -eq 0 ] || [ "$LOW" -ge "$BOOT" ] || [ "$MAX" -ne "$BOOT" ]; then
    jfail rate "the CPU clock went $BOOT, $LOW, $MAX Hz"
fi
_want=$((BOOT * 100 / LOW))
if [ $((RATIO * 100)) -lt $((_want * 98)) ] || [ $((RATIO * 100)) -gt $((_want * 102)) ]; then
    jfail ratio "the spin took $RATIO hundredths of its time at MAX where the rates give $_want"
fi
if [ "$SLEPT" -lt "$ASKED" ] || [ $((SLEPT * 100)) -gt $((ASKED * 105)) ]; then
    jfail sleep "a sleep of $ASKED ns at LOW measured $SLEPT ns"
fi
echo "PASS: clockretune's console stayed whole across both retunes, its clock at each rate"
