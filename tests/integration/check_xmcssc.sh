#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A silicon capture of xmcssc (user/apps/xmc4800-relax/xmcssc): the client's SSC transfers through
# the bus, every case passing and the loopback verdict, with no panic. The client connected to that bus
# (`service`), or opened it and drives the channel itself, a std::thread of the task reading a
# register of it (`own`).
#
#   KOS_CAPTURE=<log> check_xmcssc.sh <board-build> <kickos-source> <cmake> <service|own>

set -u
. "$(dirname "$0")/../lib/gate.sh"

WHO="${4:-}"
case "$WHO" in
    service|own) ;;
    *) fail "usage: KOS_CAPTURE=<log> check_xmcssc.sh <board-build> <kickos-source> <cmake> <service|own>" ;;
esac
judge_capture xmcssc

if has_e '^\[xmcssc\] ERROR|: FAIL'; then
    jfail error "xmcssc reported a failure"
fi
_call=connect
_last='oversized transfer refused'
if [ "$WHO" = own ]; then
    _call=open
    _last='long transfer'
fi
jafter bus 1 "[xmcssc] bus $_call: PASS" "the client's bus $_call"
if [ "$WHO" = own ]; then
    jafter sibling "$AT" '[xmcssc] std::thread reads the channel: PASS' "the channel read by a second thread of the task"
fi
for _case in 'device open' 'single-byte loopback' 'multi-byte loopback' 'zero-tx loopback' \
             'one buffer both ways' 'two transfers in a transaction' "$_last"; do
    jafter case "$AT" "[xmcssc] $_case: PASS" "case $_case"
done
jafter loopback "$AT" '[xmcssc] loopback PASS (the SPI bus echoes tx == rx)' "loopback verdict"
echo "PASS: xmcssc ran every SSC case through the bus"
