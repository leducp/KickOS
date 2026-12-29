// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// CV1800B/CV1801B preliminary datasheet, 3.1.3.2 and 3.2.9, the addresses and bits written out.

#include "arch/riscv/chip/cv1800b/i2c_gate.h"

#include <gtest/gtest.h>

#include <stdint.h>

#include <map>

namespace
{
    namespace gate = kickos::cv1800b::i2c_gate;

    constexpr uintptr_t AT = 0x4000000000u;
    constexpr uintptr_t CLK_EN_1 = AT + 0x03002004u;
    constexpr uintptr_t CLK_EN_3 = AT + 0x0300200Cu;
    constexpr uintptr_t CLK_BYP_0 = AT + 0x03002030u;
    constexpr uintptr_t SOFT_RSTN_0 = AT + 0x03003000u;

    std::map<uintptr_t, uint32_t> g_regs;
    uint32_t g_stuck = 0u; // SOFT_RSTN_0 bits that stay 0

    void all(uint32_t value)
    {
        g_regs = {{CLK_EN_1, value}, {CLK_EN_3, value}, {CLK_BYP_0, value}, {SOFT_RSTN_0, value}};
        g_stuck = 0u;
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
    if (addr == SOFT_RSTN_0)
    {
        value &= ~g_stuck;
    }
    g_regs[addr] = value;
}

TEST(Cv1800bI2cGate, EachControllerIsFoundByItsExactBase)
{
    uintptr_t const bases[] = {0x04000000u, 0x04010000u, 0x04020000u, 0x04030000u, 0x04040000u};
    for (uint32_t i = 0u; i < 5u; i++)
    {
        EXPECT_EQ(gate::index_of(bases[i]), i);
        EXPECT_EQ(gate::index_of(bases[i] + 4u), gate::COUNT);
    }
    EXPECT_EQ(gate::index_of(0x04140000u), gate::COUNT) << "UART0";
}

TEST(Cv1800bI2cGate, AnEnableSetsItsControllersBitsAndNoOther)
{
    for (uint32_t i = 0u; i < 5u; i++)
    {
        SCOPED_TRACE(i);
        all(0u);
        EXPECT_EQ(gate::clock_hz(AT), 0u) << "a source whose rate is not the crystal's";
        EXPECT_TRUE(gate::enable(AT, i));
        EXPECT_EQ(g_regs[CLK_EN_1], 1u << 6);
        EXPECT_EQ(g_regs[CLK_EN_3], (1u << 7) | (1u << (17u + i)));
        EXPECT_EQ(g_regs[CLK_BYP_0], 1u << 31);
        EXPECT_EQ(g_regs[SOFT_RSTN_0], 1u << (27u + i));
        EXPECT_EQ(gate::clock_hz(AT), 25000000u);

        all(0xFFFFFFFFu);
        gate::reset(AT, i);
        EXPECT_EQ(g_regs[SOFT_RSTN_0], ~(1u << (27u + i)));
        EXPECT_EQ(g_regs[CLK_EN_3], 0xFFFFFFFFu) << "the clocks stay on";
        EXPECT_TRUE(gate::enable(AT, i));
        EXPECT_EQ(g_regs[SOFT_RSTN_0], 0xFFFFFFFFu);
    }
}

TEST(Cv1800bI2cGate, ABlockThatStaysInResetIsNotEnabled)
{
    all(0u);
    g_stuck = 1u << 29;
    EXPECT_TRUE(gate::enable(AT, 1u));
    EXPECT_FALSE(gate::enable(AT, 2u));
}
