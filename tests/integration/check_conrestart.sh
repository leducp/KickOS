#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A console driver that prints at its start, restarted: conrestart, whose console is the program condrv
# ending after two lines, with one restart.
# condrv prints through kos_print before it serves. A thread of the task serving the console has
# no stdout, so that print takes the kernel console, which refuses it at once; were its stdout
# the endpoint it serves, the print would wait on its own receiver, and neither instance would
# ever be ready.
#
# A line parked on the console when its driver dies waits for the restart, which the init can
# still make, and reaches the restarted instance. Once the init is out of restarts, standard output is the
# kernel console: main's last line and the printf of a task that holds nothing go there.
#
# usage: check_conrestart.sh <conrestart>

set -u
. "$(dirname "$0")/../lib/gate.sh"
run_image "${1:?usage: check_conrestart.sh <conrestart>}"
assert_no_panic "a panic in conrestart"

count_of() { printf '%s\n' "$OUT" | grep -cF -- "$1"; }
once() { # <text> <what>
    [ "$(count_of "$1")" -eq 1 ] || fail "$2 did not reach the wire exactly once"
}

if has 'failed to start'; then
    fail "a start of the console driver failed: its print at start did not return"
fi
if has 'must NOT reach the wire'; then
    fail "a line written by the driver at its start reached the wire"
fi
RECLAIMED='kernel: console driver task ended, console reclaimed'
[ "$(count_of '[condrv] up')" -eq 2 ] \
  || fail "the console driver did not come up twice, first and restarted"
# Each instance's death gives the console back to the kernel, which says so.
[ "$(count_of "$RECLAIMED")" -eq 2 ] \
  || fail "the kernel's line on a driver's death did not reach the wire once per death"
once "[conrestart] parked across the driver" "the line parked at the driver's death"
once '[conrestart] past the last instance' "the line written once the init was out of restarts"
once '[conrestart] printf of an ordinary task' "the printf of an ordinary task"
jafter first 1 '[conrestart] served by the first instance, its last line' "the first instance's last line"
jafter died "$AT" "$RECLAIMED" "the kernel's line on the first instance's end"
jafter again "$AT" '[condrv] up' "the restarted instance"
jafter parked "$AT" '[conrestart] parked across the driver' "the parked line, served by the restarted instance" part
jafter gone "$AT" "$RECLAIMED" "the kernel's line on the second instance's end"
jafter last "$AT" '[conrestart] past the last instance' "main's line on the kernel console" part
jafter plain "$AT" '[conrestart] printf of an ordinary task' "the printf of an ordinary task" part
status_clause "conrestart ends with status 0 (conrestart/main.cc names each status)" 0

echo "PASS: a line waits for a console driver's restart, and once it is gone for good every task prints on the kernel console"
