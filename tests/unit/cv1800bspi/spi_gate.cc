// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// CV1800B/CV1801B preliminary datasheet, 3.1.3.2, 3.2.5 and 3.2.9, the addresses and bits written out.

#include "arch/riscv/chip/cv1800b/spi_gate.h"

#include <gtest/gtest.h>

#include <stdint.h>

#include <map>
#include <vector>

namespace
{
    namespace gate = kickos::cv1800b::spi_gate;

    constexpr uintptr_t AT = 0x4000000000u;
    constexpr uintptr_t CLK_EN_1 = AT + 0x03002004u;
    constexpr uintptr_t CLK_EN_3 = AT + 0x0300200Cu;
    constexpr uintptr_t CLK_BYP_0 = AT + 0x03002030u;
    constexpr uintptr_t DIV_CLK_SPI = AT + 0x03002100u;
    constexpr uintptr_t SOFT_RSTN_1 = AT + 0x03003004u;
    constexpr uint32_t CRYSTAL = 1u << 30;

    std::map<uintptr_t, uint32_t> g_regs;
    std::vector<uintptr_t> g_stores;
    uint32_t g_stuck = 0u; // SOFT_RSTN_1 bits that stay 0
    bool g_moved_live = false; // the divider was written while clk_spi ran on it

    void all(uint32_t value, uint32_t divider)
    {
        g_regs = {{CLK_EN_1, value}, {CLK_EN_3, value}, {CLK_BYP_0, value},
                  {DIV_CLK_SPI, divider}, {SOFT_RSTN_1, value}};
        g_stores.clear();
        g_stuck = 0u;
        g_moved_live = false;
    }
}

uint32_t mmio_read(uintptr_t addr, uint32_t width)
{
    EXPECT_EQ(width, 4u);
    EXPECT_EQ(g_regs.count(addr), 1u) << std::hex << addr;
    return g_regs[addr];
}

void mmio_write(uintptr_t addr, uint32_t width, uint32_t value)
{
    EXPECT_EQ(width, 4u);
    EXPECT_EQ(g_regs.count(addr), 1u) << std::hex << addr;
    if (addr == SOFT_RSTN_1)
    {
        value &= ~g_stuck;
    }
    if (addr == DIV_CLK_SPI and (g_regs[CLK_BYP_0] & CRYSTAL) == 0u)
    {
        g_moved_live = true;
    }
    g_stores.push_back(addr);
    g_regs[addr] = value;
}

TEST(Cv1800bSpiGate, EachControllerIsFoundByItsExactBase)
{
    uintptr_t const bases[] = {0x04180000u, 0x04190000u, 0x041A0000u, 0x041B0000u};
    for (uint32_t i = 0u; i < 4u; i++)
    {
        EXPECT_EQ(gate::index_of(bases[i]), i);
        EXPECT_EQ(gate::index_of(bases[i] + 4u), gate::COUNT);
    }
    EXPECT_EQ(gate::index_of(0x04000000u), gate::COUNT) << "I2C0";
}

TEST(Cv1800bSpiGate, AnEnableSetsItsControllersBitsAndNoOther)
{
    for (uint32_t i = 0u; i < 4u; i++)
    {
        SCOPED_TRACE(i);
        all(0u, 0x1u);
        EXPECT_TRUE(gate::enable(AT, i));
        EXPECT_EQ(g_regs[CLK_EN_1], 1u << (9u + i));
        EXPECT_EQ(g_regs[CLK_EN_3], 1u << 6);
        EXPECT_EQ(g_regs[CLK_BYP_0], 0u);
        EXPECT_EQ(g_regs[SOFT_RSTN_1], 1u << (8u + i));

        all(0xFFFFFFFFu, 0x1u);
        gate::reset(AT, i);
        EXPECT_EQ(g_regs[SOFT_RSTN_1], ~(1u << (8u + i)));
        EXPECT_EQ(g_regs[CLK_EN_3], 0xFFFFFFFFu) << "the clocks stay on";
        EXPECT_TRUE(gate::enable(AT, i));
        EXPECT_EQ(g_regs[SOFT_RSTN_1], 0xFFFFFFFFu);
        EXPECT_EQ(g_regs[CLK_BYP_0], ~CRYSTAL);
    }
}

TEST(Cv1800bSpiGate, WhateverTheClockWasItEndsAtItsStatedRate)
{
    // The crystal, a divider in reset, and one that divides by a field someone wrote.
    struct Found
    {
        uint32_t bypass;
        uint32_t divider;
    };
    for (Found const& f : {Found{CRYSTAL, 0x1u}, Found{0u, 0x0u}, Found{0u, 0x000F0009u}, Found{CRYSTAL, 0x000F0008u}})
    {
        SCOPED_TRACE(f.divider);
        all(0u, f.divider);
        g_regs[CLK_BYP_0] = f.bypass;
        EXPECT_EQ(gate::clock_hz(AT), 0u) << "not a rate this chip states";
        EXPECT_TRUE(gate::enable(AT, 2u));
        EXPECT_EQ(g_regs[DIV_CLK_SPI], 0x1u);
        EXPECT_FALSE(g_moved_live);
        EXPECT_EQ(gate::clock_hz(AT), 187500000u);
    }
}

TEST(Cv1800bSpiGate, AClockThatIsRightIsNotTouchedUnderAnotherControllersTransfer)
{
    all(0u, 0x1u);
    EXPECT_TRUE(gate::enable(AT, 0u));
    g_stores.clear();
    EXPECT_TRUE(gate::enable(AT, 2u));
    for (uintptr_t const at : g_stores)
    {
        EXPECT_NE(at, CLK_BYP_0);
        EXPECT_NE(at, DIV_CLK_SPI);
    }
    EXPECT_EQ(g_regs[SOFT_RSTN_1], (1u << 8) | (1u << 10));
}

TEST(Cv1800bSpiGate, ABlockThatStaysInResetIsNotEnabled)
{
    all(0u, 0x1u);
    g_stuck = 1u << 10;
    EXPECT_TRUE(gate::enable(AT, 1u));
    EXPECT_FALSE(gate::enable(AT, 2u));
}
