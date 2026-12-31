// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// One image layout per MPU design (PMSAv7, PMSAv8, the K64F's crossbar SYSMPU), chosen by
// KICKOS_ARM_MPU. The hardware region number is positional and is not carried in the words: the
// stack's is ARCH_MPU_STACK_SLOT, the task's take the others in image order.

#ifndef KICKOS_ARCH_MPU_ENCODED_H
#define KICKOS_ARCH_MPU_ENCODED_H

#include <stdbool.h>
#include <stdint.h>

#include <kickos/arch/mpu_overlap.h>

// Descriptors a switch programs: the task's, then the running thread's stack.
// kernel/include/kickos/mpuset.h static_asserts that KICKOS_MPU_MAX_REGIONS fits.
#define ARCH_MPU_ENCODED_SLOTS 8
#define ARCH_MPU_TASK_SLOTS (ARCH_MPU_ENCODED_SLOTS - 1)

#if KICKOS_ARM_MPU == KICKOS_ARM_MPU_SYSMPU

// K64 RM, SYSMPU: an access is allowed when any region descriptor it hits allows it.
#define ARCH_MPU_OVERLAP ARCH_MPU_OVERLAP_UNION
#define ARCH_MPU_STACK_SLOT ARCH_MPU_TASK_SLOTS

struct arch_mpu_slot
{
    uint32_t word0; // SRTADDR
    uint32_t word1; // ENDADDR
    uint32_t word2; // master access rights, 0 deactivates the slot
};

static inline bool arch_mpu_slot_seated(struct arch_mpu_slot const* s)
{
    return s->word2 != 0u;
}

#elif KICKOS_ARM_MPU == KICKOS_ARM_MPU_PMSAV8

// ARMv8-M ARM, MPU region matching: an address two enabled regions match faults for every
// access, a privileged one included, and PRIVDEFENA's background map does not apply.
#define ARCH_MPU_OVERLAP ARCH_MPU_OVERLAP_FAULTS
// MPU_RBAR.AP's read-only encodings deny a privileged write as well: none keeps the kernel's.
#define ARCH_MPU_RO_KEEPS_KERNEL_WRITE 0
#define ARCH_MPU_STACK_SLOT ARCH_MPU_TASK_SLOTS

struct arch_mpu_slot
{
    uint32_t rbar;
    uint32_t rlar; // 0 deactivates the slot
};

static inline bool arch_mpu_slot_seated(struct arch_mpu_slot const* s)
{
    return s->rlar != 0u;
}

#elif KICKOS_ARM_MPU == KICKOS_ARM_MPU_PMSAV7

// ARMv7-M ARM B3.5: the highest-numbered region matching an address decides its access.
#define ARCH_MPU_OVERLAP ARCH_MPU_OVERLAP_HIGHER
// Below the task's regions: one over a part of the stack decides it.
#define ARCH_MPU_STACK_SLOT 0

// The core PMSAv7 backend in arch/arm/common/ programs from this layout.
struct arch_mpu_slot
{
    uint32_t rbar;
    uint32_t rasr; // 0 deactivates the slot
};

static inline bool arch_mpu_slot_seated(struct arch_mpu_slot const* s)
{
    return s->rasr != 0u;
}

#else

#error "KICKOS_ARM_MPU names no backend"

#endif

struct arch_mpu_encoded
{
    struct arch_mpu_slot slot[ARCH_MPU_TASK_SLOTS];
};

// Whether slot `i` holds a descriptor.
static inline bool arch_mpu_encoded_seated(struct arch_mpu_encoded const* img, unsigned i)
{
    return arch_mpu_slot_seated(&img->slot[i]);
}

#endif
