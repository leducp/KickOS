// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The PL011 as both RP2xxx parts seat it: UARTCLK is clk_peri (RP2040 datasheet RP-008371-DS-1,
// 4.2; RP2350 datasheet RP-008373-DS-2, 12.1). Both answers below are system calls, so this
// header is for a userspace driver only.

#ifndef KICKOS_ARCH_ARM_CHIP_RP2XXX_REGS_PL011_H
#define KICKOS_ARCH_ARM_CHIP_RP2XXX_REGS_PL011_H

#include <kickos/sys.h>

#include <stdint.h>

#include "../../../../common/pl011_regs.h"

namespace kickos::pl011
{
    // 0 for a place that holds no UART's window, or while clk_peri runs off the ring oscillator.
    inline uint32_t clock_hz(uint32_t window)
    {
        return kos_periph_clock_hz(window);
    }

    // A UART the boot did not start is held in reset, where its registers do not answer.
    inline int32_t enable(uint32_t window)
    {
        return kos_periph_enable(window);
    }
}

#endif
