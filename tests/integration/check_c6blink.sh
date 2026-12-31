#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A silicon capture of c6blink (user/apps/esp32c6-wroom/c6blink): kos_periph_enable reaching the
# chip for the window's holder and refused to a task holding none, GPIO10's pad tracking every
# drive, the CPU's dedicated-GPIO outputs and both of UART1's signals refused to the pad, a
# std::thread of the task driving it, then the windowless task killed for its write to GPIO10's
# matrix out-sel.
#
#   KOS_CAPTURE=<log> check_c6blink.sh <board-build> <kickos-source> <cmake>

set -u
. "$(dirname "$0")/../lib/gate.sh"

judge_capture c6blink

if has_e '^\[c6blink\] (ERROR|FAIL|.*DID NOT FAULT)'; then
    jfail error "c6blink reported a failure"
fi
jafter holder 1 '[c6blink] PASS periph_enable holder rc 0 (want 0)' "holder's periph_enable"
jafter blink-start "$AT" '[c6blink] blinking GPIO10 via the 64 B pin bank' "blink start"
jafter blink "$AT" '[c6blink] PASS (pad tracked the drive on every cycle)' "blink verdict"
jafter cpu-gpio "$AT" '[c6blink] PASS pinmux out-sel 28 rc -22 (want -22)' "cpu_gpio_out0 refused as a pad signal"
jafter cpu-gpio "$AT" '[c6blink] PASS pinmux out-sel 35 rc -22 (want -22)' "cpu_gpio_out7 refused as a pad signal"
jafter foreign-signal "$AT" '[c6blink] PASS pinmux out-sel 9 rc -13 (want -13)' "UART1's TX refused to a task without it"
jafter foreign-input "$AT" '[c6blink] PASS pinmux in-sel 9 rc -13 (want -13)' "UART1's RX refused to a task without it"
jafter no-signal "$AT" '[c6blink] PASS pinmux no out-sel rc -22 (want -22)' "a pad on the matrix with no signal named"
jafter sibling "$AT" '[c6blink] PASS std::thread drives the pad rc 2 (want 2)' "GPIO10 driven by a second thread of the task"
jafter non-holder "$AT" '[c6blink] PASS periph_enable non-holder rc -9 (want -9)' "non-holder's refusal"
jafter announce "$AT" '[c6blink] poking UNGRANTED out-sel @ 0x6009157c (expect MPU FAULT)' "announce of the write"
require_killed_at c6poke 0x6009157c
echo "PASS: c6blink drove GPIO10 through its window and the windowless task was killed for the out-sel write"
