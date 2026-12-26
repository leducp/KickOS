// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A PIO controller (Atmel-11057, 31.5.10, 31.7). PIO_ISR (4Ch) latches whatever PIO_IMR holds and is
// cleared by its read, all 32 pins at once; a level that stands latches again.

#ifndef KICKOS_TESTS_UNIT_PINIRQ_CASES_SAM3X8E_H
#define KICKOS_TESTS_UNIT_PINIRQ_CASES_SAM3X8E_H

#include "../pin_case.h"

#include <kickos/arch/arch.h>

Pin const ONE = {1u * 32u + 25u, 1u * 32u + 25u, 12}; // PB25
Pin const TWO = {1u * 32u + 27u, 1u * 32u + 27u, 12}; // PB27
Pin const FAR = {3u * 32u + 7u, 3u * 32u + 7u, 14};   // PD7

namespace
{
    constexpr uintptr_t PIOA = 0x400E0E00u;
    constexpr uint32_t OTHER = 1u << 3; // somebody's, on a high level

    constexpr uintptr_t PCER0 = 0x400E0610u;
    uint32_t g_clocks = 0u; // of PMC_PCSR0, PIOA's being bit 11

    struct Controller
    {
        uint32_t imr;
        uint32_t modes; // AIMMR
        uint32_t level; // ELSR
        uint32_t rise;  // FRLHSR
        Detector pin[32];
        bool pended; // the interrupt controller's own latch
    };
    Controller g_pio[4];

    uint32_t trigger_of(Controller const& c, uint32_t n)
    {
        uint32_t const bit = 1u << n;
        if ((c.modes & bit) == 0u)
        {
            return KOS_PIN_TRIGGER_BOTH;
        }
        if ((c.level & bit) != 0u)
        {
            if ((c.rise & bit) != 0u)
            {
                return KOS_PIN_TRIGGER_HIGH;
            }
            return KOS_PIN_TRIGGER_LOW;
        }
        if ((c.rise & bit) != 0u)
        {
            return KOS_PIN_TRIGGER_RISE;
        }
        return KOS_PIN_TRIGGER_FALL;
    }

    uint32_t status(Controller const& c)
    {
        uint32_t bits = 0u;
        for (uint32_t n = 0u; n < 32u; n++)
        {
            if (c.pin[n].latched or c.pin[n].stands(trigger_of(c, n)))
            {
                bits |= 1u << n;
            }
        }
        return bits;
    }
}

uint32_t kickos::pinreg::read(uintptr_t at)
{
    Controller& c = g_pio[(at - PIOA) / 0x200u];
    uint32_t const offset = static_cast<uint32_t>(at - PIOA) % 0x200u;
    if (offset == 0x48u)
    {
        return c.imr;
    }
    EXPECT_EQ(offset, 0x4Cu);
    uint32_t const bits = status(c);
    for (Detector& pin : c.pin)
    {
        pin.latched = false;
    }
    return bits;
}

void kickos::pinreg::write(uintptr_t at, uint32_t value)
{
    if (at == PCER0)
    {
        g_clocks |= value;
        return;
    }
    Controller& c = g_pio[(at - PIOA) / 0x200u];
    switch (static_cast<uint32_t>(at - PIOA) % 0x200u)
    {
        case 0x40u: { c.imr |= value; break; }
        case 0x44u: { c.imr &= ~value; break; }
        case 0xB0u: { c.modes |= value; break; }
        case 0xB4u: { c.modes &= ~value; break; }
        case 0xC0u: { c.level &= ~value; break; }
        case 0xC4u: { c.level |= value; break; }
        case 0xD0u: { c.rise &= ~value; break; }
        case 0xD4u: { c.rise |= value; break; }
        default: { ADD_FAILURE() << std::hex << at; }
    }
}

extern "C" bool arch_irq_inject(int line)
{
    g_pio[line - 11].pended = true;
    return true;
}

void model_drive(Pin const& p, bool level)
{
    Controller& c = g_pio[p.pin / 32u];
    if ((g_clocks & (1u << (11u + p.pin / 32u))) == 0u)
    {
        c.pin[p.pin % 32u].level = level; // nothing samples the pin
        return;
    }
    c.pin[p.pin % 32u].drive(level, trigger_of(c, p.pin % 32u));
}

// The interrupt controller's latch goes as its handler is entered.
bool model_line(int parent)
{
    Controller& c = g_pio[parent - 11];
    bool const stands = c.pended or (status(c) & c.imr) != 0u;
    c.pended = false;
    return stands;
}

void model_reset(uint32_t)
{
    g_clocks = 0u;
    for (Controller& c : g_pio)
    {
        c = {};
        c.modes = OTHER;
        c.level = OTHER;
        c.rise = OTHER;
        c.imr = OTHER;
    }
    // What the backend kept of the last test's flags. The clocks go off again after.
    for (Pin const& p : {ONE, TWO, FAR})
    {
        arch_pin_irq_set(p.pin, p.channel, KOS_PIN_TRIGGER_NONE);
    }
    for (Controller& c : g_pio)
    {
        c.pended = false;
    }
    g_clocks = 0u;
}

void model_untouched()
{
    for (Controller const& c : g_pio)
    {
        EXPECT_EQ(c.modes & c.level & c.rise & c.imr & OTHER, OTHER);
    }
}

#endif
