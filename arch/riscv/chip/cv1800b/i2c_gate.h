// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The clocks and the reset of the five I2C controllers, in the kernel's CLKGEN and RSTGEN: what the
// peripheral seams of arch.h do for the holder of one. CV1800B/CV1801B preliminary datasheet, 3.1.3.2
// (SOFT_RSTN_0) and 3.2.9 (clk_en_1, clk_en_3, clk_byp_0).

#ifndef KICKOS_ARCH_RISCV_CHIP_CV1800B_I2C_GATE_H
#define KICKOS_ARCH_RISCV_CHIP_CV1800B_I2C_GATE_H

#include <kickos/chip_mmap.h>
#include <kickos/io/mmio.h>

#include <stdint.h>

namespace kickos::cv1800b::i2c_gate
{
    constexpr uintptr_t CLK_EN_1 = mmap::CLKGEN_BASE + 0x004;
    constexpr uint32_t EN_1_APB_I2C = 1u << 6; // clk_apb_i2c
    constexpr uintptr_t CLK_EN_3 = mmap::CLKGEN_BASE + 0x00C;
    constexpr uint32_t EN_3_I2C = 1u << 7;      // clk_i2c, the ic_clk of all five
    constexpr uint32_t EN_3_APB_I2C0 = 1u << 17; // clk_apb_i2c0, the others above it
    constexpr uintptr_t CLK_BYP_0 = mmap::CLKGEN_BASE + 0x030;
    constexpr uint32_t BYP_0_I2C = 1u << 31; // clk_i2c is the crystal, its reset selection
    constexpr uintptr_t SOFT_RSTN_0 = mmap::RSTGEN_BASE + 0x000;
    constexpr uint32_t RSTN_0_I2C0 = 1u << 27; // 0: in reset; the others above it

    constexpr uint32_t CRYSTAL_HZ = 25000000u;

    constexpr uintptr_t BASES[] = {mmap::I2C0_BASE, mmap::I2C1_BASE, mmap::I2C2_BASE, mmap::I2C3_BASE,
                                   mmap::I2C4_BASE};
    constexpr uint32_t COUNT = sizeof(BASES) / sizeof(BASES[0]);

    // The controller whose block starts at `base`, COUNT for none.
    constexpr uint32_t index_of(uintptr_t base)
    {
        for (uint32_t i = 0u; i < COUNT; i++)
        {
            if (BASES[i] == base)
            {
                return i;
            }
        }
        return COUNT;
    }

    // `at` is where the kernel reaches physical address 0. False for a block that stays in reset.
    // The crystal is chosen, not found: the rate of the other source follows a PLL and two dividers.
    inline bool enable(uintptr_t at, uint32_t i)
    {
        r32(at + CLK_BYP_0) = r32(at + CLK_BYP_0) | BYP_0_I2C;
        r32(at + CLK_EN_1) = r32(at + CLK_EN_1) | EN_1_APB_I2C;
        r32(at + CLK_EN_3) = r32(at + CLK_EN_3) | EN_3_I2C | (EN_3_APB_I2C0 << i);
        r32(at + SOFT_RSTN_0) = r32(at + SOFT_RSTN_0) | (RSTN_0_I2C0 << i);
        return (r32(at + SOFT_RSTN_0) & (RSTN_0_I2C0 << i)) != 0u;
    }

    // The clocks stay on.
    inline void reset(uintptr_t at, uint32_t i)
    {
        r32(at + SOFT_RSTN_0) = r32(at + SOFT_RSTN_0) & ~(RSTN_0_I2C0 << i);
    }

    // 0 while the source is not the crystal.
    inline uint32_t clock_hz(uintptr_t at)
    {
        if ((r32(at + CLK_BYP_0) & BYP_0_I2C) == 0u)
        {
            return 0u;
        }
        return CRYSTAL_HZ;
    }
}

#endif
