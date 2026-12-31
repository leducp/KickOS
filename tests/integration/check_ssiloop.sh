#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Judges an ssiloop silicon capture (user/apps/common/ssiloop): the SPI class over a controller whose output
# feeds its own input inside the chip, so no wire is owed. Read in the order of what a failure means.
#
#   KOS_CAPTURE=<log> check_ssiloop.sh <board-build> <kickos-source> <cmake>

set -u
. "$(dirname "$0")/../lib/gate.sh"

judge_capture ssiloop
if has '^=== THREAD FAULT ==='; then
    jfail fault "a thread faulted"
fi
if ! has '^\[ssiloop\] [0-9]* PASS the bus opens$'; then
    jfail open "the bus never came up"
fi
if ! has '^\[ssiloop\] [0-9]* PASS without the loop a transfer reads its input pin, not its own bytes$'; then
    jfail receives "nothing shows that a transfer stores what it receives, which every echo rests on"
fi
if [ "$(printf '%s\n' "$OUT" | grep -c '^\[ssiloop\] [0-9]* PASS mode [0-3] echoes$')" -ne 4 ]; then
    jfail modes "the four modes did not all echo"
fi
if [ "$(printf '%s\n' "$OUT" | grep -c '^\[ssiloop\] [0-9]* PASS its bytes come back in the time its rate allows$')" -ne 6 ]; then
    jfail rates "the six rates did not all pass"
fi
for _step in 'frames of 4 to 8 bits read back the bits they have' \
             'every length from 1 byte to the longest, past the FIFO' 'a read alone, zeros going out' \
             'a write alone' 'more bytes than a served bus takes, with no deadline' \
             "the board's name of the chip select gives its number" 'a transaction of two transfers echoes' \
             'its chip select is held to the end, and then released' \
             'a transfer running at the deadline of its transaction stops' 'within 5 ms of it' \
             'the chip select is released there' 'the end answers that the deadline passed' \
             'a transfer stops at a deadline of its own' 'a transaction past its deadline clocks nothing more' \
             'and the next transfer echoes' 'two devices of other modes and rates, in turn' \
             'a frame of 9 bits is refused' 'a rate under the slowest is refused' 'the bus opens again' 'and echoes'; do
    if ! has "^\\[ssiloop\\] [0-9]* PASS $_step\$"; then
        jfail step "the step '$_step' did not pass"
    fi
done
if has '^\[ssiloop\] [0-9]* FAIL'; then
    jfail error "a step failed"
fi
if ! has '^\[ssiloop\] PASS ('; then
    jfail verdict "ssiloop reached no PASS"
fi
echo "PASS: every transfer came back through the controller's own loop, and each refusal is the class's"
exit 0
