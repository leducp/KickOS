// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// PORTx_PCRn and PORTx_ISFR (K64P144M120SF5RM Rev. 5, 11.5.1, 11.5.4): IRQC in 19:16, ISF in 24. With
// IRQC 0 the flag is disabled; 1 to 3 set it and ask for a DMA transfer, 8 to 12 set it and interrupt.

#ifndef KICKOS_TESTS_UNIT_PINIRQ_CASES_MK64F_H
#define KICKOS_TESTS_UNIT_PINIRQ_CASES_MK64F_H

#include "../pin_case.h"

Pin const ONE = {2u * 32u + 2u, 2u * 32u + 2u, 61};   // PTC2
Pin const TWO = {2u * 32u + 3u, 2u * 32u + 3u, 61};   // PTC3
Pin const FAR = {1u * 32u + 21u, 1u * 32u + 21u, 60}; // PTB21

namespace
{
    constexpr uintptr_t PORTA = 0x40049000u;
    constexpr uint32_t PAD = 0x143u; // MUX as a GPIO, drive, pull up
    constexpr uintptr_t SCGC5 = 0x40048038u; // SIM, the ports' clocks in 13:9 (12.2.12)
    uint32_t g_clocks;
    uint32_t g_pcr[160];
    Detector g_pin[160];

    uint32_t irqc_of(uint32_t id)
    {
        return (g_pcr[id] >> 16) & 15u;
    }

    uint32_t trigger_of(uint32_t id)
    {
        constexpr uint32_t OF[16] = {0u, 1u, 2u, 3u, 0u, 0u, 0u, 0u, 8u, 1u, 2u, 3u, 4u, 0u, 0u, 0u};
        return OF[irqc_of(id)];
    }

    bool flag(uint32_t id)
    {
        return irqc_of(id) != 0u and (g_pin[id].latched or g_pin[id].stands(trigger_of(id)));
    }
}

uint32_t kickos::pinreg::read(uintptr_t at)
{
    if (at == SCGC5)
    {
        return g_clocks;
    }
    EXPECT_NE(g_clocks & (1u << (9u + (at - PORTA) / 0x1000u)), 0u) << "a port with no clock faults";
    uint32_t const port = static_cast<uint32_t>(at - PORTA) / 0x1000u;
    uint32_t const offset = static_cast<uint32_t>(at - PORTA) % 0x1000u;
    uint32_t bits = 0u;
    if (offset == 0xA0u)
    {
        for (uint32_t n = 0u; n < 32u; n++)
        {
            if (flag(port * 32u + n))
            {
                bits |= 1u << n;
            }
        }
        return bits;
    }
    EXPECT_LT(offset, 0x80u);
    uint32_t const id = port * 32u + offset / 4u;
    if (flag(id))
    {
        bits = 1u << 24;
    }
    return g_pcr[id] | bits;
}

void kickos::pinreg::write(uintptr_t at, uint32_t value)
{
    if (at == SCGC5)
    {
        g_clocks = value;
        return;
    }
    EXPECT_NE(g_clocks & (1u << (9u + (at - PORTA) / 0x1000u)), 0u) << "a port with no clock faults";
    uint32_t const offset = static_cast<uint32_t>(at - PORTA) % 0x1000u;
    ASSERT_LT(offset, 0x80u);
    uint32_t const id = static_cast<uint32_t>(at - PORTA) / 0x1000u * 32u + offset / 4u;
    if ((value & (1u << 24)) != 0u)
    {
        g_pin[id].latched = false;
    }
    g_pcr[id] = value & ~(1u << 24);
}

void model_drive(Pin const& p, bool level)
{
    g_pin[p.pin].drive(level, trigger_of(p.pin));
}

bool model_line(int parent)
{
    for (uint32_t n = 0u; n < 32u; n++)
    {
        uint32_t const id = static_cast<uint32_t>(parent - 59) * 32u + n;
        if (flag(id) and irqc_of(id) >= 8u)
        {
            return true;
        }
    }
    return false;
}

void model_reset(uint32_t)
{
    g_clocks = 1u;
    for (uint32_t id = 0u; id < 160u; id++)
    {
        g_pcr[id] = PAD;
        g_pin[id] = {};
    }
}

void model_untouched()
{
    EXPECT_EQ(g_clocks & 1u, 1u);
    for (uint32_t id = 0u; id < 160u; id++)
    {
        EXPECT_EQ(g_pcr[id] & ~(15u << 16), PAD) << id;
    }
}

#endif
