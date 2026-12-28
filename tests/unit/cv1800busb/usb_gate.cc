// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// CV1800B/CV1801B preliminary datasheet, 3.1.3.2 and 3.2.9, the addresses and bits written out.

#include "arch/riscv/chip/cv1800b/usb_gate.h"

#include <gtest/gtest.h>

#include <stdint.h>

#include <map>
#include <vector>

namespace
{
    namespace gate = kickos::cv1800b::usb_gate;

    constexpr uintptr_t AT = 0x4000000000u;
    constexpr uintptr_t CLK_EN_1 = AT + 0x03002004u;
    constexpr uintptr_t SOFT_RSTN_0 = AT + 0x03003000u;
    constexpr uintptr_t SOFT_RSTN_1 = AT + 0x03003004u;

    std::map<uintptr_t, uint32_t> g_regs;
    std::map<uintptr_t, uint32_t> g_stuck; // bits that stay 0
    std::vector<uintptr_t> g_written;

    void all(uint32_t value)
    {
        g_regs = {{CLK_EN_1, value}, {SOFT_RSTN_0, value}, {SOFT_RSTN_1, value}};
        g_stuck.clear();
        g_written.clear();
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
    g_regs[addr] = value & ~g_stuck[addr];
    g_written.push_back(addr);
}

TEST(Cv1800bUsbGate, AnEnableClocksTheCoreAndReleasesThePhyAheadOfIt)
{
    all(0u);
    EXPECT_TRUE(gate::enable(AT));
    EXPECT_EQ(g_regs[CLK_EN_1], (1u << 28) | (1u << 29));
    EXPECT_EQ(g_regs[SOFT_RSTN_1], 1u << 26);
    EXPECT_EQ(g_regs[SOFT_RSTN_0], 1u << 11);
    EXPECT_EQ(g_written, (std::vector<uintptr_t>{CLK_EN_1, SOFT_RSTN_1, SOFT_RSTN_0}));
}

TEST(Cv1800bUsbGate, AResetTakesTheCoreAloneAndAnEnableGivesItBack)
{
    all(0xFFFFFFFFu);
    gate::reset(AT);
    EXPECT_EQ(g_regs[SOFT_RSTN_0], ~(1u << 11));
    EXPECT_EQ(g_regs[SOFT_RSTN_1], 0xFFFFFFFFu);
    EXPECT_EQ(g_regs[CLK_EN_1], 0xFFFFFFFFu) << "the clocks stay on";
    EXPECT_TRUE(gate::enable(AT));
    EXPECT_EQ(g_regs[SOFT_RSTN_0], 0xFFFFFFFFu);
}

TEST(Cv1800bUsbGate, ABlockThatStaysInResetIsNotEnabled)
{
    all(0u);
    g_stuck[SOFT_RSTN_0] = 1u << 11;
    EXPECT_FALSE(gate::enable(AT));
    all(0u);
    g_stuck[SOFT_RSTN_1] = 1u << 26;
    EXPECT_FALSE(gate::enable(AT));
}
