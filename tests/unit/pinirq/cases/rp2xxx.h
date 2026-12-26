// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// IO_BANK0's interrupts: INTR, then the enables, the forces and the status of each core, one nibble a
// pin of the low level, the high level, the fall and the rise. INTR's edges latch whatever the enables
// hold, and a 1 clears them (RP-008371-DS-1, 2.19.3, 2.19.6.1; RP-008373-DS-2, 9.5, 9.11.1).

#ifndef KICKOS_TESTS_UNIT_PINIRQ_CASES_RP2XXX_H
#define KICKOS_TESTS_UNIT_PINIRQ_CASES_RP2XXX_H

#include "../pin_case.h"

#define MODEL_VARIANTS 2

namespace
{
    constexpr uint32_t REGS = (KICKOS_CHIP_PIN_COUNT + 7u) / 8u;
    constexpr uint32_t PIN0 = 0xAu;    // somebody's pin 0, on the rise and the high level
    uint32_t g_edges[REGS];            // the latched edges, in INTR's places
    uint32_t g_enable[REGS];           // of the core that runs the test
    bool g_level[KICKOS_CHIP_PIN_COUNT];
    uint32_t g_core = 0u;

    uint32_t raw(uint32_t index)
    {
        uint32_t bits = g_edges[index];
        for (uint32_t pin = 0u; pin < 8u and index * 8u + pin < KICKOS_CHIP_PIN_COUNT; pin++)
        {
            uint32_t now = 1u;
            if (g_level[index * 8u + pin])
            {
                now = 2u;
            }
            bits |= now << (pin * 4u);
        }
        return bits;
    }

    // Which register of the block at `first` is `at`, or REGS.
    uint32_t index_in(uintptr_t at, uintptr_t first)
    {
        if (at < first or at >= first + REGS * 4u)
        {
            return REGS;
        }
        return static_cast<uint32_t>(at - first) / 4u;
    }
}

uint32_t kickos::pinreg::read(uintptr_t at)
{
    if (at == 0xD0000000u)
    {
        return g_core;
    }
    uint32_t const enable = index_in(at, IO_BANK0 + INTE0 + g_core * CORE_STRIDE);
    if (enable < REGS)
    {
        return g_enable[enable];
    }
    uint32_t const status = index_in(at, IO_BANK0 + INTS0 + g_core * CORE_STRIDE);
    if (status < REGS)
    {
        return raw(status) & g_enable[status];
    }
    ADD_FAILURE() << std::hex << at << " is no register this core reads";
    return 0u;
}

void kickos::pinreg::write(uintptr_t at, uint32_t value)
{
    uint32_t const enable = index_in(at, IO_BANK0 + INTE0 + g_core * CORE_STRIDE);
    if (enable < REGS)
    {
        g_enable[enable] = value;
        return;
    }
    uint32_t const latch = index_in(at, IO_BANK0 + INTR0);
    ASSERT_LT(latch, REGS) << std::hex << at << " is no register this core writes";
    g_edges[latch] &= ~(value & 0xCCCCCCCCu);
}

void model_drive(Pin const& p, bool level)
{
    if (g_level[p.pin] != level)
    {
        uint32_t edge = 4u;
        if (level)
        {
            edge = 8u;
        }
        g_edges[p.pin / 8u] |= edge << (p.pin % 8u * 4u);
    }
    g_level[p.pin] = level;
}

bool model_line(int)
{
    for (uint32_t index = 0u; index < REGS; index++)
    {
        if ((raw(index) & g_enable[index]) != 0u)
        {
            return true;
        }
    }
    return false;
}

void model_reset(uint32_t variant)
{
    for (uint32_t index = 0u; index < REGS; index++)
    {
        g_edges[index] = 0u;
        g_enable[index] = 0u;
    }
    g_edges[0] = 4u; // a fall pin 0 does not wait for
    g_enable[0] = PIN0;
    for (bool& level : g_level)
    {
        level = false;
    }
    g_core = variant; // each core's kernel
}

void model_untouched()
{
    EXPECT_EQ(g_enable[0] & 0xFu, PIN0);
    EXPECT_EQ(g_edges[0] & 0xFu, 4u);
}

#endif
