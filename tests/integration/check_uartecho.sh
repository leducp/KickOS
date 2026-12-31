#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A silicon capture of uartecho (user/apps/common/uartecho): /dev/uart1 opened by name, the open
# taking off the loop that was on before it, its own line heard through the loop once it is on again, and
# heard no more once it is off.
#
#   KOS_CAPTURE=<log> check_uartecho.sh <board-build> <kickos-source> <cmake>

set -u
. "$(dirname "$0")/../lib/gate.sh"

judge_capture uartecho
if has '^=== THREAD FAULT ==='; then
    jfail fault "a thread faulted"
fi
if has_e '^\[uartecho\] FAIL'; then
    jfail error "uartecho reported a failure"
fi
jafter before 1 '[uartecho] PASS the loop on before the open (0)' "loop before the open"
jafter open "$AT" '[uartecho] PASS open (' "open by name" part
jafter routed "$AT" '[uartecho] PASS the open took the loop off (0)' "loop taken off by the open"
jafter heard "$AT" '[uartecho] PASS the line heard through the loop (31)' "line heard through the loop"
jafter parked "$AT" '[uartecho] PASS the line heard no more (0)' "silence once the loop is off"
jafter pass "$AT" '[uartecho] PASS' "pass verdict"
echo "PASS: the open took the loop off, and UART1 heard its own line through it, and no more once it was off again"
exit 0
