#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# kos_panic wire gate: boot a `panicgate` image under QEMU, or read a silicon capture of one
# with KOS_CAPTURE, and assert the expected panic line reached the wire. This is the positive
# assertion, where check_app_arms.sh's absence one passes trivially when the panic path is never
# taken.
#
# $2 is the literal line expected after the app's case line; $3, when non-empty, is a literal
# that must NOT appear (the tail a truncation drops, or a system panic where only a task may
# end); $4, when non-empty, is a second literal the wire must carry. A fault banner is a
# failure even when the expected line is also present: the panic must come from the
# syscall, not from the kernel dereferencing the caller's pointer.

set -u
. "$(dirname "$0")/../lib/gate.sh"

_usage="usage: check_qemu_panicgate.sh <panicgate.elf> <expected-line> [absent] [also]
       KOS_CAPTURE=<log> check_qemu_panicgate.sh <board-build> <kickos-source> <cmake> <expected-line> [absent] [also]"
if judging_capture; then
    shift 3
    judge_capture panicgate may-panic
else
    elf="${1:?$_usage}"
    shift
fi
expect="${1:?$_usage}"
absent="${2:-}"
also="${3:-}"

if ! judging_capture; then
    need_qemu_machine
    run_image "$elf"
fi

if has "\[panicgate\] ERROR"; then
    cfail returned "kos_panic returned to the caller"
fi
# The arm must have been reached, so a panic cannot be credited to an earlier trap
# during ctors or bring-up.
require_on_wire "[panicgate] case" "the app never reached its kos_panic call" case
if has_e "=== [^=]*(FAULT|TRAP|EXCEPTION)|MPU FAULT: "; then
    cfail fault "the kernel faulted instead of refusing the message pointer"
fi
if has "PANIC STACK NOT SEATED"; then
    cfail seat "the report ran on the caller's stack"
fi
require_on_wire "$expect" "expected panic line missing: $expect" line
_case="$(printf '%s\n' "$OUT" | grep -nF -- '[panicgate] case' | head -n1 | cut -d: -f1)"
_said="$(printf '%s\n' "$OUT" | grep -nF -- "$expect" | head -n1 | cut -d: -f1)"
if [ "$_said" -le "$_case" ]; then
    cfail order "the panic line at $_said precedes the app's case line at $_case"
fi
if [ -n "$absent" ] && printf '%s\n' "$OUT" | grep -qF -- "$absent"; then
    cfail absent "text that must not reach the wire is present: $absent"
fi
if [ -n "$also" ]; then
    require_on_wire "$also" "expected line missing: $also" also
fi

echo "PASS: $expect"
exit 0
