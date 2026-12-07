// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// x86_64's software controller: a raise the doorbell carries obeys a mask set after the ring and
// a discard on the line's core, as a raise the latch holds does.

#include "arch/x86/x86_64/soft_irq.h"

#include <gtest/gtest.h>

#include <stdint.h>
#include <vector>

using kickos::x86_64::soft_irq_clear;
using kickos::x86_64::soft_irq_drain;
using kickos::x86_64::soft_irq_latch;

namespace
{
    constexpr int LINES = 32;
    constexpr int LINE = 5;
    constexpr uint32_t BIT = 1u << LINE;

    struct Controller
    {
        uint32_t masked = ~BIT;
        uint32_t latched = 0;
        uint32_t carry = 0;
        std::vector<int> delivered;

        // A peer's raise while the line is unmasked: the ring sets the carry bit.
        void raise_unmasked()
        {
            ASSERT_TRUE(soft_irq_latch(&masked, &latched, BIT));
            carry |= BIT;
        }

        void drain()
        {
            soft_irq_drain(&carry, &masked, &latched, LINES,
                           [this](int line) { delivered.push_back(line); });
        }
    };
}

TEST(SoftIrq, AnUnmaskedCarriedRaiseIsDelivered)
{
    Controller c;
    c.raise_unmasked();
    c.drain();
    ASSERT_EQ(c.delivered.size(), 1u);
    EXPECT_EQ(c.delivered[0], LINE);
    EXPECT_EQ(c.carry, 0u);
}

TEST(SoftIrq, ACarriedRaiseOfALineMaskedSinceTheRingIsLatchedNotDelivered)
{
    Controller c;
    c.raise_unmasked();
    c.masked |= BIT;
    c.drain();
    EXPECT_TRUE(c.delivered.empty()) << "a masked line was dispatched";
    EXPECT_EQ(c.latched, BIT);
    EXPECT_EQ(c.carry, 0u);
}

TEST(SoftIrq, AClearOnTheLineCoreDiscardsACarriedRaise)
{
    Controller c;
    c.raise_unmasked();
    c.masked |= BIT;
    soft_irq_clear(&c.latched, &c.carry, BIT);
    c.masked &= ~BIT;
    c.drain();
    EXPECT_TRUE(c.delivered.empty()) << "a raise from before the clear was dispatched";
    EXPECT_EQ(c.latched, 0u);
}

TEST(SoftIrq, AClearLeavesOtherLinesCarried)
{
    Controller c;
    c.masked = 0;
    c.carry = BIT | (BIT << 1);
    soft_irq_clear(&c.latched, &c.carry, BIT);
    c.drain();
    ASSERT_EQ(c.delivered.size(), 1u);
    EXPECT_EQ(c.delivered[0], LINE + 1);
}

TEST(SoftIrq, AMaskedRaiseIsLatchedAndNotRung)
{
    Controller c;
    c.masked |= BIT;
    EXPECT_FALSE(soft_irq_latch(&c.masked, &c.latched, BIT));
    EXPECT_EQ(c.latched, BIT);
}
