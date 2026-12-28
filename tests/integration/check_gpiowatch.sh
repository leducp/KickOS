#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A capture of gpiowatch (user/apps/common/gpiowatch): the task waited on two pins it drove itself. Each
# edge woke it once, those before the ack came as one, a level came back for as long as it stood, both
# pins at once were both heard, and a pin or a trigger that was not its due was refused.
#
#   check_gpiowatch.sh <elf>
#   KOS_CAPTURE=<log> check_gpiowatch.sh <board-build> <kickos-source> <cmake>

set -u
. "$(dirname "$0")/../lib/gate.sh"

if judging_capture; then
    judge_capture gpiowatch
else
    run_image "${1:?usage: check_gpiowatch.sh <elf>}"
    assert_no_panic "gpiowatch panicked"
fi
if has '^=== THREAD FAULT ==='; then
    cfail fault "a thread faulted"
fi
if has '^\[gpiowatch\] ERROR'; then
    cfail error "a step heard what it should not, or did not hear what it should"
fi
for _step in 'a rise wakes' 'two rises before the ack come as one' 'a fall wakes' 'both at once' 'each once'; do
    if ! has "^\[gpiowatch\] [0-9]* $_step\$"; then
        cfail step "the step '$_step' never passed"
    fi
done
# The boards whose chip detects no level, no high one, or no two edges at once, by its manual
# (docs/reference/gpio.md).
_board="$(printf '%s\n' "$OUT" | sed -n 's/^ *board  *//p' | head -n 1)"
if ! has '^\[gpiowatch\] [0-9]* the trigger is now both$'; then
    if ! has '^\[gpiowatch\] this chip does not hear both edges'; then
        cfail both "both edges were neither heard nor refused"
    fi
    if [ "$_board" != milkv-duo ]; then
        cfail lacks "the chip of board '$_board' detects both edges, and the kernel refused them"
    fi
fi
for _level in high low; do
    if has "^\[gpiowatch\] [0-9]* the $_level level\$"; then
        continue
    fi
    if ! has "^\[gpiowatch\] this chip does not hear the $_level level"; then
        cfail level "the $_level level was neither heard nor refused"
    fi
    case "$_board:$_level" in
        f411disco:* | blackpill:* | xmc4800-relax:* | rx72m:high) ;;
        *) cfail lacks "the chip of board '$_board' detects the $_level level, and the kernel refused it" ;;
    esac
done
if ! has '^\[gpiowatch\] PASS ('; then
    cfail verdict "gpiowatch reached no PASS"
fi
echo "PASS: the task heard each edge and level of its pins once"
exit 0
