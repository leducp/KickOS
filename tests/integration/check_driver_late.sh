#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A driver that is slow to start: the system of tests/integration/driver_witness under <composition>,
# built against the build's installed package and run under QEMU. The client is above the driver in the file.
# The driver late settles for longer than the client's first call waits, serves five requests and returns. The
# run passes on that call past its deadline, then five answers in order to calls with none, a sixth call
# refused and the system ending with status 0: a call waits for a driver that is not up yet as long as its
# deadline lets it, and the end of the driver's task refuses its clients.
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
    fail "a call with no deadline did not wait for the driver"
fi
after 1 'late: a short call answered -116' "the first call past its deadline, with ETIMEDOUT"
for _k in 1 2 3 4 5; do
    after "$AT" "late: served $_k by /svc/late" "answer $_k of the driver"
done
numbered_matcher_control
require_numbered "late: served ([0-9]+) by /svc/late" "answer of the driver" 1 2 3 4 5
after "$AT" 'late: call 6 answered -111' "the sixth call refused with ECONNREFUSED"
status_clause "the client ends the system with status 0" 0
echo "PASS: the client's calls waited for its driver, and were refused once the driver had ended"
