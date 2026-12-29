#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A silicon capture of k64dspi or k64dspi_own (user/apps/frdmk64f/k64dspi): the client's verdicts
# through the SPI class, after the packaged k64dspi's up line (`service`), or with no such line where
# the client drives the controller itself (`own`). A build with K64DSPI_LOOPBACK
# owes every loopback case and the loopback verdict, otherwise the LAN9252 BYTE_TEST verdict. Both
# replies come from a bench fitting, a SOUT-to-SIN jumper (`dspi0-loopback`) or the EasyCAT shield
# (`lan9252`): where the rig declares none, a completed transfer reading back the wrong bytes
# (MISMATCH) is owed, and a refused open or a failed transfer (FAIL) still fails.
#
#   KOS_CAPTURE=<log> check_k64dspi.sh <board-build> <kickos-source> <cmake> <service|own>

set -u
. "$(dirname "$0")/../lib/gate.sh"

USAGE="usage: KOS_CAPTURE=<log> check_k64dspi.sh <board-build> <kickos-source> <cmake> <service|own>"
BUILD="${1:?$USAGE}"
WHO="${4:-}"
case "$WHO" in
    service|own) ;;
    *) fail "$USAGE" ;;
esac
[ -f "$BUILD/CMakeCache.txt" ] || jfail no-cache "no $BUILD/CMakeCache.txt to read the build's mode from"
judge_capture k64dspi

LOOPBACK=0
_peer=lan9252
if grep -q '^K64DSPI_LOOPBACK:BOOL=ON' "$BUILD/CMakeCache.txt"; then
    LOOPBACK=1
    _peer=dspi0-loopback
fi
if has_e '^\[k64dspi\] ERROR'; then
    jfail error "k64dspi reported a failure"
fi
if has_e '^\[k64dspi\] .*FAIL'; then
    jfail error "k64dspi reported a refused open or a failed transfer"
fi
if has_e '^\[k64dspi\] BYTE_TEST attempt [0-9]+: .*\(xfer ERR'; then
    jfail xfer "a BYTE_TEST transfer failed"
fi
_up='[k64dspi] SPI service up (polled FIFO, GPIO CS)'
if [ "$WHO" = service ]; then
    jafter driver-up 1 "$_up" "k64dspi's up line"
else
    if has_f "$_up"; then
        jfail posture "a service came up in the image that drives the controller itself"
    fi
    AT=1
fi
jafter device-open "$AT" '[k64dspi] device open rc=0 achieved=' "the client's successful device open" part

_v_pass='[k64dspi] loopback PASS (the SPI bus echoes tx == rx)'
_v_mm='[k64dspi] loopback MISMATCH (every transfer completed, rx != tx)'
_bt_pass='[k64dspi] LAN9252 BYTE_TEST PASS: ESC SPI link OK (read 0x87654321)'
_bt_mm='[k64dspi] LAN9252 BYTE_TEST MISMATCH: no valid signature'

_cases="single-byte loopback|multi-byte loopback|zero-tx loopback|two-segment transaction (one CS bracket)|two transfers in a transaction"
if [ "$LOOPBACK" -eq 1 ]; then
    jafter case "$AT" '[k64dspi] device open: PASS' "loopback case device open"
    _ifs="$IFS"
    IFS='|'
    for _case in $_cases; do
        IFS="$_ifs"
        if wired "$_peer"; then
            jafter case "$AT" "[k64dspi] $_case: PASS" "loopback case $_case"
        else
            _from="$AT"
            after_at "$_from" "[k64dspi] $_case: PASS"
            if [ -z "$AT" ]; then
                jafter case "$_from" "[k64dspi] $_case: MISMATCH" "loopback case $_case"
            fi
        fi
    done
    IFS="$_ifs"
    if wired "$_peer"; then
        jafter loopback "$AT" "$_v_pass" "loopback verdict"
        echo "PASS: k64dspi's client looped every case back through the bus"
        exit 0
    fi
    _from="$AT"
    after_at "$_from" "$_v_pass"
    if [ -z "$AT" ]; then
        jafter loopback "$_from" "$_v_mm" "loopback verdict"
    fi
    cnot_evaluated "the bus peer (bench wiring absent)"
    echo "PASS: k64dspi's client completed every loopback transfer through the bus"
    exit 0
fi
if wired "$_peer"; then
    jafter byte-test "$AT" "$_bt_pass" "BYTE_TEST verdict"
    echo "PASS: k64dspi's client read the LAN9252 signature through the bus"
    exit 0
fi
jafter byte-test "$AT" '[k64dspi] BYTE_TEST attempt 1: ' "the first BYTE_TEST transfer" part
_from="$AT"
after_at "$_from" "$_bt_pass"
if [ -z "$AT" ]; then
    jafter byte-test "$_from" "$_bt_mm" "BYTE_TEST verdict" part
fi
cnot_evaluated "the bus peer (bench wiring absent)"
echo "PASS: k64dspi's client completed every BYTE_TEST transfer through the bus"
