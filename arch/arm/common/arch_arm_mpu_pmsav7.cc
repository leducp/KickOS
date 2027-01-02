// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The ARM PMSAv7 backend, shared by ARMv6-M and ARMv7-M (one register map). Its own archive
// member so a host gate can drive it over a register window of its own (tests/unit/mpuload).

#include <kickos/arch/arch.h>

#include "regs.h"
#include "mpu.h"

#include <stddef.h>
#include <stdint.h>

#if KICKOS_HAVE_MPU and KICKOS_ARM_MPU == KICKOS_ARM_MPU_PMSAV7

using namespace kickos::arm;

// The chip's fixed rows hold the low slots [0, g_fixed_count); what a thread reaches goes above
// them and wins over them (PMSAv7: the highest-numbered region wins).
static uint32_t g_fixed_count = 0;

// The slot is disabled before its base moves, or it would briefly pair the new base with the old
// size and attributes. MPU_CTRL is not zeroed instead: that would stop the fixed rows too, and on
// imxrt1062 they carry the ERR011573 anti-speculation wrap over the flash this code runs from.
static inline __attribute__((always_inline)) void slot_write(uint32_t slot, struct arch_mpu_slot const* s)
{
    reg32(MPU_RNR) = slot;
    reg32(MPU_RASR) = 0;
    reg32(MPU_RBAR) = s->rbar;
    reg32(MPU_RASR) = s->rasr;
}

[[gnu::hot]]
void kickos_arch_mpu_load(struct arch_mpu_encoded const* image, struct arch_mpu_slot const* stack)
{
    uint32_t const k = g_fixed_count;
    static_assert(ARCH_MPU_STACK_SLOT == 0, "the task's slots start past the stack's");
    slot_write(k, stack);
    static_assert(ARCH_MPU_TASK_SLOTS == 7, "one line for each slot");
    slot_write(k + 1u, &image->slot[0]);
    slot_write(k + 2u, &image->slot[1]);
    slot_write(k + 3u, &image->slot[2]);
    slot_write(k + 4u, &image->slot[3]);
    slot_write(k + 5u, &image->slot[4]);
    slot_write(k + 6u, &image->slot[5]);
    slot_write(k + 7u, &image->slot[6]);
    barrier_dsb();
    barrier_isb();
}

extern "C" void kickos_arm_mpu_init(void)
{
    struct kickos_arm_mpu_fixed_region const* fixed = nullptr;
    size_t const k = kickos_arm_mpu_fixed(&fixed);
    size_t const hw_regions = (reg32(MPU_TYPE) >> 8) & 0xFFu;
    // A part too narrow for the fixed rows and a full set would silently lose a grant. No kernel
    // assert on the arch path -> spin.
    if (k + ARCH_MPU_ENCODED_SLOTS > hw_regions)
    {
        while (true)
        {
            wait_for_interrupt();
        }
    }
    // A violation is a MemManage, not a HardFault.
    reg32(SCB_SHCSR) |= SHCSR_MEMFAULTENA;
    // Zeroing MPU_CTRL is correct HERE and only here: no fixed row is in force yet.
    reg32(MPU_CTRL) = 0;
    barrier_dsb();
    for (size_t i = 0; i < k; i++)
    {
        reg32(MPU_RNR) = static_cast<uint32_t>(i);
        reg32(MPU_RBAR) = fixed[i].base & ~0x1Fu;
        reg32(MPU_RASR) = fixed[i].rasr;
    }
    // RASR resets UNKNOWN, and the enable below makes every slot live (ARMv7-M ARM B3.5).
    for (size_t i = k; i < hw_regions; i++)
    {
        reg32(MPU_RNR) = static_cast<uint32_t>(i);
        reg32(MPU_RASR) = 0;
    }
    g_fixed_count = static_cast<uint32_t>(k);
    barrier_dsb();
    reg32(MPU_CTRL) = MPU_CTRL_ENABLE | MPU_CTRL_HFNMIENA | MPU_CTRL_PRIVDEFENA;
    barrier_dsb();
    barrier_isb();
}

#endif
