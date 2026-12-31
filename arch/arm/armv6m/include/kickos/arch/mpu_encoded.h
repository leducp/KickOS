// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// ARMv6-M PMSA: the RBAR/RASR pair a switch writes per region slot. The hardware region number is
// positional, above the chip's fixed regions, and is not carried in RBAR.

#ifndef KICKOS_ARCH_MPU_ENCODED_H
#define KICKOS_ARCH_MPU_ENCODED_H

#include <stdbool.h>
#include <stdint.h>

#include <kickos/arch/mpu_overlap.h>

// Descriptors a switch programs: the task's, then the running thread's stack.
// kernel/include/kickos/mpuset.h static_asserts that KICKOS_MPU_MAX_REGIONS fits.
#define ARCH_MPU_ENCODED_SLOTS 8
#define ARCH_MPU_TASK_SLOTS (ARCH_MPU_ENCODED_SLOTS - 1)

// PMSAv8 is an ARMv8-M feature and the K64F SYSMPU is a chip that only ships under
// armv7m, so KICKOS_ARM_MPU cannot resolve to either on this arch; PMSAv7 is the only
// backend v6-M can reach. This header is only included where KICKOS_HAVE_MPU (see
// arch/include/kickos/arch/arch.h), so it never sees KICKOS_ARM_MPU_NONE either.
#if KICKOS_ARM_MPU == KICKOS_ARM_MPU_PMSAV7

// ARMv6-M ARM B3.5: the highest-numbered region matching an address decides its access.
#define ARCH_MPU_OVERLAP ARCH_MPU_OVERLAP_HIGHER
// Below the task's regions: one over a part of the stack decides it.
#define ARCH_MPU_STACK_SLOT 0

struct arch_mpu_slot
{
    uint32_t rbar;
    uint32_t rasr; // 0 deactivates the slot
};

struct arch_mpu_encoded
{
    struct arch_mpu_slot slot[ARCH_MPU_TASK_SLOTS];
};

static inline bool arch_mpu_slot_seated(struct arch_mpu_slot const* s)
{
    return s->rasr != 0u;
}

// Whether slot `i` holds a descriptor.
static inline bool arch_mpu_encoded_seated(struct arch_mpu_encoded const* img, unsigned i)
{
    return arch_mpu_slot_seated(&img->slot[i]);
}

#else

#error "KICKOS_ARM_MPU names no backend v6-M can reach"

#endif

#endif
