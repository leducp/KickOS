// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// RX72M RX-MPU: the RSPAGEn/REPAGEn pair a switch writes per region slot. REPAGE carries
// the access bits and the V bit, so a slot is deactivated by writing its REPAGE word 0.

#ifndef KICKOS_ARCH_MPU_ENCODED_H
#define KICKOS_ARCH_MPU_ENCODED_H

#include <stdbool.h>
#include <stdint.h>

#include <kickos/arch/mpu_overlap.h>

// Descriptors a switch programs: the task's, then the running thread's stack.
// kernel/include/kickos/mpuset.h static_asserts that KICKOS_MPU_MAX_REGIONS fits.
#define ARCH_MPU_ENCODED_SLOTS 8
#define ARCH_MPU_TASK_SLOTS (ARCH_MPU_ENCODED_SLOTS - 1)

// RX72M UM 17.1.4: the permissions of every region an access hits are ORed.
#define ARCH_MPU_OVERLAP ARCH_MPU_OVERLAP_UNION
#define ARCH_MPU_STACK_SLOT ARCH_MPU_TASK_SLOTS

struct arch_mpu_slot
{
    uint32_t rspage; // region start page
    uint32_t repage; // region end page + UAC + V
};

struct arch_mpu_encoded
{
    struct arch_mpu_slot slot[ARCH_MPU_TASK_SLOTS];
};

// V, REPAGEn bit 0.
static inline bool arch_mpu_slot_seated(struct arch_mpu_slot const* s)
{
    return (s->repage & 1u) != 0u;
}

// Whether slot `i` holds a descriptor.
static inline bool arch_mpu_encoded_seated(struct arch_mpu_encoded const* img, unsigned i)
{
    return arch_mpu_slot_seated(&img->slot[i]);
}

#endif
