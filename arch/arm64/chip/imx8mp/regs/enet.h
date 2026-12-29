// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What the i.MX 8M Plus's ENET adds to the block (system/driver/enet/enet_regs.h). IMX8MPRM Rev. 3.

#ifndef KICKOS_ARCH_ARM64_CHIP_IMX8MP_REGS_ENET_H
#define KICKOS_ARCH_ARM64_CHIP_IMX8MP_REGS_ENET_H

#include <stdint.h>

namespace kickos::enet
{
    // ECR 31:18, which are written as they reset (11.6.4.1.6.3).
    constexpr uint32_t ECR_FIXED = 0x70000000u;
    // An ENET1G: RGMII and 1000 Mbit/s (11.6.4.1.6.3, 11.6.4.1.10.3).
    constexpr bool GIGABIT = true;
    // Of a frame's buffer and of a ring (Table 11-79, note 1; 11.6.4.1.28).
    constexpr uint32_t DMA_ALIGN = 64;
    // RXIC and TXIC (11.6.4.1.15, 11.6.4.1.16).
    constexpr bool COALESCES = true;
}

#endif
