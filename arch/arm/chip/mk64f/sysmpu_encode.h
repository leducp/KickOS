// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The SYSMPU region descriptor words for a region set, apart from the register writes so a host
// test can run the encoder the commit programs from.

#ifndef KICKOS_ARCH_ARM_CHIP_MK64F_SYSMPU_ENCODE_H
#define KICKOS_ARCH_ARM_CHIP_MK64F_SYSMPU_ENCODE_H

#include <kickos/arch/arch.h>

#include "sysmpu_rights.h"

#include <stddef.h>
#include <stdint.h>

#if KICKOS_HAVE_MPU
// SRTADDR/ENDADDR are addr[31:5], so a region whose base or end is not 32-byte aligned would be
// programmed as a window rounded outward from what was asked; such a region gets WORD2 0
// instead, which the commit reads as "invalidate this descriptor".
static inline void sysmpu_encode_slot(uintptr_t base, size_t size, uint32_t attr,
                                      struct arch_mpu_slot* out)
{
    out->word0 = 0;
    out->word1 = 0;
    out->word2 = 0;
    if (arch_mpu_region_encodable(base, size))
    {
        out->word0 = static_cast<uint32_t>(base);
        out->word1 = static_cast<uint32_t>(base + size - 1);
        out->word2 = sysmpu_word2(attr);
    }
}

static inline uint32_t sysmpu_encode(struct arch_mpu_region const* regions, size_t n,
                                     struct arch_mpu_encoded* out)
{
    uint32_t seated = 0;
    for (size_t i = 0; i < ARCH_MPU_TASK_SLOTS; i++)
    {
        out->slot[i] = {};
        if (i < n)
        {
            sysmpu_encode_slot(regions[i].base, regions[i].size, regions[i].attr,
                               &out->slot[i]);
        }
        if (arch_mpu_slot_seated(&out->slot[i]))
        {
            seated |= static_cast<uint32_t>(1) << i;
        }
    }
    return seated;
}

#endif

#endif
