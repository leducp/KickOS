#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# The twin witness: the system of tests/integration/driver_witness under <composition>, in which two
# tasks run the driver twin, each on a line at another index of its device, built against the build's
# installed package and run under QEMU. Its client calls both in turn, three rounds. The run passes when
# each round shows the first on index 1 and the second on index 2, each with its own count of calls, and
# the system ends with status 0: an instance has its own arguments, line and memory.
#
#   check_driver_twin.sh <kickos-build> <kickos-source> <cmake> <composition>

set -u
. "$(dirname "$0")/../lib/gate.sh"
: "${QEMU_TIMEOUT:=30}"

USAGE="usage: check_driver_twin.sh <kickos-build> <kickos-source> <cmake> <composition>"
KICKOS_BUILD="${1:?$USAGE}"
KICKOS_SRC="${2:?$USAGE}"
CMAKE="${3:?$USAGE}"
SYSTEM="${4:?$USAGE}"
[ "$#" -eq 4 ] || fail "$USAGE"
need_qemu_machine
[ -f "$SYSTEM" ] || fail "no composition at $SYSTEM"

BOARD_CFG="$KICKOS_BUILD/generated/include/kickos/board_config.h"

scratch_dir

echo "== building the twin witness against the installed package =="
package_image "$KICKOS_BUILD" "$CMAKE" "$KICKOS_SRC/tests/integration/driver_witness" driver_witness \
    -DKICKOS_WITNESS_SYSTEM="$SYSTEM" -DKICKOS_WITNESS_MAIN=twins

echo "== running the twin witness =="
run_image "$IMAGE"
assert_no_panic "a panic in the twin witness"
if has '^=== THREAD FAULT ==='; then
    fail "a thread faulted"
fi
for _round in 1 2 3; do
    require_on_wire "twins: /svc/first, line index 1, call $_round" \
        "round $_round: the first instance did not answer with its own line's index and count"
    require_on_wire "twins: /svc/second, line index 2, call $_round" \
        "round $_round: the second instance did not answer with its own line's index and count"
done
if [ "$RC" -eq 124 ]; then
    fail "the system never ended (timed out)"
fi
if [ "$RC" -ne 0 ]; then
    fail "the system ended with status $RC, not 0"
fi
echo "PASS: two instances of one driver each have their own line and memory"
