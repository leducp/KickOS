#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# One boot of `hello` on a QEMU machine that hands every core over at EL2. The verdict is QEMU's
# own exception log, not a line the image prints: each core returns from EL2 to EL1 exactly once
# (the drop), and nothing is taken to EL2 after it. The image must then ping-pong: the kernel
# runs at EL1 on a timer and an interrupt controller EL2 left alone.
#
#   check_arm64_el2.sh <hello.elf> <cores>

set -u
. "$(dirname "$0")/../lib/gate.sh"

_usage="usage: check_arm64_el2.sh <hello.elf> <cores>"
elf="${1:?$_usage}"
cores="${2:?$_usage}"
require_number "$cores" "the core count"

case ",${QEMU_MACHINE:-}," in
    *,virtualization=on,*) ;;
    *) fail "QEMU_MACHINE is [${QEMU_MACHINE:-}], which does not enter at EL2: this gate needs
    virtualization=on" ;;
esac

scratch_dir
LOG="$TMP/int.log"
QEMU_EXTRA="${QEMU_EXTRA:-} -d int -D $LOG"
poll_image "$elf" "KickOS" "ping 3" "pong 3"

[ -s "$LOG" ] || fail "QEMU wrote no exception log, so the entry level was not observed"

drops="$(grep -c '^Exception return from AArch64 EL2 to AArch64 EL1 ' "$LOG")"
if [ "$drops" -ne "$cores" ]; then
    cfail drop "QEMU logged $drops return(s) from EL2 to EL1 on a machine of $cores core(s): each
    core is entered at EL2 and drops once"
fi
# QEMU words every level's entry the same way; the kernel's own entries to EL1 show it still does.
entered="$(grep -c '^[.][.][.]to EL1 ' "$LOG")"
if [ "$entered" -eq 0 ]; then
    cfail wording "QEMU logged no exception taken to EL1 as '...to EL1 ', so a count of '...to EL2 '
    lines says nothing"
fi
taken="$(grep -c '^[.][.][.]to EL2 ' "$LOG")"
if [ "$taken" -ne 0 ]; then
    cfail taken "QEMU logged $taken exception(s) taken to EL2, where the kernel left nothing to
    take one"
fi
if [ "$POLL_OK" -ne 1 ]; then
    cfail rounds "expected banner + ping/pong rounds not observed"
fi
assert_no_panic "hello panicked while ping-ponging"

echo "PASS: $cores core(s) entered at EL2, each dropped to EL1 once, and hello ping-ponged"
exit 0
