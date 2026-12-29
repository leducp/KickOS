#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A packaged driver's READINESS LATCH: drvready, whose console is the packaged driver latecon
# (user/apps/common/drvready), with one restart.
#
# The interrupt thread of the first instance never sets the latch. The service thread's wait runs out
# (KOS_DRV_READY_WAIT) and its trap ends the whole task, the stuck thread with it: the console goes back
# to the kernel, which writes the trap's record. The init waits on the task with no deadline of its own, so the
# driver's budget is the only bound. The second instance sets the latch 50 ms after its service
# thread began to wait, wakes it, and serves the client.
#
# usage: check_sim_drvready.sh <drvready>

set -u
. "$(dirname "$0")/../lib/gate.sh"
APP="${1:?usage: check_sim_drvready.sh <drvready>}"
[ -x "$APP" ] || fail "no image at $APP"

OUT="$(timeout "${SIM_TIMEOUT:-30}" "$APP" 2>&1)"
RC=$?
printf '%s\n' "$OUT"

once() { # <pattern> <why not>
    [ "$(printf '%s\n' "$OUT" | grep -c -- "$1")" -eq 1 ] || fail "$2"
}
if has 'must NOT reach the wire'; then
    fail "the console was never published, so the record below would prove no reclaim"
fi
if has 'KERNEL PANIC'; then
    fail "the system panicked, so the reclaim cannot be attributed to the timeout path"
fi
once '\[latecon\] ready never set' "the first instance did not stop exactly once"
once "$(thread_fault_re console)" "the expired wait did not end in exactly one trap, written once by the kernel"
once 'kernel: console driver task ended, console reclaimed' "the console was not given back exactly once"
if has '\[latecon\] ran past the end of its task'; then
    fail "the stuck thread ran its own code past its wait, so the task's end did not stop it at once"
fi
once '\[latecon\] ready woke its parked receiver' \
  "the publish woke no parked receiver, so the latch was never waited on or never woken"
once '^\[drvready\] PASS$' "the restarted instance did not serve the client"
[ "$RC" -eq 0 ] || fail "expected a clean exit 0, got $RC"

echo "PASS: a wait on the latch that runs out ends its task, which restarts, and a late publish wakes its receiver"
