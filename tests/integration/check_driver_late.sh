#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A driver that is slow to start: the system of tests/integration/driver_witness under <composition>,
# built against the build's installed package and run under QEMU. The driver late settles for longer than
# its client's calls wait, serves five requests and returns. The client calls five times with no retry,
# then a sixth time. The run passes on five answers in order, the sixth call refused and the system ending
# with status 0: the init held the client back until the driver served, and the end of the driver's task
# refuses its clients.
#
#   check_driver_late.sh <kickos-build> <kickos-source> <cmake> <composition>

set -u
. "$(dirname "$0")/../lib/gate.sh"
: "${QEMU_TIMEOUT:=30}"

USAGE="usage: check_driver_late.sh <kickos-build> <kickos-source> <cmake> <composition>"
KICKOS_BUILD="${1:?$USAGE}"
KICKOS_SRC="${2:?$USAGE}"
CMAKE="${3:?$USAGE}"
SYSTEM="${4:?$USAGE}"
need_qemu_machine
[ -f "$SYSTEM" ] || fail "no composition at $SYSTEM"

scratch_dir

echo "== building the late driver's witness against the installed package =="
package_image "$KICKOS_BUILD" "$CMAKE" "$KICKOS_SRC/tests/integration/driver_witness" driver_witness \
    -DKICKOS_WITNESS_SYSTEM="$SYSTEM" -DKICKOS_WITNESS_MAIN=late_client
echo "== running the late driver's witness =="
run_image "$IMAGE"
assert_no_panic "a panic in the late driver's witness"
if has 'not served'; then
    fail "a call was not served: the client ran before the driver served"
fi
AT=1
for _k in 1 2 3 4 5; do
    after "$AT" "late: served $_k by /svc/late" "answer $_k of the driver"
done
numbered_matcher_control
require_numbered "late: served ([0-9]+) by /svc/late" "answer of the driver" 1 2 3 4 5
after "$AT" 'late: call 6 answered -111' "the sixth call refused with ECONNREFUSED"
status_clause "the client ends the system with status 0" 0
echo "PASS: the client ran once its driver served, and was refused once the driver had ended"
