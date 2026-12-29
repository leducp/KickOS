#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# CI gate for a SERVED UART: run uartloop, a client of the uart program over a loopback UART of the
# sim, and require its bytes to come back in order. The UART takes 32 bytes, then no more until its
# interrupt is served, so everything past those leaves on interrupts alone.
#
# usage: check_sim_uartloop.sh <uartloop>

set -eu
. "$(dirname "$0")/../lib/gate.sh"

APP="${1:?usage: check_sim_uartloop.sh <uartloop>}"
[ -x "$APP" ] || fail "no uartloop image at $APP"

set +e
OUT="$(timeout "${SIM_TIMEOUT:-30}" "$APP" 2>&1)"
RC=$?
set -e
printf '%s\n' "$OUT"

if has '\[uartloop\] ERROR'; then
    fail "the app could not reach the service: see its ERROR line above"
fi

# The payload on the wire is the transmit half seen directly rather than through a counter.
has 'KickOS UART loopback' \
  || fail "the payload never reached the wire"

# SUSTAINED OUTPUT: the short payload above never fills the queue, so it passes against a driver
# whose channel dies for good on the first refused byte. Asserted on the reported byte count and not
# on a timeout, so a wedged channel FAILS the gate rather than hanging it.
printf '%s\n' "$OUT" | grep -q '\[uartloop\] sustained=4096 of 4096' \
  || fail "sustained output stopped short: the channel wedged with a full queue and never restarted; see the sustained= line above"

# PLAIN SENDS past a full queue: each waits for room, none is lost, and the drain after them answers.
has_f '[uartloop] raw=2048 of 2048' \
  || fail "plain sends were lost, or never left: see the raw= line above"

has '\[uartloop\] PASS (loopback in order; sustained and raw output past a full queue)' \
  || fail "the loopback did not return the payload intact: see the wrote/read/match line above"

# irq_wakes counts the interrupts served, without which nothing past the first bytes may move.
printf '%s\n' "$OUT" | grep -q 'wakes=0' \
  && fail "no interrupt was served: the bytes moved without one, so this gate stopped testing it"

[ "$RC" -eq 0 ] || fail "expected a clean exit 0, got $RC"

echo "PASS: the uart program moves bytes on interrupts over the loopback"
