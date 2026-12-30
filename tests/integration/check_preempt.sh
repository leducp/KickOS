#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# One boot of preempt: threads the timer alone switches keep their own thread_locals, and use the
# heap, the formatter, errno and C++ exceptions at once.
#
#   check_preempt.sh <preempt image>

set -u
. "$(dirname "$0")/../lib/gate.sh"
: "${SIM_TIMEOUT:=60}"

run_image "${1:?usage: check_preempt.sh <preempt image>}"

assert_no_panic "panic while the threads ran"
for _round in thread_local libraries; do
    has_f "[preempt] $_round: ok" \
        || fail "$_round: $(printf '%s\n' "$OUT" | grep '^\[preempt\]' | head -n 4)"
done
has_f "[preempt] PASS" || fail "preempt never reached its verdict"
[ "$RC" -eq 0 ] || fail "main's return ended the system with status $RC"
echo "PASS: preempted threads kept their thread_locals and shared the libraries"
