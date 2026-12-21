// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The PL011 as QEMU virt seats it.

#ifndef KICKOS_ARCH_ARM64_CHIP_VIRT_ARM64_REGS_PL011_H
#define KICKOS_ARCH_ARM64_CHIP_VIRT_ARM64_REGS_PL011_H

#include <stdint.h>

#include "../../../../common/pl011_regs.h"

namespace kickos::pl011
{
    // UARTCLK, from the device tree QEMU publishes.
    constexpr uint32_t CLOCK_HZ = 24000000u;

    inline uint32_t clock_hz(uintptr_t)
    {
        return CLOCK_HZ;
    }

    // Both UARTs run from power-on.
    inline int32_t enable(uintptr_t)
    {
        return 0;
    }
}

#endif
