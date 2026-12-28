// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The GPIO blocks of the CV1800B (CV1800B/CV1801B preliminary datasheet, 12.5.3.3 to 12.5.5, Table 3-5).
// GPIO_INTEN 030h makes a bit an interrupt, and drops what it latched where it is 0; GPIO_INTMASK 034h,
// GPIO_INTTYPE_LEVEL 038h, 1 for an edge; GPIO_INT_POLARITY 03Ch, 1 for the rise or the high level;
// GPIO_INTSTATUS 040h, behind the mask; GPIO_PORTA_EOI 04Ch, whose 1s clear the edges. An edge latches
// while it is masked and outlives its mask, which the datasheet does not say and the part was measured to do.

#ifndef KICKOS_TESTS_UNIT_PINIRQ_CASES_CV1800B_H
#define KICKOS_TESTS_UNIT_PINIRQ_CASES_CV1800B_H

#include "../pin_case.h"

#define PIN_BOTH_EDGES 0

Pin const ONE = {14u, 14u, 60};               // XGPIOA[14], of GPIO0
Pin const TWO = {15u, 15u, 60};               // XGPIOA[15]
Pin const FAR = {4u * 32u + 26u, 154u, 70};   // PWR_GPIO[26], of RTCSYS_GPIO

namespace
{
    constexpr uint32_t OTHER = 1u << 3; // somebody's, on the high level, open

    struct Block
    {
        uint32_t enabled;
        uint32_t masked;
        uint32_t edge;
        uint32_t high;
        Detector pin[32];
    };
    Block g_block[5];

    Block& block_of(uintptr_t at)
    {
        uint32_t index = static_cast<uint32_t>((at - 0x03020000u) / 0x1000u);
        if (at >= 0x05021000u and at < 0x05022000u)
        {
            index = 4u;
        }
        EXPECT_LT(index, 5u) << std::hex << at;
        return g_block[index % 5u];
    }

    Block& block_behind(int line)
    {
        if (line == 70)
        {
            return g_block[4];
        }
        EXPECT_TRUE(line >= 60 and line <= 63) << line;
        return g_block[(line - 60) & 3];
    }

    uint32_t trigger_of(Block const& b, uint32_t n)
    {
        bool const high = (b.high & (1u << n)) != 0u;
        if ((b.edge & (1u << n)) != 0u)
        {
            if (high)
            {
                return KOS_PIN_TRIGGER_RISE;
            }
            return KOS_PIN_TRIGGER_FALL;
        }
        if (high)
        {
            return KOS_PIN_TRIGGER_HIGH;
        }
        return KOS_PIN_TRIGGER_LOW;
    }

    uint32_t status(Block const& b)
    {
        uint32_t bits = 0u;
        for (uint32_t n = 0u; n < 32u; n++)
        {
            if (b.pin[n].latched or b.pin[n].stands(trigger_of(b, n)))
            {
                bits |= 1u << n;
            }
        }
        return bits & b.enabled & ~b.masked;
    }

    void drop(Block& b, uint32_t bits)
    {
        for (uint32_t n = 0u; n < 32u; n++)
        {
            b.pin[n].latched = b.pin[n].latched and (bits & (1u << n)) == 0u;
        }
    }
}

uint32_t kickos::pinreg::read(uintptr_t at)
{
    Block const& b = block_of(at);
    switch (at & 0xFFFu)
    {
        case 0x30u: { return b.enabled; }
        case 0x34u: { return b.masked; }
        case 0x38u: { return b.edge; }
        case 0x3Cu: { return b.high; }
        case 0x40u: { return status(b); }
        default: { ADD_FAILURE() << "a read of " << std::hex << at; return 0u; }
    }
}

void kickos::pinreg::write(uintptr_t at, uint32_t value)
{
    Block& b = block_of(at);
    switch (at & 0xFFFu)
    {
        case 0x30u: { b.enabled = value; drop(b, ~value); break; }
        case 0x34u: { b.masked = value; break; }
        case 0x38u: { b.edge = value; break; }
        case 0x3Cu: { b.high = value; break; }
        case 0x4Cu: { drop(b, value); break; }
        default: { ADD_FAILURE() << "a write of " << std::hex << at; }
    }
}

void model_drive(Pin const& p, bool level)
{
    Block& b = g_block[p.pin / 32u];
    uint32_t const n = p.pin % 32u;
    if ((b.enabled & (1u << n)) == 0u)
    {
        b.pin[n].level = level;
        return;
    }
    b.pin[n].drive(level, trigger_of(b, n));
}

bool model_line(int parent)
{
    return status(block_behind(parent)) != 0u;
}

void model_reset(uint32_t)
{
    for (Block& b : g_block)
    {
        b = {};
        b.enabled = OTHER;
        b.high = OTHER;
    }
}

void model_untouched()
{
    for (Block const& b : g_block)
    {
        EXPECT_EQ(b.enabled & b.high & OTHER, OTHER);
        EXPECT_EQ((b.masked | b.edge) & OTHER, 0u);
    }
}

#endif
