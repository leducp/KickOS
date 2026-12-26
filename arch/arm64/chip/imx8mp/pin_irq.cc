// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Where the ports of the i.MX 8M Plus are.

#include <kickos/chip_mmap.h>

#include "irq.h"

#include <stdint.h>

namespace kickos::imxpin
{
    namespace irq = kickos::imx8mp::irq;
    namespace mmap = kickos::imx8mp::mmap;

    constexpr uintptr_t PORT1_BASE = mmap::GPIO1_BASE;
    constexpr uintptr_t PORT_STRIDE = mmap::GPIO2_BASE - mmap::GPIO1_BASE;
    constexpr int PORT1_LINE = irq::GPIO1_LOW_IRQ;
    static_assert(mmap::GPIO3_BASE == PORT1_BASE + 2u * PORT_STRIDE
                      and mmap::GPIO4_BASE == PORT1_BASE + 3u * PORT_STRIDE
                      and mmap::GPIO5_BASE == PORT1_BASE + 4u * PORT_STRIDE,
                  "the ports are not one stride apart");
    static_assert(irq::GPIO2_LOW_IRQ == PORT1_LINE + 2
                      and irq::GPIO3_LOW_IRQ == PORT1_LINE + 4
                      and irq::GPIO4_LOW_IRQ == PORT1_LINE + 6
                      and irq::GPIO5_LOW_IRQ == PORT1_LINE + 8
                      and irq::GPIO1_HIGH_IRQ == PORT1_LINE + 1,
                  "the ports' lines do not follow one another");
}

#include "imx_pin_irq.h"
