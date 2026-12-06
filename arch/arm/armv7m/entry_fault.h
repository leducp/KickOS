// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Whose fault one taken over a handler's entry barrier is.

#ifndef KICKOS_ARCH_ARM_ARMV7M_ENTRY_FAULT_H
#define KICKOS_ARCH_ARM_ARMV7M_ENTRY_FAULT_H

#include <stdint.h>

#include "../common/exc_return.h"
#include <kickos/arch/armv7m_fault_frame.h>

// DSB SY (ARMv7-M ARM A7.7.34, encoding T1) as one read of its two halfwords, the first low.
constexpr uint32_t ARMV7M_ENTRY_BARRIER = 0x8F4FF3BFu;
constexpr uint32_t ARMV7M_ENTRY_BARRIER_BYTES = 4u;
// SVCall: every exception from here up runs below the faults' priority 0.
constexpr uint32_t ARMV7M_EXC_SVCALL = 11u;

// Whether a fault that preempted a handler is the store of the unprivileged thread that handler
// was entered from: an imprecise BusFault and no other status, taken where the entry has run
// nothing but its barrier. `ipsr`, `pc` and `lr` are the preempted handler's stacked xPSR
// exception number, PC and LR (its EXC_RETURN while only the barrier ran); `entry` is its vector
// and `entry_code` the first four bytes there.
static inline bool armv7m_entry_fault_is_threads(uint32_t cfsr, uint32_t hfsr, uint32_t control,
                                                 uint32_t ipsr, uint32_t pc, uint32_t lr,
                                                 uint32_t entry, uint32_t entry_code)
{
    if (cfsr != ARMV7M_CFSR_IMPRECISERR or hfsr != 0u or (control & 1u) == 0u)
    {
        return false;
    }
    if (ipsr < ARMV7M_EXC_SVCALL or (lr >> 24) != 0xFFu)
    {
        return false;
    }
    if (not kickos_arm_exc_return_thread_psp(lr) or kickos_arm_exc_return_from_nonsecure(lr))
    {
        return false;
    }
    if (entry_code != ARMV7M_ENTRY_BARRIER)
    {
        return false;
    }
    uint32_t const at = entry & ~1u;
    return pc == at or pc == at + ARMV7M_ENTRY_BARRIER_BYTES;
}

#endif
