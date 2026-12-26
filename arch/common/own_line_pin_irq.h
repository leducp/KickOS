// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The pin interrupts of a chip whose every channel has a controller line of its own. The controller latches
// an edge while the line is masked, so a channel is closed by masking it. The controller drops its
// latch as it hands an edge over, so what the first level looks at is whether the channel is open. A
// chip's pin_irq.cc defines, in kickos::ownline, LINE0, the line of channel 0, and point(), which
// aims a masked channel at a pin and a trigger, and includes this.

#ifndef KICKOS_ARCH_COMMON_OWN_LINE_PIN_IRQ_H
#define KICKOS_ARCH_COMMON_OWN_LINE_PIN_IRQ_H

#include <kickos/arch/arch.h>
#include <kickos/arch/pin_irq.h>

#include <stdint.h>

namespace kickos::ownline
{
    // Bit n: channel n is open.
    uint32_t g_open = 0;

    inline int line_of(uint32_t channel)
    {
        return LINE0 + static_cast<int>(channel);
    }
}

extern "C"
{
    int arch_pin_irq_parent(uint32_t channel)
    {
        return kickos::ownline::line_of(channel);
    }

    uint32_t arch_pin_irq_fired(int parent, uint32_t* first)
    {
        *first = static_cast<uint32_t>(parent - kickos::ownline::LINE0);
        return (kickos::ownline::g_open >> *first) & 1u;
    }

    void arch_pin_irq_set(uint32_t pin, uint32_t channel, uint32_t trigger)
    {
        arch_pin_irq_close(channel, trigger);
        kickos::ownline::point(pin, channel, trigger);
        arch_pin_irq_clear(channel, KOS_PIN_TRIGGER_NONE);
    }

    void arch_pin_irq_open(uint32_t channel, uint32_t)
    {
        kickos::ownline::g_open = kickos::ownline::g_open | (1u << channel);
        arch_irq_unmask(kickos::ownline::line_of(channel));
    }

    void arch_pin_irq_close(uint32_t channel, uint32_t)
    {
        kickos::ownline::g_open = kickos::ownline::g_open & ~(1u << channel);
        arch_irq_mask(kickos::ownline::line_of(channel));
    }

    void arch_pin_irq_clear(uint32_t channel, uint32_t)
    {
        arch_irq_clear_pending(kickos::ownline::line_of(channel));
    }

    bool arch_pin_irq_take(uint32_t channel, uint32_t trigger)
    {
        if ((kickos::ownline::g_open & (1u << channel)) == 0u)
        {
            return false;
        }
        arch_pin_irq_close(channel, trigger);
        return true;
    }
}

#endif
