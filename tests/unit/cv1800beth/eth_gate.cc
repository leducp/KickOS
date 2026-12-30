// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// CV1800B/CV1801B preliminary datasheet, 3.1.3.2 and 3.2.9, the addresses and bits written out.

#include "arch/riscv/chip/cv1800b/eth_gate.h"

#include <gtest/gtest.h>

#include <stdint.h>

#include <map>
#include <vector>

namespace
{
    namespace gate = kickos::cv1800b::eth_gate;

    constexpr uintptr_t AT = 0x4000000000u;
    constexpr uintptr_t CLK_EN_0 = AT + 0x03002000u;
    constexpr uintptr_t SOFT_RSTN_0 = AT + 0x03003000u;

    std::map<uintptr_t, uint32_t> g_regs;
    std::map<uintptr_t, uint32_t> g_stuck; // bits that stay 0
    std::vector<uintptr_t> g_written;

    void all(uint32_t value)
    {
        g_regs = {{CLK_EN_0, value}, {SOFT_RSTN_0, value}};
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

// A store to SOFT_RSTN_3, which resets the PHY, is one to a register this model does not have.
TEST(Cv1800bEthGate, AnEnableClocksTheBlockAheadOfItsResetAndLeavesThePhyAlone)
{
    all(0u);
    EXPECT_TRUE(gate::enable(AT));
    EXPECT_EQ(g_regs[CLK_EN_0], 1u << 26);
    EXPECT_EQ(g_regs[SOFT_RSTN_0], 1u << 12);
    EXPECT_EQ(g_written, (std::vector<uintptr_t>{CLK_EN_0, SOFT_RSTN_0}));
}

TEST(Cv1800bEthGate, AnEnableOfABlockThatRunsChangesNothing)
{
    all(0xFFFFFFFFu);
    EXPECT_TRUE(gate::enable(AT));
    EXPECT_EQ(g_regs[CLK_EN_0], 0xFFFFFFFFu);
    EXPECT_EQ(g_regs[SOFT_RSTN_0], 0xFFFFFFFFu);
}

TEST(Cv1800bEthGate, ABlockThatStaysInResetIsNotEnabled)
{
    all(0u);
    g_stuck[SOFT_RSTN_0] = 1u << 12;
    EXPECT_FALSE(gate::enable(AT));
}
