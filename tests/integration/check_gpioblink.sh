#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A capture of gpioblink (user/apps/common/gpioblink): the task opened /dev/gpio0 and was refused a
# name the board has not, the pins started at the level their configuration gave, and they read back
# every one of ten drives, high then low, then a toggle and a write each way.
#
#   check_gpioblink.sh <elf>
#   KOS_CAPTURE=<log> check_gpioblink.sh <board-build> <kickos-source> <cmake>

set -u
. "$(dirname "$0")/../lib/gate.sh"

if judging_capture; then
    judge_capture gpioblink
else
    run_image "${1:?usage: check_gpioblink.sh <elf>}"
    assert_no_panic "gpioblink panicked"
fi
if has '^=== THREAD FAULT ==='; then
    cfail fault "a thread faulted"
fi
if ! has '^\[gpioblink\] driving /dev/gpio0, started at 1, readback=1'; then
    cfail start "gpioblink never drove its pins, or they did not start at 1"
fi
if has '^\[gpioblink\] ERROR'; then
    cfail error "a call of the class answered another code than its due"
fi
if ! has '^\[gpioblink\] a name the board has not is refused'; then
    cfail name "the open took a name no board device has"
fi
_cycles="$(printf '%s\n' "$OUT" | grep -c '^\[gpioblink\] cycle [0-9]* led=1 readback=1 / led=0 readback=0')"
if [ "$_cycles" -ne 10 ]; then
    cfail cycle "$_cycles of the 10 cycles read back their drive"
fi
if ! has '^\[gpioblink\] toggle readback=1,0 write readback=1,0'; then
    cfail toggle "a toggle or a write did not read back"
fi
if has '^\[gpioblink\] FAIL'; then
    cfail verdict "gpioblink reported FAIL"
fi
if ! has '^\[gpioblink\] PASS (10 cycles, readback ok)'; then
    cfail verdict "gpioblink reached no PASS"
fi
echo "PASS: the pins tracked every drive through the task's own window"
exit 0
