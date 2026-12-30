#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# A silicon capture of rxdrv (user/apps/rx72m/rxdrv): P80 muxed and the console pin's mux
# refused, kos_periph_enable reaching the chip for the window's holder and refused to a task
# holding none, LED6's pad tracking every drive, a std::thread of the task driving it, then the
# windowless task killed for its write to the ungranted MPC.
#
#   KOS_CAPTURE=<log> check_rxdrv.sh <board-build> <kickos-source> <cmake>

set -u
. "$(dirname "$0")/../lib/gate.sh"

judge_capture rxdrv

if has_e '^\[rxdrv\] (ERROR|FAIL|.*DID NOT FAULT)'; then
    jfail error "rxdrv reported a failure"
fi
_at="$(printf '%s\n' "$OUT" | awk '$0 == "[rxdrv] gpio P80 open rc 0" { print NR; exit }')"
[ -n "$_at" ] || jfail open "P80 did not open as a GPIO"
jafter console-pin "$_at" '[rxdrv] pinmux PB1/TXD6 refused (-KOS_EACCES): the task does not hold the console pin' "console pin refusal"
jafter no-select "$AT" '[rxdrv] pinmux P80 PMR without PSEL refused (-KOS_EINVAL)' "refusal of PMR alone"
jafter analog "$AT" '[rxdrv] PASS pinmux P80 ASEL rc -22 (want -22)' "refusal of the analog select"
jafter holder "$AT" '[rxdrv] PASS periph_enable holder rc 0 (want 0)' "holder's periph_enable"
jafter config "$AT" '[rxdrv] PASS gpio config rc 0 (want 0)' "P80 made an output"
jafter blink-start "$AT" '[rxdrv] blinking LED6 (P80) via the port window' "blink start"
jafter blink "$AT" '[rxdrv] PASS (pad tracked the drive on every cycle)' "blink verdict"
jafter sibling "$AT" '[rxdrv] PASS std::thread drives the pad rc 2 (want 2)' "LED6 driven by a second thread of the task"
jafter non-holder "$AT" '[rxdrv] PASS periph_enable non-holder rc -9 (want -9)' "non-holder's refusal"
jafter announce "$AT" '[rxdrv] poking UNGRANTED MPC PB1PFS @ 0x0008C199 (expect MPU FAULT)' "announce of the write"
require_killed_at rxpoke 0x0008C199
echo "PASS: rxdrv drove LED6 through its window and the windowless task was killed for the MPC write"
