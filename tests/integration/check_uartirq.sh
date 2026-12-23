#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Gate on the two device interrupts behind an IRQ-driven UART console, for uartirqwit
# (user/apps/common/uartirqwit) under QEMU.
#
# The image writes three bursts of 240 bytes, one write and so one doorbell each, and sleeps after
# each. Where a doorbell moves one FIFO of <tx-fifo> bytes, the rest of a burst leaves only on
# transmit interrupts: each burst must reach the wire whole and count at least
# 240 / <tx-fifo> - 1 wakes of the driver's IRQ thread. It then reads 64 bytes this gate sends
# once the image says it is ready, and one more byte sent alone, and prints their count and their
# sum. Last it counts the wakes of 100 ms in which nothing moves: a source left armed or a latch
# left set would storm there.
#
# <tx-fifo> 0 is an emulated transmitter that never refuses a byte: the doorbell's pass moves a
# whole burst, so no transmit interrupt is taken, and the last line says so. A burst must then
# cost no more wakes than it has bytes.
#
# The serial port is a pipe, which is how the bytes are sent; its log file is this boot's
# standard output, which is what the poll reads. Nothing reads the pipe's output half: the run
# writes far less than a pipe holds.
#
# usage: check_uartirq.sh <uartirqwit> <tx-fifo>

set -u
. "$(dirname "$0")/../lib/gate.sh"
: "${QEMU_TIMEOUT:=30}"

_usage="usage: check_uartirq.sh <uartirqwit> <tx-fifo>"
elf="${1:?$_usage}"
FIFO="${2:?$_usage}"
require_number "$FIFO" "the bytes the transmitter takes before it refuses"
[ -f "$elf" ] || fail "no image at $elf"
need_qemu_machine
need_qemu
scratch_dir

BURSTS=3
TX_INTERRUPTS=0
BURST=240
RX="0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz+/"
RX_COUNT="$(printf '%s' "$RX" | wc -c)"
RX_SUM="$(printf '%s' "$RX" | od -An -v -tu1 | tr -s ' ' '\n' | awk '{ s += $1 } END { print s }')"
require_number "$RX_SUM" "the sum of the bytes sent"
LONE="Z"
LONE_BYTE="$(printf '%s' "$LONE" | od -An -v -tu1 | tr -d ' ')"
require_number "$LONE_BYTE" "the byte sent alone"

mkfifo "$TMP/u.in" "$TMP/u.out" || fail "mkfifo failed in $TMP"
QEMU_EXTRA="${QEMU_EXTRA:-} -monitor none -chardev pipe,id=kosu,path=$TMP/u,logfile=/dev/stdout,logappend=on -serial chardev:kosu"

# The poll asks its function only once its patterns are on the wire, so the pattern is the first
# line and the function is what waits for the last. Opened read-write: a write-only open of a
# pipe the emulator has left blocks for good.
FED=0
feed_then_last_line() { # <log>
    if [ "$FED" -eq 0 ] && grep -q -F -e '[uartirqwit] rx ready' "$1"; then
        printf '%s' "$RX" 1<>"$TMP/u.in"
        FED=1
    fi
    if [ "$FED" -eq 1 ] && grep -q -F -e '[uartirqwit] lone ready' "$1"; then
        printf '%s' "$LONE" 1<>"$TMP/u.in"
        FED=2
    fi
    grep -q -E '^\[uartirqwit\] (done|FAIL)' "$1"
}
KOS_POLL_UNTIL=feed_then_last_line

poll_image "$elf" '^\[uartirqwit\] start'

assert_no_panic "the image panicked"
has_f '[uartirqwit] start' || fail "no start line: the witness never printed through the driver"
b=0
while [ "$b" -lt "$BURSTS" ]; do
    # Not anchored: a burst the driver has not drained leaves this line behind its tail.
    _line="$(printf '%s\n' "$OUT" \
        | grep -o "\[uartirqwit\] burst $b took=-\{0,1\}[0-9][0-9]* wakes=[0-9][0-9]*" | head -n1)"
    [ -n "$_line" ] || fail "no line for burst $b"
    _took="$(printf '%s\n' "$_line" | sed -n 's/^.* took=\(-\{0,1\}[0-9][0-9]*\) wakes=[0-9][0-9]*$/\1/p')"
    _wakes="$(printf '%s\n' "$_line" | sed -n 's/^.* wakes=\([0-9][0-9]*\)$/\1/p')"
    require_number "$_wakes" "the wake count of burst $b"
    if [ "$_took" != "$BURST" ]; then
        fail "the driver took '$_took' of the $BURST bytes of burst $b: $_line"
    fi
    if [ "$FIFO" -gt 0 ] && [ "$_wakes" -lt $((BURST / FIFO - 1)) ]; then
        fail "burst $b woke the driver's IRQ thread $_wakes time(s). Its one doorbell moves $FIFO
  bytes, and every further FIFO needs a transmit interrupt: the source is not armed, not
  enabled at the controller, or not delivered"
    fi
    if [ "$_wakes" -gt "$BURST" ]; then
        fail "burst $b woke the driver's IRQ thread $_wakes times for $BURST bytes: a wake that
  moves no byte is a source left armed over an idle transmitter"
    fi
    if [ "$_wakes" -gt 1 ]; then
        TX_INTERRUPTS=1
    fi
    _letter="$(printf "\\$(printf '%o' $((65 + b)))")"
    _whole="$(printf '%s\n' "$OUT" | grep -c "^$_letter\{$((BURST - 1))\}\$")" || _whole=0
    if [ "$_whole" -ne 1 ]; then
        fail "burst $b is on the wire $_whole time(s) whole: bytes the driver took never left"
    fi
    echo "   burst $b: $BURST bytes on the wire over $_wakes wake(s)"
    b=$((b + 1))
done

if [ "$FED" -eq 0 ]; then
    fail "the image never said it was ready to read, so nothing was sent"
fi
_rx="$(printf '%s\n' "$OUT" | grep '^\[uartirqwit\] rx=' | head -n1)"
[ -n "$_rx" ] || fail "no receive line: the image did not get past its read in ${QEMU_TIMEOUT}s"
_want="[uartirqwit] rx=$RX_COUNT sum=$RX_SUM err=0 rx_bytes=$RX_COUNT rx_dropped=0"
if [ "$_rx" != "$_want" ]; then
    fail "the image read '$_rx' where '$_want' was sent. Nothing rings the doorbell while it
  reads, so only the receive interrupt moves a byte to it"
fi
echo "   $RX_COUNT bytes received, their sum the one sent"
if [ "$FED" -ne 2 ]; then
    fail "the image never asked for the byte sent alone"
fi
_lone="$(printf '%s\n' "$OUT" | grep '^\[uartirqwit\] lone=' | head -n1)"
_want="[uartirqwit] lone=1 byte=$LONE_BYTE err=0"
if [ "$_lone" != "$_want" ]; then
    fail "the image read '$_lone' where '$_want' was sent. One byte reaches no receive level
  above one: it arrives on the receive timeout, or it waits for a byte that never comes"
fi
echo "   one byte sent alone received"
_idle="$(printf '%s\n' "$OUT" | grep '^\[uartirqwit\] idle wakes=' | head -n1)"
if [ "$_idle" != "[uartirqwit] idle wakes=0" ]; then
    fail "'$_idle' where nothing moved: a source left armed or a latch left set keeps the
  driver's line asserted"
fi
if has_f '[uartirqwit] FAIL'; then
    fail "uartirqwit reported FAIL"
fi
has_f '[uartirqwit] done' || fail "the image did not reach its last line"

_tx="every burst left on transmit interrupts"
if [ "$TX_INTERRUPTS" -eq 0 ]; then
    _tx="NOT WITNESSED: a transmit interrupt (the emulated transmitter refused no byte)"
fi
echo "PASS: the host's bytes arrived on the receive interrupt and the idle line stayed quiet;
  $_tx"
exit 0
