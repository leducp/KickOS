#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# One boot of `fault_el2` on a QEMU machine that hands every core over at EL2. Its kernel leaves
# DC ZVA trapping to EL2 (arch/CMakeLists.txt), so the app's two reach the EL2 trap path. The
# verdict is what the system itself prints, and its exit status:
#   - the app finds every register it loaded unchanged after the first, which EL2 resumes;
#   - the kernel ends the thread on the second, its fault record naming the address the app
#     printed for it and an unknown reason, as for an instruction with no definition.
# No emulator is a failure here, never a skip: nothing else witnesses this path.
#
#   check_arm64_el2_trap.sh <fault_el2.elf>

set -u
. "$(dirname "$0")/../lib/gate.sh"

elf="${1:?usage: check_arm64_el2_trap.sh <fault_el2.elf>}"

case ",${QEMU_MACHINE:-}," in
    *,virtualization=on,*) ;;
    *) fail "QEMU_MACHINE is [${QEMU_MACHINE:-}], which does not enter at EL2: this gate needs
    virtualization=on" ;;
esac
command -v "${QEMU:-qemu-system-arm}" >/dev/null 2>&1 \
    || fail "${QEMU:-qemu-system-arm} not found, so the EL2 trap path was not run"

run_image "$elf"

require_on_wire '[fault] executing' "the fault app never announced its instruction" announce
if has "a register changed across the trap to EL2"; then
    cfail frame "EL2 returned from a trap with a register changed"
fi
require_on_wire '[fault] registers whole across the trap to EL2' "the app did not come back from
    its first DC ZVA, which this image's EL2 resumes" resumed
at="$(printf '%s\n' "$OUT" | sed -n 's/^\[fault\] trapping at \(0x[0-9a-f]*\)$/\1/p' | head -n1)"
[ -n "$at" ] || cfail address "the app printed no address for its second DC ZVA"
if has "did not fault"; then
    cfail faulted "the trapped instruction ran"
fi
require_single_marker "THREAD FAULT" "the kernel did not take the fault EL2 handed it"
require_on_wire "PC=$at ESR_EL1=0x2000000" "the kernel's fault record does not name the trapped
    instruction at $at with an unknown-reason syndrome (EC 0, IL set)" record
status_clause "the fault ended the system with KOS_EXIT_FAULT" 139

echo "PASS: EL2 kept the registers across one trap and handed the next, at $at, to EL1, which
  ended the thread"
exit 0
