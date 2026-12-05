// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The ports KOS_SYS_PINMUX_SET may address on the XMC4800, free of the chip's generated headers so
// a host unit test can pin it.

#ifndef KICKOS_ARCH_ARM_CHIP_XMC4800_PINMUX_H
#define KICKOS_ARCH_ARM_CHIP_XMC4800_PINMUX_H

#include <stdint.h>

namespace kickos::xmc::pinmux
{
    // P0 to P9, P14 and P15 (RM V1.3 Table 26-2); 0x48028A00 to 0x48028DFF has no port behind it.
    constexpr bool port_present(uint32_t port)
    {
        return port <= 9u or port == 14u or port == 15u;
    }
}

#endif
