#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Judges an i2cloop silicon capture (user/apps/common/i2cloop): two controllers of the chip on one bus, the
# master's transfers and the errors it must report, each rate with a verdict of its own. Read in the
# order of what a failure means: 100 kHz, the errors, then 400 kHz, which weak pull-ups alone can fail.
#
#   KOS_CAPTURE=<log> check_i2cloop.sh <board-build> <kickos-source> <cmake> <service|own>

set -u
. "$(dirname "$0")/../lib/gate.sh"

_call=
case "${4:-}" in
    service) _call=connects ;;
    own) _call=opens ;;
    *) fail "usage: KOS_CAPTURE=<log> check_i2cloop.sh <board-build> <kickos-source> <cmake> <service|own>" ;;
esac
judge_capture i2cloop
if has '^=== THREAD FAULT ==='; then
    jfail fault "a thread faulted"
fi
if [ "$(printf '%s\n' "$OUT" | grep -c "^\[i2cloop\] [0-9][0-9]* the bus $_call\$")" -ne 2 ]; then
    jfail open "the bus did not come up twice, at the start and after its close"
fi
if ! has '^\[i2cloop\] 100 kHz: every step passed$'; then
    jfail standard "a transfer at 100 kHz failed"
fi
if ! has '^\[i2cloop\] the errors: every step passed$'; then
    jfail errors "an error was misreported, or the bus was not free after it"
fi
if ! has '^\[i2cloop\] 400 kHz: every step passed$'; then
    jfail fast "a transfer at 400 kHz failed"
fi
for _step in 'a write of 8 bytes' 'a write then a read' 'a write past the FIFO' 'a read past the FIFO'; do
    if [ "$(printf '%s\n' "$OUT" | grep -c "^\[i2cloop\] [0-9][0-9]* $_step\$")" -ne 2 ]; then
        jfail step "the step '$_step' did not pass at both rates"
    fi
done
if [ "$4" = service ] && ! has '^\[i2cloop\] [0-9][0-9]* an address no use names$'; then
    jfail unnamed "the service was not shown to refuse an address no use names"
fi
if has '^\[i2cloop\] ERROR'; then
    jfail error "a step failed outside the three groups"
fi
if ! has '^\[i2cloop\] PASS ('; then
    jfail verdict "i2cloop reached no PASS"
fi
echo "PASS: both controllers agree on every transfer, and each error is the class's"
exit 0
