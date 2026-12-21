#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Gate on the two device interrupts behind an IRQ-driven UART console, for uartirqwit
# (user/apps/common/uartirqwit) under QEMU. One boot, read through two channels.
#
#   the image     writes three bursts of 240 bytes, one write and so one doorbell each, and sleeps
#                 after each. Where a doorbell moves one FIFO of <tx-fifo> bytes, the rest of a
#                 burst leaves only on transmit interrupts: each burst must reach the wire whole
#                 and count at least 240 / <tx-fifo> - 1 wakes of the driver's IRQ thread. It then
#                 reads 64 bytes this gate sends once the image says it is ready, and one more
#                 byte sent alone, and prints their count and their sum. Last it counts the wakes
#                 of 100 ms in which nothing moves: a source left armed or a latch left set would
#                 storm there.
#   the emulator  with <trace> `plic`, QEMU's trap log must hold the supervisor external
#                 interrupts those wakes took, all on the hart the driver's core names. With
#                 `gic`, QEMU's GIC trace must hold acknowledges of the console's interrupt
#                 <intid>, all by the CPU the driver's core names. With `none` nothing is read
#                 of the emulator.
#
# <tx-fifo> 0 is an emulated transmitter that never refuses a byte: the doorbell's pass moves a
# whole burst, so no transmit interrupt is taken, and the last line says so. A burst must then
# cost no more wakes than it has bytes.
#
# The serial port is a pipe, which is how the bytes are sent; its log file is this boot's
# standard output, which is what the poll reads. Nothing reads the pipe's output half: the run
# writes far less than a pipe holds.
#
# THE EMULATOR COMPLETES A CLAIM WHATEVER THE ENABLE BIT SAYS, and forwards nothing again for a
# source still asserted at its completion, so no arm here sees when the completion is written.
#
# usage: check_uartirq.sh <uartirqwit> <hart> <tx-fifo> plic|none|gic [<intid>]

set -u
. "$(dirname "$0")/../lib/gate.sh"
: "${QEMU_TIMEOUT:=30}"

_usage="usage: check_uartirq.sh <uartirqwit> <hart> <tx-fifo> plic|none|gic [<intid>]"
elf="${1:?$_usage}"
hart="${2:?$_usage}"
FIFO="${3:?$_usage}"
trace="${4:?$_usage}"
INTID="${5:-}"
require_number "$hart" "the hart the driver runs on"
require_number "$FIFO" "the bytes the transmitter takes before it refuses"
case "$trace" in
    plic) [ "$FIFO" -gt 0 ] || fail "the trap log's count is owed by a transmitter that refuses" ;;
    gic) require_number "$INTID" "the console's interrupt at the GIC" ;;
    none) ;;
    *) fail "$_usage" ;;
esac
[ -f "$elf" ] || fail "no image at $elf"
need_qemu_machine
need_qemu
if [ "$trace" = plic ] && ! "$QEMU_BIN" -d 'help' 2>&1 | grep -qE "^int[ ,]"; then
    echo "SKIP: $QEMU_BIN reports no 'int' log item, so the emulator-side channel is unavailable"
    exit 77
fi
# One event per GIC version; the machine has one of the two.
GIC_EVENTS="gic_acknowledge_irq gicv3_icc_iar1_read"
if [ "$trace" = gic ]; then
    for _event in $GIC_EVENTS; do
        if ! "$QEMU_BIN" -trace help 2>/dev/null | grep -qx "$_event"; then
            echo "SKIP: $QEMU_BIN traces no $_event, so the emulator-side channel is unavailable"
            exit 77
        fi
    done
fi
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
TRACE="$TMP/int.log"
QEMU_EXTRA="${QEMU_EXTRA:-} -monitor none -chardev pipe,id=kosu,path=$TMP/u,logfile=/dev/stdout,logappend=on -serial chardev:kosu"
if [ "$trace" = plic ]; then
    QEMU_EXTRA="$QEMU_EXTRA -d int -D $TRACE"
fi
if [ "$trace" = gic ]; then
    for _event in $GIC_EVENTS; do
        QEMU_EXTRA="$QEMU_EXTRA -trace $_event"
    done
    QEMU_EXTRA="$QEMU_EXTRA -D $TRACE"
fi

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

# --- Channel 1: what the image said --------------------------------------------------------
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
if [ "$trace" = none ]; then
    echo "PASS: the host's bytes arrived on the receive interrupt and the idle line stayed quiet;
  $_tx"
    exit 0
fi

# --- Channel 2: what the emulator said -----------------------------------------------------
require_nonempty "$TRACE" "QEMU wrote no trap log at $TRACE, so the emulator's channel is
  unknown rather than negative"
if [ "$trace" = gic ]; then
    # GICv2: "gic_acknowledge_irq  cpu 0 acknowledged irq 33". GICv3: "gicv3_icc_iar1_read GICv3
    # ICC_IAR1 read cpu 0x0 value 0x21". The timer's acknowledges are the control.
    _acks="$(awk -v intid="$INTID" -v hart="$hart" '
        function field(name,    i) {
            for (i = 2; i < NF; i++) {
                if ($i == name) {
                    return $(i + 1)
                }
            }
            return ""
        }
        $1 == "gic_acknowledge_irq" {
            any++
            if (field("irq") == intid) {
                all++
                if (field("cpu") == hart) {
                    on++
                }
            }
        }
        $1 == "gicv3_icc_iar1_read" {
            any++
            if (field("value") == sprintf("0x%x", intid)) {
                all++
                if (field("cpu") == sprintf("0x%x", hart)) {
                    on++
                }
            }
        }
        END { printf "%d %d %d\n", any, all, on }' "$TRACE")"
    _any="${_acks%% *}"
    _on="${_acks##* }"
    _all="${_acks#* }"
    _all="${_all%% *}"
    require_number "$_any" "the acknowledge count"
    require_number "$_all" "the count of the console interrupt's acknowledges"
    require_number "$_on" "the count of the console interrupt's acknowledges on CPU $hart"
    if [ "$_any" -eq 0 ]; then
        sed -n '1,5p' "$TRACE"
        fail "the trace carries no interrupt acknowledge, which every boot produces for its timer:
  the trace's format has moved, and this parse cannot tell an absence from a failure to read"
    fi
    # The 64 bytes and the byte sent alone each take one at least.
    if [ "$_all" -lt 2 ]; then
        fail "QEMU traced $_all acknowledge(s) of interrupt $INTID where the bytes the host sent
  owe two at least: the wakes the image counted did not come from the device"
    fi
    if [ "$_all" -ne "$_on" ]; then
        fail "QEMU traced $((_all - _on)) acknowledge(s) of interrupt $INTID off CPU $hart: the
  line is routed to a core that is not its driver's"
    fi
    echo "PASS: the host's bytes arrived on the receive interrupt and the idle line stayed quiet;
  QEMU's trace holds $_all acknowledge(s) of interrupt $INTID, all by CPU $hart;
  $_tx"
    exit 0
fi
# The privilege probe reads a machine CSR from supervisor mode once per hart, on every boot.
# Anchored at ^ and not at $: GNU grep counts a CR as part of the line and ugrep does not.
ctl="$(grep -c '^riscv_cpu_do_interrupt: hart:[0-9][0-9]*, async:0, cause:0*2,.*desc=illegal_instruction' "$TRACE")" || ctl=0
require_number "$ctl" "the control event count"
if [ "$ctl" -eq 0 ]; then
    sed -n '1,5p' "$TRACE"
    fail "the trap log carries no privilege-probe trap, which every boot produces: the log's
  format has moved, and this parse cannot tell an absence from a failure to read"
fi
ext="$(grep -c "^riscv_cpu_do_interrupt: hart:$hart, async:1, cause:0*9," "$TRACE")" || ext=0
all="$(grep -c '^riscv_cpu_do_interrupt: hart:[0-9][0-9]*, async:1, cause:0*9,' "$TRACE")" || all=0
require_number "$ext" "the external interrupt count"
require_number "$all" "the external interrupt count over every hart"
owed=$((BURSTS * (BURST / FIFO - 2) + 1))
if [ "$ext" -lt "$owed" ]; then
    fail "QEMU logged $ext supervisor external interrupt(s) on hart $hart where the bursts and
  the receive owe at least $owed: the wakes the image counted did not come from the device"
fi
if [ "$all" -ne "$ext" ]; then
    fail "QEMU logged $((all - ext)) supervisor external interrupt(s) off hart $hart: the line
  is enabled in a context that is not its routed core's"
fi

echo "PASS: $_tx and the host's bytes arrived on the
  receive interrupt; QEMU's trap log holds $ext supervisor external interrupt(s), all on hart $hart"
exit 0
