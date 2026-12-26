// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The pin interrupts of the RP2040 and the RP2350: one line of IO_BANK0 to each core, and four bits a
// pin in each register, eight pins a register (RP-008371-DS-1, 2.19.3, 2.19.6.1; RP-008373-DS-2, 9.5,
// 9.11.1). INTR stores the edges and the enables are other registers, one set for each destination (2.19.3;
// 9.5), so an interrupt is closed by its enables alone.
// Each core's kernel uses its own core's enables.

#include <kickos/arch/pin_irq.h>
#include <pin_reg.h>

#include <kickos/chip_limits.h>
#include <kickos/chip_mmap.h>

#include "family_map.h"
#include "irq.h"
#include "regs/io_bank0.h"

namespace
{
    namespace io = kickos::rp2xxx::reg::io_bank0;
    using kickos::pinreg::change;
    using kickos::pinreg::read;
    using kickos::pinreg::write;

    constexpr uint32_t PINS_PER_REG = 8u;
    constexpr uint32_t PIN_BITS = 4u;
    constexpr uint32_t LEVEL_LOW = 1u;
    constexpr uint32_t LEVEL_HIGH = 2u;
    constexpr uint32_t EDGE_LOW = 4u;
    constexpr uint32_t EDGE_HIGH = 8u;
    constexpr uint32_t REGS = (KICKOS_CHIP_PIN_COUNT + PINS_PER_REG - 1u) / PINS_PER_REG;

    uintptr_t enable_of(uint32_t index)
    {
        return io::INTE0 + read(io::CORE_NUMBER) * io::INT_CORE_STRIDE + index * 4u;
    }

    uintptr_t status_of(uint32_t index)
    {
        return io::INTS0 + read(io::CORE_NUMBER) * io::INT_CORE_STRIDE + index * 4u;
    }

    uint32_t place_of(uint32_t channel)
    {
        return channel % PINS_PER_REG * PIN_BITS;
    }

    uint32_t events_of(uint32_t trigger)
    {
        uint32_t events = 0u;
        if ((trigger & KOS_PIN_TRIGGER_RISE) != 0u)
        {
            events |= EDGE_HIGH;
        }
        if ((trigger & KOS_PIN_TRIGGER_FALL) != 0u)
        {
            events |= EDGE_LOW;
        }
        if ((trigger & KOS_PIN_TRIGGER_HIGH) != 0u)
        {
            events |= LEVEL_HIGH;
        }
        if ((trigger & KOS_PIN_TRIGGER_LOW) != 0u)
        {
            events |= LEVEL_LOW;
        }
        return events;
    }
}

extern "C"
{
    int arch_pin_irq_parent(uint32_t)
    {
        return kickos::rp2xxx::irq::IO_BANK0_IRQ;
    }

    // Up to 48 pins, and one result of 32: the lowest pins that fired, the others standing for the
    // interrupt that follows.
    uint32_t arch_pin_irq_fired(int, uint32_t* first)
    {
        *first = 0;
        uint32_t fired = 0u;
        for (uint32_t index = 0u; index < REGS; index++)
        {
            uint32_t const status = read(status_of(index));
            if (status == 0u)
            {
                continue;
            }
            uint32_t const base = index * PINS_PER_REG;
            if (fired == 0u)
            {
                *first = base;
            }
            if (base - *first >= 32u)
            {
                break;
            }
            for (uint32_t pin = 0u; pin < PINS_PER_REG; pin++)
            {
                if (((status >> (pin * PIN_BITS)) & 0xFu) != 0u)
                {
                    fired |= 1u << (base - *first + pin);
                }
            }
        }
        return fired;
    }

    void arch_pin_irq_set(uint32_t, uint32_t channel, uint32_t)
    {
        arch_pin_irq_close(channel, KOS_PIN_TRIGGER_NONE);
        arch_pin_irq_clear(channel, KOS_PIN_TRIGGER_NONE);
    }

    void arch_pin_irq_open(uint32_t channel, uint32_t trigger)
    {
        change(enable_of(channel / PINS_PER_REG), 0xFu << place_of(channel), events_of(trigger) << place_of(channel));
    }

    void arch_pin_irq_close(uint32_t channel, uint32_t)
    {
        change(enable_of(channel / PINS_PER_REG), 0xFu << place_of(channel), 0u);
    }

    void arch_pin_irq_clear(uint32_t channel, uint32_t)
    {
        write(io::INTR0 + channel / PINS_PER_REG * 4u, (EDGE_LOW | EDGE_HIGH) << place_of(channel));
    }

    bool arch_pin_irq_take(uint32_t channel, uint32_t)
    {
        if (((read(status_of(channel / PINS_PER_REG)) >> place_of(channel)) & 0xFu) == 0u)
        {
            return false;
        }
        arch_pin_irq_close(channel, KOS_PIN_TRIGGER_NONE);
        arch_pin_irq_clear(channel, KOS_PIN_TRIGGER_NONE);
        return true;
    }
}
