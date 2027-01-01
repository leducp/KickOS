#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Console reclaim on driver death: three systems whose console is the program testcon
# (user/apps/common/testcon), with no restart. When its task ends the kernel console must come BACK, for the
# kernel and for every task, and standard output with it.
#
# What it defends: while a userspace driver owns the console, console_emit DROPS every
# kernel write (USER_OWNED). Without the reclaim hook a driver that ends leaves the
# system permanently mute (no panic banner, no fault dump, no kprintf). The hook is
# console_on_driver_death, run by exit_current AFTER cap_teardown so every IRQ cap is
# dropped and every line masked before the device is re-initialised.
#
# The assertion is a PAIR:
#   a raw user line before the death: absent (refused)
#   a user line after it, raw, through stdout or a printf, and the kernel's record of a fault: present, once
# The app waits for the init's report of the death on /self/events and then requires
# -KOS_EBADF from a send, so no timing assumption stands in for proof the driver is gone for good.
#
# What this witnesses is the OWNERSHIP STATE MACHINE. The sim's "device" is host fd 1, with
# no register state a dead driver could garble, so arch_console_reclaim is the no-op
# fallback; the per-chip reclaim bodies stay silicon-gated on mk64f and xmc4800.
#
# usage: check_sim_drvdeath.sh <drvdeath> <drvdeath_unserved> <drvdeath_held>

set -u
. "$(dirname "$0")/../lib/gate.sh"
_usage="usage: check_sim_drvdeath.sh <drvdeath> <drvdeath_unserved> <drvdeath_held>"
SERVED="${1:?$_usage}"
UNSERVED="${2:?$_usage}"
HELD="${3:?$_usage}"

# The number of lines carrying $1, and the line number of the first.
count_of() { printf '%s\n' "$OUT" | grep -c -- "$1"; }
line_of() { printf '%s\n' "$OUT" | grep -n -- "$1" | head -n1 | cut -d: -f1; }
once() { # <pattern> <what>
    [ "$(count_of "$1")" -eq 1 ] || fail "$CASE: $2 did not reach the wire exactly once"
}
in_order() { # <pattern> <pattern> <what>
    _io_a="$(line_of "$1")"
    _io_b="$(line_of "$2")"
    [ -n "$_io_a" ] && [ -n "$_io_b" ] && [ "$_io_a" -lt "$_io_b" ] || fail "$CASE: $3"
}
boot() { # <image>
    [ -x "$1" ] || fail "no image at $1"
    echo "== $CASE =="
    OUT="$(timeout "${SIM_TIMEOUT:-30}" "$1" 2>&1)"
    RC=$?
    printf '%s\n' "$OUT"
    # First: a missing publish also makes every later marker appear, so reporting a later one would
    # name the symptom and not the cause.
    if has 'must NOT reach the wire'; then
        fail "$CASE: a line the published console must refuse reached the wire"
    fi
}
DEATH_LINE='init: `console` is dead and released'
FAILED_LINE='init: `console` failed to start: it ended with status 1 before its first receive'
RECLAIMED_LINE='kernel: console driver task ended, console reclaimed'
RECORD="$(thread_fault_re dfault)"
# KOS_EXIT_CANCELLED, the status a system ends with when the task it ends on never ran.
CANCELLED_STATUS=130

CASE="the driver ends after one line"
boot "$SERVED"
has '\[drvdeath\] published route live' || fail "$CASE: the app's marker never took the published route"
[ "$RC" -ne 1 ] || fail "$CASE: the driver outlived its one line, so the reclaim was never reached"
once '\[testcon\] served its last line' "the driver's last word"
once "$DEATH_LINE" "the init's report of the death"
once "$RECLAIMED_LINE" "the kernel's line on the driver's death"
once "$RECORD" "the kernel's record of a fault after the death"
once '\[drvdeath\] stdout AFTER death' "a stdout write after the death"
once '\[drvdeath\] kernel console AFTER death' "a raw write after the death"
once '\[drvdeath\] printf of an ordinary task' "the printf of an ordinary task after the death"
in_order "$RECLAIMED_LINE" '\[drvdeath\] printf of an ordinary task' "the printf is not behind the reclaim"
in_order '\[testcon\] served its last line' "$RECLAIMED_LINE" "the console was reclaimed before the driver ended"
in_order "$RECLAIMED_LINE" "$RECORD" "the record is not behind the reclaim"
[ "$RC" -eq 0 ] || fail "$CASE: expected a clean exit 0, got $RC (drvdeath/main.cc names each status)"

# The init counts a failed start and, with no restart, marks main, which uses the console,
# dependency-down: no app runs on a console nobody serves. The init says why on the console the
# kernel took back.
CASE="the driver ends before it receives"
boot "$UNSERVED"
once '\[testcon\] ending before its first receive' "the driver's last word"
once "$FAILED_LINE" "the init's line on the failed start"
once "$RECLAIMED_LINE" "the kernel's line on the driver's death"
if has '\[drvdeath\]'; then
    fail "$CASE: the app ran anyway, on a console with no driver; the failure was not loud"
fi
[ "$RC" -eq "$CANCELLED_STATUS" ] \
  || fail "$CASE: expected KOS_EXIT_CANCELLED ($CANCELLED_STATUS) from a main that never ran, got $RC"

# The receiver's end alone is no death: the console stays the driver's, a non-blocking write is
# refused at once, a blocking writer parks, and a thread faulting in a task of its own leaves its
# record held for the driver. The second thread's exit then ends the task while its entry thread still holds
# the registers: the parked writer waits, the reclaim writes the held record, then the line goes out. That it
# waits for that thread's exit is tests/unit/consoleown's to show. Keying the reclaim on the last receiver writes the
# record before the release.
#
# The kill gate is the app's own: no thread of it can kill root, which runs the init and is of
# another task, any thread of it may cancel another, whichever made it, and a second kill answers
# EBADF. Its verdicts are the app's exit status.
CASE="a driver with no receiver, then its end with the registers held"
boot "$HELD"
has '\[testcon\] the entry thread holds the console registers' || fail "$CASE: no thread took the console's window"
has '\[drvdeath\] published route live' || fail "$CASE: the app's marker never took the published route"
once '\[testcon\] released, ending its task' "the end of the driver's task"
once '\[drvdeath\] blocked line' "the line parked at the driver's death"
in_order "$RECLAIMED_LINE" '\[drvdeath\] blocked line' "the parked line went out before the console was back"
if has '\[testcon\] the entry thread ran past'; then
    fail "$CASE: the thread holding the registers ran its own code past its task's end"
fi
once "$RECORD" "the faulter's record, held for the dead driver,"
once "$RECLAIMED_LINE" "the kernel's line on the driver's death"
once "$DEATH_LINE" "the init's report of the death"
in_order '\[testcon\] released, ending its task' "$RECORD" "the held record reached the wire before the driver's task ended"
in_order "$RECORD" "$RECLAIMED_LINE" "the kernel's line on the driver's death came before the held record it follows"
[ "$RC" -eq 0 ] || fail "$CASE: expected a clean exit 0, got $RC (drvdeath/main.cc names each status)"

echo "PASS: the console returns to the kernel when its driver's task ends, a failed start ends the system, a driver with no receiver parks its writers, and a record held for it is written at its task's end"
