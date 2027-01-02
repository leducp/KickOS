// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// mprotect takes the addresses themselves: the image is the regions, and which of them the arena
// can enforce.

#ifndef KICKOS_ARCH_MPU_ENCODED_H
#define KICKOS_ARCH_MPU_ENCODED_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <kickos/arch/mpu_overlap.h>

// Descriptors a switch programs: the task's, then the running thread's stack.
// kernel/include/kickos/mpuset.h static_asserts that KICKOS_MPU_MAX_REGIONS fits.
#define ARCH_MPU_ENCODED_SLOTS 8
#define ARCH_MPU_TASK_SLOTS (ARCH_MPU_ENCODED_SLOTS - 1)

// The stack then the task's regions are mprotected in slot order, so the last call over a page
// decides it.
#define ARCH_MPU_OVERLAP ARCH_MPU_OVERLAP_HIGHER
#define ARCH_MPU_STACK_SLOT 0

struct arch_mpu_slot
{
    uintptr_t base;
    size_t size; // 0 for none
};

struct arch_mpu_encoded
{
    uint32_t seated; // bit i: region i is one mprotect call
    uintptr_t base[ARCH_MPU_TASK_SLOTS];
    size_t size[ARCH_MPU_TASK_SLOTS];
    uint32_t attr[ARCH_MPU_TASK_SLOTS];
};

static inline bool arch_mpu_slot_seated(struct arch_mpu_slot const* s)
{
    return s->size != 0u;
}

// Whether slot `i` holds a descriptor.
static inline bool arch_mpu_encoded_seated(struct arch_mpu_encoded const* img, unsigned i)
{
    return ((img->seated >> i) & 1u) != 0u;
}

#endif
