// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// RISC-V RV32 PMP: the ten CSR words a switch writes, entries 0..7. They pack the eight cfg
// BYTES four to a word across pmpcfg0/pmpcfg1, so the packing is a property of the whole set
// and not of any one region. Entries 8 and 9 are the code window, written once at boot.

#ifndef KICKOS_ARCH_MPU_ENCODED_H
#define KICKOS_ARCH_MPU_ENCODED_H

#include <stdbool.h>
#include <stdint.h>

#include <kickos/arch/mpu_overlap.h>

// Descriptors a switch programs: the task's, then the running thread's stack.
// kernel/include/kickos/mpuset.h static_asserts that KICKOS_MPU_MAX_REGIONS fits.
#define ARCH_MPU_ENCODED_SLOTS 8
#define ARCH_MPU_TASK_SLOTS (ARCH_MPU_ENCODED_SLOTS - 1)

// The code window is not in a task's set.
#define ARCH_MPU_CODE_WINDOW_FIXED 1

// Privileged spec, PMP prioritization: the lowest-numbered entry matching an access decides it.
#define ARCH_MPU_OVERLAP ARCH_MPU_OVERLAP_LOWER
// Past the task's regions: one over a part of the stack decides it.
#define ARCH_MPU_STACK_SLOT ARCH_MPU_TASK_SLOTS

struct arch_mpu_slot
{
    uint32_t addr; // pmpaddr7, NAPOT
    uint32_t cfg1; // its byte of pmpcfg1, in place, the others 0
};

struct arch_mpu_encoded
{
    uint32_t addr[ARCH_MPU_TASK_SLOTS]; // pmpaddr0..6, NAPOT
    uint32_t cfg[2];                    // pmpcfg0, pmpcfg1, the stack's byte 0
};

static inline bool arch_mpu_slot_seated(struct arch_mpu_slot const* s)
{
    return s->cfg1 != 0u;
}

// Whether slot `i` holds a descriptor: its pmpcfg byte is 0 where it does not.
static inline bool arch_mpu_encoded_seated(struct arch_mpu_encoded const* img, unsigned i)
{
    return ((img->cfg[i / 4u] >> (8u * (i % 4u))) & 0xFFu) != 0u;
}

#endif
