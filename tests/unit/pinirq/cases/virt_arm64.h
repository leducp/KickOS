// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The PL061: GPIOIS 404h, GPIOIBE 408h, GPIOIEV 40Ch, GPIOIE 410h, GPIORIS 414h, GPIOMIS 418h and
// GPIOIC 41Ch, whose effect a level outlives. As the emulator has them.

#ifndef KICKOS_TESTS_UNIT_PINIRQ_CASES_VIRT_ARM64_H
#define KICKOS_TESTS_UNIT_PINIRQ_CASES_VIRT_ARM64_H

#include "../pin_case.h"

#include <map>

Pin const ONE = {2u, 2u, 39};
Pin const TWO = {5u, 5u, 39};
Pin const FAR = {7u, 7u, 39};

namespace
{
    constexpr uintptr_t PORT = 0x09030000u;
    std::map<uint32_t, uint32_t> g_regs;
    Detector g_pin[8];

    uint32_t trigger_of(uint32_t n)
    {
        uint32_t const bit = 1u << n;
        bool const event = (g_regs[0x40Cu] & bit) != 0u;
        if ((g_regs[0x404u] & bit) != 0u)
        {
            if (event)
            {
                return KOS_PIN_TRIGGER_HIGH;
            }
            return KOS_PIN_TRIGGER_LOW;
        }
        if ((g_regs[0x408u] & bit) != 0u)
        {
            return KOS_PIN_TRIGGER_BOTH;
        }
        if (event)
        {
            return KOS_PIN_TRIGGER_RISE;
        }
        return KOS_PIN_TRIGGER_FALL;
    }

    uint32_t raw()
    {
        uint32_t bits = 0u;
        for (uint32_t n = 0u; n < 8u; n++)
        {
            if (g_pin[n].latched or g_pin[n].stands(trigger_of(n)))
            {
                bits |= 1u << n;
            }
        }
        return bits;
    }
}

uint32_t kickos::pinreg::read(uintptr_t at)
{
    uint32_t const offset = static_cast<uint32_t>(at - PORT);
    if (offset == 0x418u)
    {
        return raw() & g_regs[0x410u];
    }
    EXPECT_TRUE(offset >= 0x404u and offset <= 0x410u) << std::hex << offset;
    return g_regs[offset];
}

void kickos::pinreg::write(uintptr_t at, uint32_t value)
{
    uint32_t const offset = static_cast<uint32_t>(at - PORT);
    if (offset == 0x41Cu)
    {
        for (uint32_t n = 0u; n < 8u; n++)
        {
            g_pin[n].latched = g_pin[n].latched and (value & (1u << n)) == 0u;
        }
        return;
    }
    EXPECT_TRUE(offset >= 0x404u and offset <= 0x410u) << std::hex << offset;
    g_regs[offset] = value;
}

void model_drive(Pin const& p, bool level)
{
    g_pin[p.pin].drive(level, trigger_of(p.pin));
}

bool model_line(int)
{
    return (raw() & g_regs[0x410u]) != 0u;
}

// Pin 0 is somebody else's, on a high level.
void model_reset(uint32_t)
{
    g_regs = {{0x404u, 1u}, {0x408u, 1u}, {0x40Cu, 1u}, {0x410u, 1u}};
    for (Detector& pin : g_pin)
    {
        pin = {};
    }
}

void model_untouched()
{
    for (uint32_t const offset : {0x404u, 0x408u, 0x40Cu, 0x410u})
    {
        EXPECT_EQ(g_regs[offset] & 1u, 1u) << std::hex << offset;
    }
}

#endif
