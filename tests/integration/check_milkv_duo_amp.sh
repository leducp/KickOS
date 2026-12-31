#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Judges a milkv-duo-amp2 capture of the ampping partition: one boot, node 1's announcement through node
# 0's relay, and the four rounds across.
#
#   KOS_CAPTURE=<log> check_milkv_duo_amp.sh <board-build> <kickos-source> <cmake>
#
# A finding is `FAIL: <token>: <prose>`, the token a planted row of
# tests/static/check_app_judges.sh names.
#
# Only a capture is judged: no emulator runs this partition. Node 0's kernel alone has a console, so the
# boot judged opens at the last banner.

set -u
. "$(dirname "$0")/../lib/gate.sh"
. "$(dirname "$0")/../lib/ampping_rounds.sh"

USAGE="usage: KOS_CAPTURE=<log> check_milkv_duo_amp.sh <board-build> <kickos-source> <cmake>"
: "${1:?$USAGE}" "${2:?$USAGE}" "${3:?$USAGE}"
if [ -z "${KOS_CAPTURE:-}" ]; then
  jfail no-capture "no KOS_CAPTURE: this partition is judged from a silicon capture only"
fi
[ -s "$KOS_CAPTURE" ] || jfail no-capture "no capture at $KOS_CAPTURE"

_at="$(tr -d '\r' < "$KOS_CAPTURE" | awk -v banner="$KOS_BANNER_TITLE_ERE" '$0 ~ banner { b = NR } END { print b }')"
[ -n "$_at" ] || jfail banner "$KOS_CAPTURE holds no banner"
OUT="$(tr -d '\r' < "$KOS_CAPTURE" | sed -n "${_at},\$p")"
echo "== judging the boot at line $_at of $KOS_CAPTURE =="

rc=0
_stopped="$(printf '%s\n' "$OUT" | grep -c '^KickOS: node 1 ')"
if [ "$_stopped" -ne 0 ]; then
  bad "stopped: node 0's kernel says that node 1 stopped or has no image"
fi
ampping_rounds

if [ "$rc" -ne 0 ]; then
  exit 1
fi
echo "PASS: node 1's announcement came whole through node 0's relay; four rounds across"
