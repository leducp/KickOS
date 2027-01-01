#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# drvready, whose console is the program latecon (user/apps/common/drvready), restarted once. The init
# waits for a console with no deadline of its own, so the driver's budget is the only bound: the first
# instance gives up before its first receive, the kernel takes the console back, and the start is reported
# failed with the errno the driver ended with. The client starts ahead of the console: on one core its first
# line is the kernel console's. On several the init may hand the console over first, and the line waits for the
# second instance, as the client's first send always does.
#
#   check_drvready.sh <drvready>
#   KOS_CAPTURE=<log> check_drvready.sh <board-build> <kickos-source> <cmake>

set -u
. "$(dirname "$0")/../lib/gate.sh"

if judging_capture; then
    judge_capture drvready
else
    run_image "${1:?usage: check_drvready.sh <drvready>}"
    assert_no_panic "a panic in drvready"
fi

if has_e '^\[drvready\] FAIL'; then
    cfail error "the client was served by no restarted instance"
fi
if has '=== THREAD FAULT ==='; then
    cfail fault "a thread faulted"
fi
jafter early 1 '[drvready] early' "the client's first line"
_never=$AT
if has '# smp sched: '; then
    _never=1
fi
jafter never "$_never" '[latecon] never ready' "the first instance's line"
jafter reclaimed "$AT" 'kernel: console driver task ended, console reclaimed' "the kernel's line on its end"
jafter late "$AT" '[latecon] ready late' "the second instance's line"
_late=$AT
# ETIMEDOUT.
jafter failed 1 'init: `console` failed to start: it ended with status 116 before its first receive' \
    "the init's line on the failed start"
jafter waited "$_late" '[drvready] waited' "the client's first send, which waited for the second instance"
jafter pass "$AT" '[drvready] PASS' "the client's line, served by the second instance"
status_clause "drvready ends with status 0" 0
echo "PASS: a console that never got ready was started again, and its client waited for the one ready late"
