// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What the i.MX RT1062's ENET adds to the block (system/driver/enet/enet_regs.h). IMXRT1060RM Rev. 3, 41.

#ifndef KICKOS_ARCH_ARM_CHIP_IMXRT1062_REGS_ENET_H
#define KICKOS_ARCH_ARM_CHIP_IMXRT1062_REGS_ENET_H

#include <stdint.h>

namespace kickos::enet
{
    // ECR 31:18, which are written as they reset (41.5.1.6.4).
    constexpr uint32_t ECR_FIXED = 0x70000000u;
    constexpr bool GIGABIT = false;
    // Of a frame's buffer and of a ring (Table 41-32, note 1; 41.5.1.22.2).
    constexpr uint32_t DMA_ALIGN = 64;
    // RXIC0 and TXIC0 (41.5.1.15, 41.5.1.16).
    constexpr bool COALESCES = true;
}

#endif
