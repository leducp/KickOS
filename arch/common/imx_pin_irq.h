// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The pin interrupts of the i.MX GPIO block, which the RT1062 and the 8M Plus share (IMXRT1060RM
// Rev. 3, 12.6.1; IMX8MPRM Rev. 3, 8.3.5.1): two lines a port, pins 0 to 15 and 16 to 31. ISR is "independent
// of the value in IMR" (12.6.1.8.4; 8.3.5.1.8.4), so an interrupt is closed by its mask alone. A chip's
// pin_irq.cc says where its ports are, in kickos::imxpin, and includes this.

#ifndef KICKOS_ARCH_COMMON_IMX_PIN_IRQ_H
#define KICKOS_ARCH_COMMON_IMX_PIN_IRQ_H

#include <kickos/arch/pin_irq.h>
#include <pin_reg.h>

#include <stdint.h>

namespace kickos::imxpin
{
    using kickos::pinreg::change;
    using kickos::pinreg::read;
    using kickos::pinreg::write;

    constexpr uint32_t PORT_PINS = 32u;
    constexpr uint32_t LINE_PINS = 16u;
    constexpr uintptr_t ICR1 = 0x0Cu; // two bits a pin, sixteen pins, then ICR2
    constexpr uintptr_t IMR = 0x14u;
    constexpr uintptr_t ISR = 0x18u;      // a 1 clears
    constexpr uintptr_t EDGE_SEL = 0x1Cu; // 1: both edges, whatever ICR

    // Port n, from 1, has the pins 32n to 32n + 31.
    constexpr uintptr_t base_of(uint32_t channel)
    {
        return PORT1_BASE + (channel / PORT_PINS - 1u) * PORT_STRIDE;
    }

    inline uint32_t bit_of(uint32_t channel)
    {
        return 1u << (channel % PORT_PINS);
    }

    inline uint32_t icr_of(uint32_t trigger)
    {
        switch (trigger)
        {
            case KOS_PIN_TRIGGER_HIGH:
            {
                return 1u;
            }
            case KOS_PIN_TRIGGER_RISE:
            {
                return 2u;
            }
            case KOS_PIN_TRIGGER_FALL:
            {
                return 3u;
            }
            default:
            {
                return 0u; // the low level, and what EDGE_SEL overrides
            }
        }
    }
}

extern "C"
{
    int arch_pin_irq_parent(uint32_t channel)
    {
        return kickos::imxpin::PORT1_LINE
               + static_cast<int>(channel / kickos::imxpin::LINE_PINS - kickos::imxpin::PORT_PINS / kickos::imxpin::LINE_PINS);
    }

    uint32_t arch_pin_irq_fired(int parent, uint32_t* first)
    {
        using namespace kickos::imxpin;
        uint32_t const half = static_cast<uint32_t>(parent - PORT1_LINE);
        *first = PORT_PINS + half * LINE_PINS;
        uintptr_t const base = base_of(*first);
        return ((read(base + ISR) & read(base + IMR)) >> (*first % PORT_PINS)) & 0xFFFFu;
    }

    void arch_pin_irq_set(uint32_t, uint32_t channel, uint32_t trigger)
    {
        using namespace kickos::imxpin;
        uintptr_t const base = base_of(channel);
        uint32_t const bit = bit_of(channel);
        uint32_t const place = channel % LINE_PINS * 2u;
        uint32_t both = 0u;
        if (trigger == KOS_PIN_TRIGGER_BOTH)
        {
            both = bit;
        }
        change(base + IMR, bit, 0u);
        change(base + EDGE_SEL, bit, both);
        change(base + ICR1 + channel % PORT_PINS / LINE_PINS * 4u, 3u << place, icr_of(trigger) << place);
        write(base + ISR, bit);
    }

    void arch_pin_irq_open(uint32_t channel, uint32_t)
    {
        using namespace kickos::imxpin;
        kickos::pinreg::settle();
        change(base_of(channel) + IMR, bit_of(channel), bit_of(channel));
    }

    void arch_pin_irq_close(uint32_t channel, uint32_t)
    {
        using namespace kickos::imxpin;
        change(base_of(channel) + IMR, bit_of(channel), 0u);
    }

    void arch_pin_irq_clear(uint32_t channel, uint32_t)
    {
        using namespace kickos::imxpin;
        write(base_of(channel) + ISR, bit_of(channel));
    }

    bool arch_pin_irq_take(uint32_t channel, uint32_t)
    {
        using namespace kickos::imxpin;
        uintptr_t const base = base_of(channel);
        uint32_t const bit = bit_of(channel);
        if ((read(base + ISR) & read(base + IMR) & bit) == 0u)
        {
            return false;
        }
        change(base + IMR, bit, 0u);
        write(base + ISR, bit);
        return true;
    }
}

#endif
