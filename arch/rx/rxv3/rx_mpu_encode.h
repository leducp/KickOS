// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The RX MPU page registers for a region set, apart from the register writes so a host test can
// run the encoder the commit programs from.

#ifndef KICKOS_ARCH_RX_RXV3_RX_MPU_ENCODE_H
#define KICKOS_ARCH_RX_RXV3_RX_MPU_ENCODE_H

#include <kickos/arch/arch.h>

#include "regs.h"

#include <stddef.h>
#include <stdint.h>

#if KICKOS_HAVE_MPU
namespace kickos
{
    namespace rxv3
    {
        // The page masks are field encoding, not rounding: a region the 16-byte pages cannot
        // represent EXACTLY gets REPAGE 0 (V clear), never a window widened by up to 15 bytes
        // on each side.
        inline void rx_mpu_encode_slot(uintptr_t base, size_t size, uint32_t attr,
                                       struct arch_mpu_slot* out)
        {
            out->rspage = 0;
            out->repage = 0;
            if (not arch_mpu_region_encodable(base, size))
            {
                return;
            }
            uintptr_t const end = base + size - 1; // inclusive last byte
            uint32_t uac = 0;
            if (attr & ARCH_MPU_R)
            {
                uac |= MPU_UAC_R;
            }
            if (attr & ARCH_MPU_W)
            {
                uac |= MPU_UAC_W;
            }
            if (attr & ARCH_MPU_X)
            {
                uac |= MPU_UAC_X;
            }
            out->rspage = static_cast<uint32_t>(base) & MPU_PAGE_MASK;
            out->repage = (static_cast<uint32_t>(end) & MPU_PAGE_MASK) | uac | MPU_REPAGE_V;
        }

        inline uint32_t rx_mpu_encode(struct arch_mpu_region const* regions, size_t n,
                                      struct arch_mpu_encoded* out)
        {
            uint32_t seated = 0;
            for (size_t i = 0; i < ARCH_MPU_TASK_SLOTS; i++)
            {
                out->slot[i] = {};
                if (i < n)
                {
                    rx_mpu_encode_slot(regions[i].base, regions[i].size, regions[i].attr,
                                       &out->slot[i]);
                }
                if (arch_mpu_slot_seated(&out->slot[i]))
                {
                    seated |= static_cast<uint32_t>(1) << i;
                }
            }
            return seated;
        }
    }
}
#endif

#endif
