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
    constexpr uint32_t PORT_COUNT = 5u;
    constexpr uint32_t PIN_COUNT = 32u;

    // A lock holds the PCR until the next reset, and the terminal panic re-muxes the LED pin.
    constexpr int refusal(uint32_t port, uint32_t pin, uint32_t func, uint32_t led_port,
                          uint32_t led_pin)
    {
        if (port >= PORT_COUNT or pin >= PIN_COUNT)
        {
            return -KOS_EINVAL;
        }
        if ((func & reg::port::PCR_LK) != 0u and port == led_port and pin == led_pin)
        {
            return -KOS_EINVAL;
        }
        return 0;
    }
}

#endif
