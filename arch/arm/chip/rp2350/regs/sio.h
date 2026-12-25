// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// RP2350 SIO (single-cycle IO) GPIO register map (RP2350 datasheet RP-008373-DS-2,
// 3.1.11). SIO lives on the core-local bus at 0xD0000000, NOT the APB, so it does
// NOT use the ATOMIC_SET/CLR aliases; each GPIO_OUT / GPIO_OE register has its
// own dedicated SET / CLR sibling. The low bank is GPIO0 to 31, and the HI bank, one word above
// each low register, GPIO32 to 47. A pin must first be muxed to the SIO funcsel
// (regs/io_bank0.h) before SIO drives it.

#ifndef KICKOS_ARCH_ARM_CHIP_RP2350_REGS_SIO_H
#define KICKOS_ARCH_ARM_CHIP_RP2350_REGS_SIO_H

#include <kickos/chip_mmap.h>

#include <stdint.h>

namespace kickos::rp2350::reg::sio
{
    constexpr uintptr_t BASE = mmap::SIO_BASE;

    constexpr uintptr_t GPIO_OUT_SET = BASE + 0x018u; // set 1s in GPIO_OUT (bank 0)
    constexpr uintptr_t GPIO_OUT_CLR = BASE + 0x020u; // clear 1s in GPIO_OUT (bank 0)

    // The registers setting and clearing pin `n`'s level, then its output enable, at bit n mod 32.
    constexpr uintptr_t gpio_out_set(uint32_t n) { return GPIO_OUT_SET + (n / 32u) * 4u; }
    constexpr uintptr_t gpio_out_clr(uint32_t n) { return GPIO_OUT_CLR + (n / 32u) * 4u; }
    constexpr uintptr_t gpio_oe_set(uint32_t n) { return BASE + 0x038u + (n / 32u) * 4u; }
    constexpr uintptr_t gpio_oe_clr(uint32_t n) { return BASE + 0x040u + (n / 32u) * 4u; }
    static_assert(gpio_oe_set(32u) == BASE + 0x03Cu and gpio_oe_clr(47u) == BASE + 0x044u,
                  "GPIO32 to 47 are not reached through GPIO_HI_OE_SET and GPIO_HI_OE_CLR");
}

#endif
