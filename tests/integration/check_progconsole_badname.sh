#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A console's program that cannot open its UART, for progconsole_badname (user/apps/common/progconsole)
# under QEMU. It ends before it serves, at its start and at its one restart, and each time the kernel takes
# the console back: the init's reason for both must reach the wire, its client is refused, and the system ends.
#
#   check_progconsole_badname.sh <image>

set -u
. "$(dirname "$0")/../lib/gate.sh"
elf="${1:?usage: check_progconsole_badname.sh <image>}"
run_image "$elf"
assert_no_panic "a panic in progconsole_badname"
count_of() { printf '%s\n' "$OUT" | grep -cxF "$1"; }
_why='init: `console` failed to start: it ended with status 2 before its first receive'
_n="$(count_of "$_why")" || _n=0
[ "$_n" -eq 2 ] || fail "the init said why the console failed $_n time(s), and it failed twice"
_n="$(count_of 'kernel: console driver task ended, console reclaimed')" || _n=0
[ "$_n" -eq 2 ] || fail "the kernel took the console back $_n time(s), and it was handed over twice"
has_e '^\[progconsole\] ERROR: .* \(-111\)$' || fail "the client was not refused with ECONNREFUSED"
[ "$RC" -ne 124 ] || fail "the system did not end"
echo "PASS: a console that fails to start is taken back, and the init says why"
