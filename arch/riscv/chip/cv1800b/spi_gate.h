// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The clocks and the reset of the four SPI controllers, in the kernel's CLKGEN and RSTGEN: what the
// peripheral seams of arch.h do for the holder of one. CV1800B/CV1801B preliminary datasheet, 3.1.3.2
// (SOFT_RSTN_1), 3.2.5 (Table 3-4) and 3.2.9 (clk_en_1, clk_en_3, clk_byp_0, div_clk_spi).

#ifndef KICKOS_ARCH_RISCV_CHIP_CV1800B_SPI_GATE_H
#define KICKOS_ARCH_RISCV_CHIP_CV1800B_SPI_GATE_H

#include <kickos/chip_mmap.h>
#include <kickos/io/mmio.h>

#include <stdint.h>

namespace kickos::cv1800b::spi_gate
{
    constexpr uintptr_t CLK_EN_1 = mmap::CLKGEN_BASE + 0x004;
    constexpr uint32_t EN_1_APB_SPI0 = 1u << 9; // clk_apb_spi0, the others above it
    constexpr uintptr_t CLK_EN_3 = mmap::CLKGEN_BASE + 0x00C;
    constexpr uint32_t EN_3_SPI = 1u << 6; // clk_spi, the reference clock of all four
    constexpr uintptr_t CLK_BYP_0 = mmap::CLKGEN_BASE + 0x030;
    constexpr uint32_t BYP_0_SPI = 1u << 30; // clk_spi is the crystal, its reset selection
    constexpr uintptr_t DIV_CLK_SPI = mmap::CLKGEN_BASE + 0x100;
    constexpr uint32_t DIV_RUNS = 1u << 0;     // 0: the divider is in reset
    constexpr uint32_t DIV_BY_FIELD = 1u << 3; // 0: it divides by its initial value
    constexpr uintptr_t SOFT_RSTN_1 = mmap::RSTGEN_BASE + 0x004;
    constexpr uint32_t RSTN_1_SPI0 = 1u << 8; // 0: in reset; the others above it

    // FPLL, 1500 MHz (Table 3-1), over the divider's initial value, 8 (Table 3-4).
    constexpr uint32_t CLOCK_HZ = 1500000000u / 8u;

    constexpr uintptr_t BASES[] = {mmap::SPI0_BASE, mmap::SPI1_BASE, mmap::SPI2_BASE, mmap::SPI3_BASE};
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

    // `at` is where the kernel reaches physical address 0. 0 while clk_spi is not FPLL over 8.
    inline uint32_t clock_hz(uintptr_t at)
    {
        if ((r32(at + CLK_BYP_0) & BYP_0_SPI) != 0u
            or (r32(at + DIV_CLK_SPI) & (DIV_RUNS | DIV_BY_FIELD)) != DIV_RUNS)
        {
            return 0u;
        }
        return CLOCK_HZ;
    }

    // False for a block that stays in reset. Another controller may be in a transfer on the clock they
    // share, so one that is right is left alone. The divider moves with clk_spi on the crystal.
    inline bool enable(uintptr_t at, uint32_t i)
    {
        if (clock_hz(at) == 0u)
        {
            r32(at + CLK_BYP_0) = r32(at + CLK_BYP_0) | BYP_0_SPI;
            r32(at + DIV_CLK_SPI) = DIV_RUNS;
            r32(at + CLK_BYP_0) = r32(at + CLK_BYP_0) & ~BYP_0_SPI;
        }
        r32(at + CLK_EN_1) = r32(at + CLK_EN_1) | (EN_1_APB_SPI0 << i);
        r32(at + CLK_EN_3) = r32(at + CLK_EN_3) | EN_3_SPI;
        r32(at + SOFT_RSTN_1) = r32(at + SOFT_RSTN_1) | (RSTN_1_SPI0 << i);
        return (r32(at + SOFT_RSTN_1) & (RSTN_1_SPI0 << i)) != 0u;
    }

    // The clocks stay on.
    inline void reset(uintptr_t at, uint32_t i)
    {
        r32(at + SOFT_RSTN_1) = r32(at + SOFT_RSTN_1) & ~(RSTN_1_SPI0 << i);
    }
}

#endif
