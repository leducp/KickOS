// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The addresses and bits written out: the mailbox as Sophgo's cvi_mailbox.h places it, SOFT_CPU_RSTN of the
// CV1800B/CV1801B preliminary datasheet, 3.1.3, and the two registers no document lists (second_core.h).

#include "arch/riscv/chip/cv1800b/mailbox.h"
#include "arch/riscv/chip/cv1800b/second_core.h"

#include <gtest/gtest.h>

#include <stdint.h>

#include <map>
#include <utility>
#include <vector>

namespace
{
    namespace mailbox = kickos::cv1800b::mailbox;
    namespace second_core = kickos::cv1800b::second_core;

    constexpr uintptr_t AT = 0x4000000000u;
    constexpr uintptr_t MAILBOX = AT + 0x01900000u;
    constexpr uintptr_t RING = MAILBOX + 0x60u;
    constexpr uintptr_t START_LOW = AT + 0x020B0020u;
    constexpr uintptr_t START_HIGH = AT + 0x020B0024u;
    constexpr uintptr_t ENABLE = AT + 0x020B0004u;
    constexpr uintptr_t SOFT_CPU_RSTN = AT + 0x03003024u;

    // The mailbox numbers its cores from 1.
    constexpr uintptr_t enable_of(uint32_t core)
    {
        return MAILBOX + 0x04u * (core + 1u);
    }
    constexpr uintptr_t clear_of(uint32_t core)
    {
        return MAILBOX + 0x10u + 0x10u * (core + 1u);
    }
    constexpr uintptr_t state_of(uint32_t core)
    {
        return MAILBOX + 0x18u + 0x10u * (core + 1u);
    }

    uint32_t g_raised[2];
    uint32_t g_enabled[2];
    std::map<uintptr_t, uint32_t> g_regs;
    std::vector<std::pair<char, uintptr_t>> g_seen;

    void all(uint32_t raised, uint32_t enabled)
    {
        g_raised[0] = raised;
        g_raised[1] = raised;
        g_enabled[0] = enabled;
        g_enabled[1] = enabled;
        g_regs = {{START_LOW, 0u}, {START_HIGH, 0u}, {ENABLE, 0u}, {SOFT_CPU_RSTN, 0x20u}};
        g_seen.clear();
    }

    std::vector<uintptr_t> written()
    {
        std::vector<uintptr_t> at;
        for (auto const& [kind, addr] : g_seen)
        {
            if (kind == 'w')
            {
                at.push_back(addr);
            }
        }
        return at;
    }
}

uint32_t mmio_read(uintptr_t addr, uint32_t width)
{
    EXPECT_EQ(width, 4u);
    g_seen.push_back({'r', addr});
    for (uint32_t core = 0; core < 2u; core++)
    {
        if (addr == state_of(core))
        {
            return g_raised[core] & g_enabled[core];
        }
        if (addr == enable_of(core))
        {
            return g_enabled[core];
        }
    }
    EXPECT_EQ(g_regs.count(addr), 1u) << std::hex << addr;
    return g_regs[addr];
}

void mmio_write(uintptr_t addr, uint32_t width, uint32_t value)
{
    EXPECT_EQ(width, 4u);
    g_seen.push_back({'w', addr});
    if (addr == RING)
    {
        g_raised[0] |= value;
        g_raised[1] |= value;
        return;
    }
    for (uint32_t core = 0; core < 2u; core++)
    {
        if (addr == clear_of(core))
        {
            g_raised[core] &= ~value;
            return;
        }
        if (addr == enable_of(core))
        {
            g_enabled[core] = value;
            return;
        }
    }
    EXPECT_EQ(g_regs.count(addr), 1u) << std::hex << addr;
    g_regs[addr] = value;
}

TEST(Cv1800bMailbox, EachCoreHearsItsOwnChannelAndNodeZeroARefusedBootToo)
{
    all(0u, 0u);
    mailbox::open(MAILBOX, 0u);
    mailbox::open(MAILBOX, 1u);
    EXPECT_EQ(g_enabled[0], 0x5u);
    EXPECT_EQ(g_enabled[1], 0x2u);
    r32(MAILBOX + mailbox::RING) = mailbox::bell(1u);
    EXPECT_EQ(mailbox::take(MAILBOX, 0u), 0u);
    EXPECT_EQ(mailbox::take(MAILBOX, 1u), 0x2u);
    // The store of rv64_start.inc.
    r32(AT + KICKOS_LAYOUT_MAILBOX_BASE + KICKOS_CV1800B_MAILBOX_RING) = 1u << KICKOS_CV1800B_MAILBOX_REFUSED;
    EXPECT_EQ(mailbox::take(MAILBOX, 1u), 0u);
    EXPECT_EQ(mailbox::take(MAILBOX, 0u), mailbox::REFUSED);
}

TEST(Cv1800bMailbox, AnOpenDropsWhatRangBeforeItWithItsChannelsShut)
{
    all(0xFFu, 0xFFu);
    mailbox::open(MAILBOX, 1u);
    EXPECT_EQ(mailbox::take(MAILBOX, 1u), 0u);
    EXPECT_EQ(g_raised[0], 0xFFu) << "the other core's are its own to clear";
    EXPECT_EQ(g_enabled[0], 0xFFu);
}

TEST(Cv1800bMailbox, ATakeClearsWhatItReadAndReadsTheStateBack)
{
    all(0x4u, 0x5u);
    EXPECT_EQ(mailbox::take(MAILBOX, 0u), 0x4u);
    EXPECT_EQ(g_seen, (std::vector<std::pair<char, uintptr_t>>{
                          {'r', state_of(0u)}, {'w', clear_of(0u)}, {'r', state_of(0u)}}));
    EXPECT_EQ(g_raised[0], 0u);
    EXPECT_EQ(g_raised[1], 0x4u);
}

TEST(Cv1800bSecondCore, AStartNamesTheEntryBeforeItLeavesTheReset)
{
    all(0u, 0u);
    EXPECT_TRUE(second_core::start(AT, 0x182000000u));
    EXPECT_EQ(g_regs[START_LOW], 0x82000000u);
    EXPECT_EQ(g_regs[START_HIGH], 1u);
    EXPECT_EQ(g_regs[ENABLE], 1u << 13) << "bits 0 to 7 stay set until the chip resets";
    EXPECT_EQ(g_regs[SOFT_CPU_RSTN], 0x60u) << "and no other core's reset";
    EXPECT_EQ(written(), (std::vector<uintptr_t>{START_LOW, START_HIGH, ENABLE, SOFT_CPU_RSTN}));
}

TEST(Cv1800bSecondCore, ACoreTheLoaderStartedIsLeftAlone)
{
    all(0u, 0u);
    g_regs[SOFT_CPU_RSTN] = 0x60u;
    EXPECT_FALSE(second_core::start(AT, 0x82000000u));
    EXPECT_TRUE(written().empty());
}
