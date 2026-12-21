// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The RP2350 partition gate's rows checked before any is written, and the register image each
// one gives its node's core.

#include "arch/arm/chip/rp2350/accessctrl_rows.h"

#include <gtest/gtest.h>

#include <stdint.h>

namespace
{
    namespace accessctrl = kickos::rp2350::accessctrl;
    namespace gate = kickos::rp2350::reg::accessctrl;

    constexpr uint8_t RW = KICKOS_GATE_R | KICKOS_GATE_W;
    constexpr uint32_t NODE_CORE[] = {0u, 1u};
    constexpr uint32_t NODES = 2u;
    // Table 911's reset value of UART0's register: DBG, DMA, CORE1, CORE0, SP and SU.
    constexpr uint32_t UART0_RESET = 0xFCu;
    // The board's console UART, UART1 on pizero2350.
    constexpr uint32_t CONSOLE = 0xA4u;

    kickos_gate_row row(uint16_t reg, uint8_t node)
    {
        return {0x40070000ull, 0x4000ull, 0, reg, node, RW, 0};
    }

    // Node 0's kernel drives the board's console and node 1's drives none.
    constexpr uint32_t NODE_CONSOLE[] = {CONSOLE, 0u};
    constexpr uint32_t NO_CONSOLE[] = {0u, 0u};

    accessctrl::Refusal refusal(kickos_gate_row const* rows, uint16_t count, uint16_t& at)
    {
        return accessctrl::refusal_of(rows, count, NODE_CORE, NODE_CONSOLE, NODES, at);
    }
}

TEST(Rp2350Gate, AmppingIsAdmitted)
{
    kickos_gate_row const rows[] = {row(0xA0u, 0u)};
    uint16_t at = 0;
    EXPECT_EQ(refusal(rows, 1u, at), accessctrl::Refusal::NONE);
}

TEST(Rp2350Gate, ImageGivesTheNodesCoreAloneAndKeepsDma)
{
    EXPECT_EQ(accessctrl::image_of(UART0_RESET, 0u), 0xACCE00DCu);
    EXPECT_EQ(accessctrl::image_of(UART0_RESET, 1u), 0xACCE00ECu);
    EXPECT_EQ(accessctrl::image_of(UART0_RESET & ~gate::DMA, 0u), 0xACCE009Cu);
}

// Table 911's reset images of ROM (every bit) and UART0 (no Non-secure bit).
TEST(Rp2350Gate, ClosingAPortDropsOnlyItsNonSecureBits)
{
    EXPECT_EQ(accessctrl::closed_to_nonsecure(0xFFu), 0xACCE00FCu);
    EXPECT_EQ(accessctrl::closed_to_nonsecure(UART0_RESET), 0xACCE00FCu);
    EXPECT_EQ(accessctrl::closed_to_nonsecure(0xACCE00FFu), 0xACCE00FCu);
    EXPECT_FALSE(accessctrl::admits_nonsecure(accessctrl::closed_to_nonsecure(0xFFu)));
    EXPECT_TRUE(accessctrl::admits_nonsecure(gate::NSP));
    EXPECT_TRUE(accessctrl::admits_nonsecure(gate::NSU));
}

// A partition row's image admits only its node's core, Secure, so closing never reopens a port.
TEST(Rp2350Gate, APartitionImageAdmitsNoNonSecureMaster)
{
    EXPECT_FALSE(accessctrl::admits_nonsecure(accessctrl::image_of(0xFFu, 0u)));
    EXPECT_FALSE(accessctrl::admits_nonsecure(accessctrl::image_of(0xFFu, 1u)));
}

TEST(Rp2350Gate, RefusesARegisterNoNodeIsAssigned)
{
    uint16_t const never[] = {0x14u, 0x18u, 0x1Cu, 0x2Cu, 0x40u, 0x44u, 0x64u, 0x68u, 0x70u, 0x98u,
                              0xC0u, 0xC4u, 0xCCu, 0xD0u, 0xD4u, 0xD8u, 0xE0u, 0xE4u, 0xE8u};
    for (uint16_t reg : never)
    {
        kickos_gate_row const rows[] = {row(0xA0u, 0u), row(reg, 1u)};
        uint16_t at = 0;
        EXPECT_EQ(refusal(rows, 2u, at), accessctrl::Refusal::NEVER) << reg;
        EXPECT_EQ(at, 1u) << reg;
    }
}

// A node's console UART goes to that node alone, whichever UART and node.
TEST(Rp2350Gate, AssignsAKernelConsoleUartToItsOwnNodeAlone)
{
    kickos_gate_row const own[] = {row(0x48u, 0u), row(CONSOLE, 0u)};
    uint16_t at = 0;
    EXPECT_EQ(refusal(own, 2u, at), accessctrl::Refusal::NONE);
    kickos_gate_row const far[] = {row(0x48u, 0u), row(CONSOLE, 1u)};
    EXPECT_EQ(refusal(far, 2u, at), accessctrl::Refusal::NEVER);
    EXPECT_EQ(at, 1u);
    uint32_t const peer_console[] = {0u, CONSOLE};
    EXPECT_EQ(accessctrl::refusal_of(far, 2u, NODE_CORE, peer_console, NODES, at), accessctrl::Refusal::NONE);
    EXPECT_EQ(accessctrl::refusal_of(own, 2u, NODE_CORE, peer_console, NODES, at), accessctrl::Refusal::NEVER)
        << "a peer kernel's console given to the node that checks the table";
    EXPECT_EQ(at, 1u);
    uint32_t const uart0_console[] = {gate::UART0, 0u};
    kickos_gate_row const rows[] = {row(0x48u, 0u), row(gate::UART0, 1u)};
    EXPECT_EQ(accessctrl::refusal_of(rows, 2u, NODE_CORE, uart0_console, NODES, at), accessctrl::Refusal::NEVER);
    kickos_gate_row const other[] = {row(0x48u, 0u), row(gate::UART1, 1u), row(gate::UART0, 0u)};
    EXPECT_EQ(accessctrl::refusal_of(other, 3u, NODE_CORE, uart0_console, NODES, at), accessctrl::Refusal::NONE);
}

// A node with no console holds none back.
TEST(Rp2350Gate, AssignsEitherUartWhereNoKernelDrivesAConsole)
{
    kickos_gate_row const rows[] = {row(0xA0u, 0u), row(0xA4u, 1u)};
    uint16_t at = 0;
    EXPECT_EQ(accessctrl::refusal_of(rows, 2u, NODE_CORE, NO_CONSOLE, NODES, at), accessctrl::Refusal::NONE);
    EXPECT_EQ(accessctrl::console_left_open(rows, 2u, NO_CONSOLE, NODES), 0u);
}

// A register no row names keeps its reset image, which admits both cores.
TEST(Rp2350Gate, RefusesATableThatLeavesAKernelConsoleUnassigned)
{
    kickos_gate_row const with[] = {row(0x48u, 0u), row(CONSOLE, 0u)};
    EXPECT_EQ(accessctrl::console_left_open(with, 2u, NODE_CONSOLE, NODES), 0u);
    kickos_gate_row const without[] = {row(0x48u, 0u), row(gate::UART0, 1u)};
    EXPECT_EQ(accessctrl::console_left_open(without, 2u, NODE_CONSOLE, NODES), CONSOLE);
    EXPECT_EQ(accessctrl::console_left_open(without, 0u, NODE_CONSOLE, NODES), CONSOLE) << "an empty table";
    uint32_t const peer_console[] = {0u, gate::UART0};
    EXPECT_EQ(accessctrl::console_left_open(with, 2u, peer_console, NODES), gate::UART0)
        << "the console of a peer's kernel";
    EXPECT_EQ(accessctrl::console_left_open(without, 2u, peer_console, NODES), 0u);
}

TEST(Rp2350Gate, NamesTheRegisterOfEachUart)
{
    EXPECT_EQ(gate::uart_reg(0), 0xA0u);
    EXPECT_EQ(gate::uart_reg(1), 0xA4u);
    EXPECT_EQ(gate::uart_reg(-1), 0u);
    EXPECT_EQ(gate::uart_reg(2), 0u);
}

TEST(Rp2350Gate, RefusesARegisterTwoRowsName)
{
    kickos_gate_row const rows[] = {row(0xA0u, 0u), row(0x48u, 0u), row(0xA0u, 1u)};
    uint16_t at = 0;
    EXPECT_EQ(refusal(rows, 3u, at), accessctrl::Refusal::TWICE);
    EXPECT_EQ(at, 2u);
}

TEST(Rp2350Gate, RefusesWhatIsNoBusRegisterOrCore)
{
    uint16_t at = 0;
    kickos_gate_row bad[] = {row(0x10u, 0u)};
    EXPECT_EQ(refusal(bad, 1u, at), accessctrl::Refusal::REGISTER);
    bad[0] = row(0xECu, 0u);
    EXPECT_EQ(refusal(bad, 1u, at), accessctrl::Refusal::REGISTER);
    bad[0] = row(0xA2u, 0u);
    EXPECT_EQ(refusal(bad, 1u, at), accessctrl::Refusal::REGISTER);
    bad[0] = row(0xA0u, 2u);
    EXPECT_EQ(refusal(bad, 1u, at), accessctrl::Refusal::NODE);
    uint32_t const far_core[] = {0u, 2u};
    bad[0] = row(0xA0u, 1u);
    EXPECT_EQ(accessctrl::refusal_of(bad, 1u, far_core, NODE_CONSOLE, NODES, at), accessctrl::Refusal::NODE);
}
