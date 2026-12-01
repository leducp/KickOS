// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The ports KOS_SYS_PINMUX_SET may address on the STM32F411, free of the chip's generated headers
// so a host unit test can pin it.

#ifndef KICKOS_ARCH_ARM_CHIP_STM32F411_PINMUX_H
#define KICKOS_ARCH_ARM_CHIP_STM32F411_PINMUX_H

#include <stdint.h>

namespace kickos::stm32f411::pinmux
{
    // GPIOA to GPIOE and GPIOH: F and G are not on this part (RM0383 Table 1).
    constexpr bool port_present(uint32_t port)
    {
        return port <= 4u or port == 7u;
    }
}

#endif
