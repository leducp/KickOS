// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What the MK64F's ENET adds to the block (system/driver/enet/enet_regs.h). K64P144M120SF5RM Rev. 5, 45.

#ifndef KICKOS_ARCH_ARM_CHIP_MK64F_REGS_ENET_H
#define KICKOS_ARCH_ARM_CHIP_MK64F_REGS_ENET_H

#include <stdint.h>

namespace kickos::enet
{
    // ECR 31:18, which are written as they reset (45.4.5).
    constexpr uint32_t ECR_FIXED = 0xF0000000u;
    constexpr bool GIGABIT = false;
    // Of a frame's buffer and of a ring (Table 45-33, note 1; 45.4.19).
    constexpr uint32_t DMA_ALIGN = 16;
    // Its register map (45.4) has neither RXIC nor TXIC.
    constexpr bool COALESCES = false;
}

#endif
