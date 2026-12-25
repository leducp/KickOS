#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Memory-domain enforcement gate: boot <app> and assert that a deliberate CROSS-DOMAIN write traps
# and is attributed to the thread that made it. Native for the sim, QEMU when QEMU_MACHINE is set.
#   mpu_fault: a thread main spawned writes its own granted region, then another domain's.
#   rootfault: the default composition's main writes the region of a task it created, once that
#              task wrote it.
#
# Registered only on an enforcing build, where the cross-domain write is the one that traps.
#
# The banner alone is not the claim. Without the control marker AND the address pin below, a total
# grant failure still passes: the fault then happens on the control write, at another address, and
# every marker the gate greps still appears.
#
# What a detected violation DOES is a property of the backend, so <outcome> is passed in. `panic'
# ends the system through kickos_isr_fault. `thread-kill' ends the victim alone: mpu_fault's main
# then waits forever, so that run is polled and stopped, and rootfault's main is the victim, whose
# death ends the system with KOS_EXIT_FAULT.
#
#   check_mpu_fault.sh <elf> <outcome> <app>
#   KOS_CAPTURE=<log> check_mpu_fault.sh <board-build> <kickos-source> <cmake> <outcome> <app>
#
# A capture judge reads the arch from <board-build>'s CMakeCache.

set -u
. "$(dirname "$0")/../lib/gate.sh"

_usage="usage: check_mpu_fault.sh <elf> <outcome: panic|thread-kill> <app: mpu_fault|rootfault>"
if judging_capture; then
    arch="$(judged_arch "$1")"
    shift 3
else
    arch=""
    elf="${1:?$_usage}"
    shift
fi
outcome="${1:?$_usage}"
app="${2:?$_usage}"

case "$app" in
    mpu_fault)
        victim=domainA
        control='[domain] A: my region ok'
        announce='[domain] expect fault'
        confined='did not fault|cross-domain write completed'
        ;;
    rootfault)
        victim=main
        control='child: wrote my own granted region'
        announce="main: writing the child's granted region"
        confined='NOT confined'
        ;;
    *)
        fail "$_usage"
        ;;
esac
case "$outcome" in
    panic|thread-kill)
        ;;
    *)
        fail "$_usage"
        ;;
esac

if judging_capture; then
    judge_capture "$app" may-panic
elif [ "$app" = mpu_fault ] && [ "$outcome" = thread-kill ]; then
    poll_image "$elf" "\[domain\] A: my region ok" "$(thread_fault_re "$victim")" "ADDR=0x"
else
    run_image "$elf"
fi

if has "ERROR"; then
    cfail error "$app reported a failed setup or control arm"
fi
if has_e "$confined"; then
    cfail confined "the cross-domain write was NOT trapped (enforcement inactive?)"
fi
if ! has_f "$control"; then
    cfail control "the control write never took effect (region not granted?)"
fi

# Pin the trap to the address the app announced, which is what the banner cannot say. The
# reporters differ in wording, RISC-V and the sim naming the thread from the kernel-reported
# path while ARM's panic dump names none and labels itself "MPU FAULT" only when the CFSR
# MMFSR byte is set. Every one records the faulting address except armv6m's, which latches
# none, so there the fault's PC is pinned to the store the app announced instead.
want="$(printf '%s\n' "$OUT" | grep -F -- "$announce at 0x" | head -n1 \
    | sed "s/.*$(printf '%s' "$announce" | sed 's/[][]/\\&/g') at 0x\([0-9a-fA-F]*\).*/\1/")"
if [ -z "$want" ]; then
    cfail announce "$app never announced its expected fault address (faulted during setup?)"
fi
if [ "$outcome" = "thread-kill" ]; then
    if ! has_e "$(thread_fault_re "$victim")"; then
        cfail killed "no thread-kill for '$victim' (crash / hang / truncated run?)"
    fi
    # The kill must be the WHOLE outcome: a redirect that fired and then escalated anyway
    # still shows the banner above, with the system it was meant to keep running dead.
    assert_no_panic "the violation killed '$victim' AND panicked the system"
    if [ "$app" = rootfault ]; then
        # A host SIGSEGV of the sim also exits 139; the kill record above tells the two apart.
        status_clause "main's fault ended the system with KOS_EXIT_FAULT (139)" 139
    fi
elif ! has_e "MPU FAULT: thread '$victim'|=== MPU FAULT ==="; then
    cfail marker "MPU FAULT marker missing (crash / hang / truncated run?)"
fi
if [ "$arch" = armv6m ]; then
    require_killed_at_site "$victim" "$(announced_site "$announce")"
    echo "PASS: $app's cross-domain store to 0x$want trapped ($outcome)"
    exit 0
fi
got="$(reported_fault_addr)"
if [ -z "$got" ]; then
    cfail address "the fault report carries no address (KICKOS_PANIC_DUMP off?)"
fi
if [ "$((0x$got))" -ne "$((0x$want))" ]; then
    cfail address "trap at 0x$got, not at the other domain's 0x$want (the wrong write faulted)"
fi

echo "PASS: $app's cross-domain write trapped at 0x$got ($outcome)"
exit 0
