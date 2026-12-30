// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The deferred-commit stash of every backend whose switch is pended (PendSV on ARM, msip on
// rv32imac, SWINT on RX), in a member of its own so a host gate can drive it (tests/unit/mpuskip).
//
// arch_mpu_apply runs on the OUTGOING thread and the physical swap comes later: programming the
// hardware there would run the outgoing thread under the INCOMING thread's regions. It only
// stashes the set; kickos_arch_mpu_commit programs it after the swap.

#include "mpu_stash.h"

#include <stddef.h>
#include <stdint.h>

#if KICKOS_HAVE_MPU

// POINTERS into the incoming thread's record and its task's, not copies: a re-encode between the
// stash and the commit must reach the commit. Both slots are of static pools, so a pointer left from
// an earlier switch still addresses valid storage; of two switch_book calls under one lock the
// second names the thread the switch lands on.
extern "C"
{
    struct arch_mpu_stash g_mpu_stash = {nullptr, nullptr};
}

// A chip replaces only the commit, never this, so this definition is not overridable.
[[gnu::hot]]
void arch_mpu_apply(struct arch_mpu_region const* regions, size_t n,
                    struct arch_mpu_encoded const* image, struct arch_mpu_slot const* stack)
{
    (void)regions;
    (void)n;
    g_mpu_stash.image = image;
    g_mpu_stash.stack = stack;
}

// THE STASH IS RESTORED: a switch may already be pended behind the caller and the stash is one
// cell, so leaving this set in it would program the CALLER's regions onto the incoming thread.
// Self-bracketed: an interrupt between the two writes could stash for a switch, and the restore
// would drop that image.
static_assert(KICKOS_KERNEL_CORES == 1,
              "a grant must also reach the units of the cores running the task's other threads "
              "before its call returns");
void arch_mpu_apply_now(struct arch_mpu_region const* regions, size_t n,
                        struct arch_mpu_encoded const* image, struct arch_mpu_slot const* stack)
{
    arch_irq_state_t const irq = arch_irq_save();
    struct arch_mpu_stash const pend = g_mpu_stash;
    arch_mpu_apply(regions, n, image, stack);
    kickos_arch_mpu_commit();
    g_mpu_stash = pend;
    arch_irq_restore(irq);
}

#else

// The two apply symbols must still resolve.
[[gnu::hot]]
void arch_mpu_apply(struct arch_mpu_region const* regions, size_t n,
                    struct arch_mpu_encoded const* image, struct arch_mpu_slot const* stack)
{
    (void)regions;
    (void)n;
    (void)image;
    (void)stack;
}

void arch_mpu_apply_now(struct arch_mpu_region const* regions, size_t n,
                        struct arch_mpu_encoded const* image, struct arch_mpu_slot const* stack)
{
    (void)regions;
    (void)n;
    (void)image;
    (void)stack;
}

#endif
