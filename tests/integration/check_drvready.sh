#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# drvready, whose console is the program latecon (user/apps/common/drvready), restarted once. The init
# waits for a console with no deadline of its own, so the driver's budget is the only bound: the first
# instance gives up before its first receive, the kernel takes the console back, and the start is reported
# failed with the errno the driver ended with. The second instance takes long to be ready, and the client,
# which runs only then, is served.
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
    cfail error "the client ran before the restarted instance served"
fi
if has '=== THREAD FAULT ==='; then
    cfail fault "a thread faulted"
fi
jafter never 1 '[latecon] never ready' "the first instance's line"
jafter reclaimed "$AT" 'kernel: console driver task ended, console reclaimed' "the kernel's line on its end"
jafter late "$AT" '[latecon] ready late' "the second instance's line"
_late=$AT
# ETIMEDOUT.
jafter failed 1 'init: `console` failed to start: it ended with status 116 before its first receive' \
    "the init's line on the failed start"
jafter pass "$_late" '[drvready] PASS' "the client's line, served by the second instance"
status_clause "drvready ends with status 0" 0
echo "PASS: a console that never got ready was started again, and its client waited for the one ready late"
