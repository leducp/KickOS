// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The pin interrupts of the ESP32 and the ESP32-C6 (ESP32 TRM v5.8, Registers 6.16 to 6.30; ESP32-C6 TRM
// v1.2, Registers 7.9 to 7.13): one interrupt for all the pins of a core, and in each GPIO_PINn_REG what
// raises it and the cores it goes to. Where GPIO_STATUS latches whatever those enables hold
// (LATCHES_DISABLED), an interrupt is closed by its enable alone. Elsewhere a closed edge stays enabled:
// the first one interrupts once more and disables its pin, its status left standing for the open. A
// chip's pin_irq.cc defines what is its own in kickos::esppin and includes this.

#ifndef KICKOS_ARCH_COMMON_ESP_PIN_IRQ_H
#define KICKOS_ARCH_COMMON_ESP_PIN_IRQ_H

#include <kickos/arch/pin_irq.h>
#include <pin_reg.h>

#include <stdint.h>

namespace kickos::esppin
{
    using kickos::pinreg::change;
    using kickos::pinreg::read;
    using kickos::pinreg::write;

    constexpr uint32_t BANK_PINS = 32u;
    constexpr uint32_t TYPE_SHIFT = 7u; // INT_TYPE, 9:7
    constexpr uint32_t TYPE_MASK = 7u << TYPE_SHIFT;
    constexpr uint32_t ENABLES = 0x1Fu << 13; // INT_ENA, 17:13

    inline uint32_t bit_of(uint32_t channel)
    {
        return 1u << (channel % BANK_PINS);
    }

    inline uint32_t type_of(uint32_t trigger)
    {
        if (trigger == KOS_PIN_TRIGGER_LOW)
        {
            return 4u;
        }
        if (trigger == KOS_PIN_TRIGGER_HIGH)
        {
            return 5u;
        }
        return trigger; // 1, 2 and 3 are the rise, the fall and either
    }

    // INT_ENA of a pin whose interrupt is closed, set to `trigger`.
    inline uint32_t closed(uint32_t trigger)
    {
        if (LATCHES_DISABLED or trigger == KOS_PIN_TRIGGER_NONE or trigger > KOS_PIN_TRIGGER_BOTH)
        {
            return 0u;
        }
        return enable();
    }
}

extern "C"
{
    int arch_pin_irq_parent(uint32_t)
    {
        return kickos::esppin::LINE;
    }

    // Where the pins are two banks, one a pass: the other's interrupt stands and comes next.
    uint32_t arch_pin_irq_fired(int, uint32_t* first)
    {
        using namespace kickos::esppin;
        for (uint32_t bank = 0u; bank < BANKS; bank++)
        {
            uint32_t const fired = read(cpu_int_of(bank));
            if (fired != 0u)
            {
                *first = bank * BANK_PINS;
                return fired;
            }
        }
        *first = 0;
        return 0u;
    }

    void arch_pin_irq_set(uint32_t, uint32_t channel, uint32_t trigger)
    {
        using namespace kickos::esppin;
        change(pin_of(channel), ENABLES | TYPE_MASK, 0u);
        change(pin_of(channel), TYPE_MASK, type_of(trigger) << TYPE_SHIFT);
        arch_pin_irq_clear(channel, trigger);
    }

    void arch_pin_irq_open(uint32_t channel, uint32_t)
    {
        using namespace kickos::esppin;
        kickos::pinreg::settle();
        change(pin_of(channel), ENABLES, enable());
    }

    void arch_pin_irq_close(uint32_t channel, uint32_t)
    {
        using namespace kickos::esppin;
        // Another core may have dropped the edge since the first level's look: a pin disabled with
        // nothing latched would lose the next one.
        if ((read(cpu_int_of(channel / BANK_PINS)) & bit_of(channel)) != 0u)
        {
            change(pin_of(channel), ENABLES, 0u);
        }
    }

    void arch_pin_irq_clear(uint32_t channel, uint32_t trigger)
    {
        using namespace kickos::esppin;
        write(status_clear_of(channel / BANK_PINS), bit_of(channel));
        if (closed(trigger) != 0u)
        {
            change(pin_of(channel), ENABLES, closed(trigger));
        }
    }

    bool arch_pin_irq_take(uint32_t channel, uint32_t trigger)
    {
        using namespace kickos::esppin;
        if ((read(cpu_int_of(channel / BANK_PINS)) & bit_of(channel)) == 0u)
        {
            return false;
        }
        change(pin_of(channel), ENABLES, closed(trigger));
        write(status_clear_of(channel / BANK_PINS), bit_of(channel));
        return true;
    }
}

#endif
