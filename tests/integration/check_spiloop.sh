#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A silicon capture of spiloop (user/apps/common/spiloop): transfers on the board's /dev/spi0 that must
# read back what they sent, on a bus the program connected to (`service`) or on one it opened and drives
# itself (`own`). The bytes come back over a wire, the bench fitting
# `spi0-loopback`: where the rig declares none, a completed transfer that read other bytes (MISMATCH) is
# owed, and a refused open or a failed transfer (FAIL) still fails.
#
#   KOS_CAPTURE=<log> check_spiloop.sh <board-build> <kickos-source> <cmake> <service|own>

set -u
. "$(dirname "$0")/../lib/gate.sh"

WHO="${4:-}"
case "$WHO" in
    service|own) ;;
    *) fail "usage: KOS_CAPTURE=<log> check_spiloop.sh <board-build> <kickos-source> <cmake> <service|own>" ;;
esac
judge_capture spiloop

if has_e '^\[spiloop\] .*FAIL'; then
    jfail error "a refused open or a failed transfer"
fi
_call=connect
if [ "$WHO" = own ]; then
    _call=open
fi
jafter bus 1 "[spiloop] bus $_call: PASS" "the program's bus $_call"
jafter open "$AT" '[spiloop] device open: PASS' "device open"

echo_case() { # <label>
    if wired spi0-loopback; then
        jafter case "$AT" "[spiloop] $1: PASS" "case $1"
        return
    fi
    _from="$AT"
    after_at "$_from" "[spiloop] $1: PASS"
    if [ -z "$AT" ]; then
        jafter case "$_from" "[spiloop] $1: MISMATCH" "case $1"
    fi
}
echo_case 'single-byte loopback'
echo_case 'multi-byte loopback'
echo_case 'zero-tx loopback'
echo_case 'two-segment transaction (one CS bracket)'
echo_case 'two transfers in a transaction'
echo_case 'longest transfer'
jafter fastest "$AT" '[spiloop] device open at the fastest: PASS' "device open at the fastest rate"
echo_case 'longest transfer'
jafter close "$AT" '[spiloop] bus close: PASS' "bus close"
if wired spi0-loopback; then
    jafter loopback "$AT" '[spiloop] loopback PASS (the SPI bus echoes tx == rx)' "loopback verdict"
    echo "PASS: spiloop read every transfer back over the wire"
    exit 0
fi
jafter loopback "$AT" '[spiloop] loopback ' "loopback verdict" part
cnot_evaluated "the echoed bytes (bench wiring absent)"
echo "PASS: spiloop completed every transfer"
