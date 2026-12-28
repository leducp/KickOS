#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A silicon capture of uartserve (user/apps/common/uartserve): the packaged UART driver serving UART1
# beside the console. Nothing is wired to UART1, so the capture shows its set-up and its transmitter
# running, not its bytes.
#
#   KOS_CAPTURE=<log> check_uartserve_board.sh <board-build> <kickos-source> <cmake>

set -u
. "$(dirname "$0")/../lib/gate.sh"

judge_capture uartserve
if has '^=== THREAD FAULT ==='; then
    jfail fault "a thread faulted"
fi
if has_e '^\[uartserve\] FAIL'; then
    jfail error "uartserve reported a failure"
fi
jafter configure 1 '[uartserve] PASS configure (' "rate set by the client" part
jafter refused "$AT" '[uartserve] PASS a rate past the divider refused (' "refusal of a rate the divider cannot reach" part
jafter drain "$AT" '[uartserve] PASS drain (0)' "transmitter drained at the new rate"
jafter pass "$AT" '[uartserve] PASS' "pass verdict"
echo "PASS: UART1 served beside the console, its rate set by the client and its transmitter drained"
exit 0
