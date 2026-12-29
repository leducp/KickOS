// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The facts of an ENET without gigabit, as the K64F has: K64P144M120SF5RM Rev. 4, 45.4.5 (ECR 31:18) and Table
// 45-33, note 1.

#ifndef KICKOS_TESTS_UNIT_DRVBRINGUP_ENET_FAST_ETHERNET_REGS_ENET_H
#define KICKOS_TESTS_UNIT_DRVBRINGUP_ENET_FAST_ETHERNET_REGS_ENET_H

#include <stdint.h>

namespace kickos::enet
{
    constexpr uint32_t ECR_FIXED = 0xF0000000u;
    constexpr bool GIGABIT = false;
    constexpr uint32_t DMA_ALIGN = 16;
}

#endif
