#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Judges an i2cscan silicon capture: the bus opened with at least one interrupt line, the scan
# printed its device count, and it passed. An empty bus passes: it shows the open and both lines
# high, not where the pins lead.
#
#   KOS_CAPTURE=<log> check_i2cscan.sh <board-build> <kickos-source> <cmake>

set -u
. "$(dirname "$0")/../lib/gate.sh"

judge_capture i2cscan
jno_panic "a panic on i2cscan's path"
if has '^=== THREAD FAULT ==='; then
    jfail fault "a thread faulted"
fi
if has_e '^\[i2cscan\] (ERROR|FAIL)'; then
    jfail error "i2cscan reported a failure"
fi
if has_e '^\[i2cscan\].*%'; then
    jfail format "i2cscan printed a format its formatter does not take, so an address went missing"
fi
_open="$(printf '%s\n' "$OUT" | grep -n -m1 '^\[i2cscan\] /dev/i2c[0-9][0-9]* with [1-9][0-9]* lines: open rc 0$' | cut -d: -f1)"
[ -n "$_open" ] || jfail open "no successful open of the bus"
jafter count "$_open" ' devices' "device count after the open" part
jafter pass "$AT" '[i2cscan] PASS' "pass verdict after the count"
echo "PASS: the bus opened and the scan ended"
exit 0
