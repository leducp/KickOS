#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Fault-dump gate: run the `fault` image (which executes an illegal instruction, or in
# fault_div0 and fault_ldiv0 a divide by zero), and assert: the dump MARKER appears
# EXACTLY ONCE, and the process exits with the status that marker implies. The marker
# presence catches a dump that was enqueued into an armed console ring and lost (the C1
# regression) rather than written synchronously; the exactly-once count catches a dump
# doubled by a re-pushed ring (the drain-reentrancy regression), and on an isolating backend
# a redirect that fired twice. Native run for the sim; QEMU (semihosting) when QEMU_MACHINE
# is set; with KOS_CAPTURE a silicon capture, which carries no exit status.

set -u
. "$(dirname "$0")/../lib/gate.sh"
: "${QEMU_TIMEOUT:=30}"
: "${SIM_TIMEOUT:=15}"

_usage="usage: check_fault_dump.sh <fault.elf> <dump-marker> <expect-status>
       KOS_CAPTURE=<log> check_fault_dump.sh <board-build> <kickos-source> <cmake> <dump-marker>"
if judging_capture; then
    shift 3
    marker="${1:?$_usage}"
    judge_capture fault may-panic
else
    elf="${1:?$_usage}"
    marker="${2:?$_usage}"
    expect_status="${3:?$_usage}"
    run_image "$elf"
fi

ANNOUNCE='[fault] executing'
require_on_wire "$ANNOUNCE" "the fault app never announced its instruction" announce
if has "did not fault"; then
    cfail faulted "the deliberate fault did not trap"
fi
require_single_marker "$marker" "dump lost (enqueued into an undrained ring?)" \
    "dump doubled (ring re-pushed?)"
_said="$(printf '%s\n' "$OUT" | grep -nF -- "$ANNOUNCE" | head -n1 | cut -d: -f1)"
_dump="$(printf '%s\n' "$OUT" | grep -nF -- "$marker" | head -n1 | cut -d: -f1)"
if [ "$_dump" -le "$_said" ]; then
    cfail order "the dump at line $_dump precedes the app's announcement at line $_said, so it is
  not this instruction's"
fi
status_clause "the fault ended the system with the status its marker implies" "${expect_status:-}"
if judging_capture; then
    echo "PASS: fault dump present ('$marker') once"
    exit 0
fi
echo "PASS: fault dump present ('$marker') + exit $expect_status"
exit 0
