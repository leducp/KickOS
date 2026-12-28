// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The blocks of the RP2350 that clk_peri clocks and a task may hold, each with its RESETS bit
// (datasheet RP-008373-DS-2, Table 535).

#ifndef KICKOS_ARCH_ARM_CHIP_RP2350_GRANTS_H
#define KICKOS_ARCH_ARM_CHIP_RP2350_GRANTS_H

#include <kickos/chip_mmap.h>

#include "../rp2xxx/bringup_values.h"
#include "regs/resets.h"

namespace kickos::rp2xxx::part
{
    namespace mmap = kickos::rp2350::mmap;
    namespace resets = kickos::rp2350::reg::resets;

    constexpr GrantReset GRANTS[] = {{mmap::UART0_BASE, resets::UART0},
                                     {mmap::UART1_BASE, resets::UART1},
                                     {mmap::SPI0_BASE, resets::SPI0},
                                     {mmap::SPI1_BASE, resets::SPI1}};
}

#endif
