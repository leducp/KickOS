#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Judges a pizero2350-amp2 capture of the ampping partition and its ACCESSCTRL witness:
# node 0's readback of UART0's register, node 0's read
# of its own UART0, and the four rounds across.
#
#   KOS_CAPTURE=<log> check_pizero_amp_gate.sh <board-build> <kickos-source> <cmake>
#
# A finding is `FAIL: <token>: <prose>`, the token a planted row of
# tests/static/check_app_judges.sh names.
#
# Only a capture is judged: no emulator runs this partition. Node 0's kernel alone has a console,
# and node 1's tasks write through node 0's relay, so the boot judged opens at the last banner
# ahead of the last readback line, which node 0 prints before it launches node 1.

set -u
. "$(dirname "$0")/../lib/gate.sh"
. "$(dirname "$0")/../lib/ampping_rounds.sh"

USAGE="usage: KOS_CAPTURE=<log> check_pizero_amp_gate.sh <board-build> <kickos-source> <cmake>"
: "${1:?$USAGE}" "${2:?$USAGE}" "${3:?$USAGE}"
if [ -z "${KOS_CAPTURE:-}" ]; then
  jfail no-capture "no KOS_CAPTURE: this partition is judged from a silicon capture only"
fi
[ -s "$KOS_CAPTURE" ] || jfail no-capture "no capture at $KOS_CAPTURE"

BANNER_RE="$KOS_BANNER_TITLE_ERE|^K [0-9]"
READBACK_RE='^# accessctrl: 0xa0 = 0x[0-9a-f]+$'

_at="$(tr -d '\r' < "$KOS_CAPTURE" | awk -v banner="$BANNER_RE" -v readback="$READBACK_RE" '
  $0 ~ banner { b = NR }
  $0 ~ readback { at = b }
  END { print at }')"
if [ -z "$_at" ]; then
  jfail readback "$KOS_CAPTURE holds no '# accessctrl: 0xa0' line after a banner"
fi
OUT="$(tr -d '\r' < "$KOS_CAPTURE" | sed -n "${_at},\$p")"
echo "== judging the boot at line $_at of $KOS_CAPTURE =="

rc=0

_banners="$(printf '%s\n' "$OUT" | grep -cE "$BANNER_RE")"
if [ "$_banners" -gt 1 ]; then
  bad "banners: $_banners banners in the judged boot, where node 1's kernel has no console"
fi

# Node 0 granted UART0, which runs on core 0: DBG, CORE0, SP and SU set; CORE1, NSP and NSU
# clear; DMA whatever reset left (RP2350 datasheet, Table 952).
if one "$READBACK_RE" readback "UART0's ACCESSCTRL readback"; then
  _img="$(printf '%s\n' "$OUT" | sed -n 's/^# accessctrl: 0xa0 = 0x\([0-9a-f]*\)$/\1/p')"
  if [ "${#_img}" -gt 8 ]; then
    bad "readback: UART0's ACCESSCTRL readback 0x$_img is wider than a register"
  elif [ $((0x$_img & ~0x40)) -ne $((0x9C)) ]; then
    bad "readback: UART0's ACCESSCTRL reads 0x$_img: want DBG, CORE0, SP and SU alone beside DMA (0x9c or 0xdc)"
  fi
fi

one "^ampping: gate: node 0 read 0x11 from its uart0$" gate "node 0's read of its uart0"
ampping_rounds

if [ "$rc" -ne 0 ]; then
  exit 1
fi
echo "PASS: ACCESSCTRL reads back UART0 as node 0's core's alone; node 0 read 0x11; node 1's announcement came whole through node 0's relay; four rounds across"
