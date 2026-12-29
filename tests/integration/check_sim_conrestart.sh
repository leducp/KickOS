#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A console driver that prints at its start, restarted: conrestart, whose console is the program testcon
# ending after two lines, with one restart.
# testcon prints through kos_print before it serves. A thread of the task serving the console has
# no stdout, so that print takes the kernel console, which refuses it at once; were its stdout
# the endpoint it serves, the print would wait on its own receiver, and neither instance would
# ever be ready.
#
# A line parked on the console when its driver dies waits for the restart, which the init can
# still make, and reaches the restarted instance; a line once the init is out of restarts is
# refused.
#
# usage: check_sim_conrestart.sh <conrestart>

set -u
. "$(dirname "$0")/../lib/gate.sh"
APP="${1:?usage: check_sim_conrestart.sh <conrestart>}"
[ -x "$APP" ] || fail "no image at $APP"

count_of() { printf '%s\n' "$OUT" | grep -c -- "$1"; }
FAILED_LINE='init: `console` failed to start'
UP_LINE='\[testcon\] up'

OUT="$(timeout "${SIM_TIMEOUT:-30}" "$APP" 2>&1)"
RC=$?
printf '%s\n' "$OUT"

[ "$(count_of "$FAILED_LINE")" -eq 0 ] \
  || fail "a start of the console driver failed: its print at start did not return"
[ "$(count_of "$UP_LINE")" -eq 2 ] \
  || fail "the console driver did not come up twice, first and restarted"
has '\[conrestart\] served by the first instance, its last line' \
  || fail "the first instance never carried main's lines"
[ "$(count_of '\[conrestart\] parked across the driver')" -eq 1 ] \
  || fail "the line parked at the driver's death did not reach the wire exactly once"
if has 'must NOT reach the wire'; then
    fail "a line written once the init was out of restarts, or by the driver at its start, reached the wire"
fi
_last_up="$(printf '%s\n' "$OUT" | grep -n "$UP_LINE" | tail -n1 | cut -d: -f1)"
_parked="$(printf '%s\n' "$OUT" | grep -n 'parked across the driver' | head -n1 | cut -d: -f1)"
[ -n "$_last_up" ] && [ -n "$_parked" ] && [ "$_parked" -gt "$_last_up" ] \
  || fail "the parked line reached the wire ahead of the restarted instance"
# Each instance's death gives the console back to the kernel, which says so.
[ "$(count_of 'kernel: console driver task ended, console reclaimed')" -eq 2 ] \
  || fail "the kernel's line on a driver's death did not reach the wire once per death"
[ "$RC" -eq 0 ] || fail "expected a clean exit 0, got $RC (conrestart/main.cc names each status)"

echo "PASS: a console driver that prints at its start comes up, and comes up again restarted"
