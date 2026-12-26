// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// GPIO_PINn_REG: INT_TYPE in 9:7 and INT_ENA in 17:13. A 1 to its W1TC clears a bit of GPIO_STATUS, and each
// CPU's interrupt register is the status its enable lets through. Whether the status latches while
// INT_ENA is 0 is the chip's: latches().

#ifndef KICKOS_TESTS_UNIT_PINIRQ_CASES_ESP_H
#define KICKOS_TESTS_UNIT_PINIRQ_CASES_ESP_H

#include "../pin_case.h"

namespace
{
    constexpr uint32_t KEPT = 0x404u; // the open drain and the wake-up, which are not the trigger's
    uint32_t g_reg[PINS];
    Detector g_pin[PINS];

    uint32_t trigger_of(uint32_t n)
    {
        constexpr uint32_t OF[8] = {0u, 1u, 2u, 3u, KOS_PIN_TRIGGER_LOW, KOS_PIN_TRIGGER_HIGH, 0u, 0u};
        return OF[(g_reg[n] >> 7) & 7u];
    }

    bool latches(uint32_t n)
    {
        return latches_disabled() or (g_reg[n] & cpu_enable()) != 0u;
    }

    uint32_t interrupts(uint32_t bank)
    {
        uint32_t bits = 0u;
        for (uint32_t n = 0u; n < 32u and bank * 32u + n < PINS; n++)
        {
            uint32_t const pin = bank * 32u + n;
            g_pin[pin].latched = g_pin[pin].latched or (latches(pin) and g_pin[pin].stands(trigger_of(pin)));
            if (g_pin[pin].latched and (g_reg[pin] & cpu_enable()) != 0u)
            {
                bits |= 1u << n;
            }
        }
        return bits;
    }
}

uint32_t kickos::pinreg::read(uintptr_t at)
{
    if (at >= GPIO + PIN0 and at < GPIO + PIN0 + PINS * 4u)
    {
        return g_reg[(at - GPIO - PIN0) / 4u];
    }
    for (uint32_t bank = 0u; bank * 32u < PINS; bank++)
    {
        if (at == GPIO + cpu_int(bank))
        {
            return interrupts(bank);
        }
    }
    ADD_FAILURE() << std::hex << at;
    return 0u;
}

void kickos::pinreg::write(uintptr_t at, uint32_t value)
{
    if (at >= GPIO + PIN0 and at < GPIO + PIN0 + PINS * 4u)
    {
        g_reg[(at - GPIO - PIN0) / 4u] = value;
        return;
    }
    for (uint32_t bank = 0u; bank * 32u < PINS; bank++)
    {
        if (at == GPIO + W1TC + bank * 0xCu)
        {
            for (uint32_t n = 0u; n < 32u and bank * 32u + n < PINS; n++)
            {
                Detector& pin = g_pin[bank * 32u + n];
                pin.latched = pin.latched and (value & (1u << n)) == 0u;
            }
            return;
        }
    }
    ADD_FAILURE() << std::hex << at;
}

void model_drive(Pin const& p, bool level)
{
    (void)interrupts(p.pin / 32u);
    uint32_t trigger = KOS_PIN_TRIGGER_NONE;
    if (latches(p.pin))
    {
        trigger = trigger_of(p.pin);
    }
    g_pin[p.pin].drive(level, trigger);
}

bool model_line(int)
{
    bool stands = false;
    for (uint32_t bank = 0u; bank * 32u < PINS; bank++)
    {
        stands = stands or interrupts(bank) != 0u;
    }
    return stands;
}

void model_reset(uint32_t variant)
{
    posture(variant);
    for (uint32_t n = 0u; n < PINS; n++)
    {
        g_reg[n] = KEPT;
        g_pin[n] = {};
    }
}

void model_untouched()
{
    for (uint32_t n = 0u; n < PINS; n++)
    {
        EXPECT_EQ(g_reg[n] & ~((7u << 7) | (0x1Fu << 13)), KEPT) << n;
    }
}

#endif
