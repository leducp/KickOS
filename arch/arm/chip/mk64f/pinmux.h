// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What KOS_SYS_PINMUX_SET refuses of a raw PCR value on the MK64F, free of the chip's generated
// headers so a host unit test can pin it.

#ifndef KICKOS_ARCH_ARM_CHIP_MK64F_PINMUX_H
#define KICKOS_ARCH_ARM_CHIP_MK64F_PINMUX_H

#include <kickos/sys/errno.h>

#include <stdint.h>

#include "regs/port.h"

namespace kickos::mk64f::pinmux
{
    // The word is the function the kernel judged and the pad bits, nothing else. A lock would
    // outlive its holder and drop the next one's writes, the panic's on the LED pin among them;
    // IRQC would raise the port's interrupt or a DMA request whatever the function.
    constexpr int refusal(uint32_t func)
    {
        if ((func & ~reg::port::PCR_FUNCTION_AND_PAD) != 0u)
        {
            return -KOS_EINVAL;
        }
        return 0;
    }
}

#endif
