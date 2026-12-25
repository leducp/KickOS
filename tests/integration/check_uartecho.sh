#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A silicon capture of uartecho (user/apps/common/uartecho): /dev/uart1 opened by name, the open
# giving the TXD pad its board row's word over the one it had, its own line heard through the GPIO matrix
# under another word, and heard no more once the pad takes the row's word again.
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
jafter before 1 '[uartecho] PASS RXD on the TXD pad before the open (0)' "TXD pad heard before the open"
jafter open "$AT" '[uartecho] PASS open (' "open by name" part
jafter routed "$AT" '[uartecho] PASS the open gave the TXD pad its row'"'"'s word (0)' "routing done by the open"
jafter heard "$AT" '[uartecho] PASS the line heard on its own pad (31)' "line heard through the matrix"
jafter parked "$AT" '[uartecho] PASS the line heard no more (0)' "input parked with the pad's next word"
jafter pass "$AT" '[uartecho] PASS' "pass verdict"
echo "PASS: the open routed the TXD pad, and UART1 heard its own line through the GPIO matrix, and no more once the pad was given back"
exit 0
