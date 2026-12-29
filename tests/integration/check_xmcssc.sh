#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A silicon capture of xmcssc (user/apps/xmc4800-relax/xmcssc): the client's SSC transfers through
# the bus, every case passing and the loopback verdict, with no panic. They come after the packaged
# xmcssc's up line (`service`), or with no such line where the client drives the channel itself (`own`).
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
_up='[xmcssc] SPI service up (SSC, IRQ-paced, HW CS on SELO0)'
if [ "$WHO" = service ]; then
    jafter driver-up 1 "$_up" "the service's up line"
else
    if has_f "$_up"; then
        jfail posture "a service came up in the image that drives the channel itself"
    fi
    AT=1
fi
jafter bus-open "$AT" '[xmcssc] bus open: PASS' "bus open"
for _case in 'device open' 'single-byte loopback' 'multi-byte loopback' 'zero-tx loopback' \
             'two-segment transaction (one CS bracket)' 'two transfers in a transaction' 'oversized transfer refused'; do
    jafter case "$AT" "[xmcssc] $_case: PASS" "case $_case"
done
jafter loopback "$AT" '[xmcssc] loopback PASS (the SPI bus echoes tx == rx)' "loopback verdict"
echo "PASS: xmcssc ran every SSC case through the bus"
