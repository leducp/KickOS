#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# One boot of ubsanwit in a UBSan build of the sim: the program stops at its undefined shift, and the
# address its fault report gives is that line's.
#
#   check_ubsanwit.sh <ubsanwit image> <addr2line>

set -u
. "$(dirname "$0")/../lib/gate.sh"
: "${SIM_TIMEOUT:=15}"

run_image "${1:?usage: check_ubsanwit.sh <ubsanwit image> <addr2line>}"

has "^ubsanwit: shifting" || fail "the program never reached its shift"
if has "^ubsanwit: went on"; then
    fail "the program went on past an undefined shift"
fi
has "THREAD FAULT.*'main' killed" || fail "no fault report of the program"
pc="$(printf '%s\n' "$OUT" | sed -n 's/^ *PC=\(0x[0-9a-f]*\) .*$/\1/p')"
[ -n "$pc" ] || fail "the fault report gives no address"
at="$("${2:?usage: check_ubsanwit.sh <ubsanwit image> <addr2line>}" -e "$1" "$pc")"
want="$(grep -n '1 << width' "$(dirname "$0")/../../user/apps/common/ubsanwit/main.cc" | cut -d: -f1)"
case "$at" in
    */ubsanwit/main.cc:"$want" | */ubsanwit/main.cc:"$want "*) ;;
    *) fail "the address $pc is at $at, not at line $want of ubsanwit/main.cc" ;;
esac
echo "PASS: a UBSan build stops a program at its undefined operation, and names where"
