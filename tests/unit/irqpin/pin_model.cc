// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include "pin_model.h"

#include <kickos/arch/pin_irq.h>
#include <kickos/arch/arch.h>

#include "kfixture.h"

#include <stdio.h>
#include <stdlib.h>

namespace pinmodel
{
    Channel g_channel[CHANNELS];
    void (*g_after_fired)() = nullptr;
    bool g_keeps_by_interrupting = false;
    bool g_closed = false;

    namespace
    {
        bool stands(Channel const& c)
        {
            return (c.trigger == KOS_PIN_TRIGGER_HIGH and c.level) or (c.trigger == KOS_PIN_TRIGGER_LOW and not c.level);
        }

        void require(bool holds, char const* what)
        {
            if (not holds)
            {
                printf("FIXTURE FAIL: %s\n", what);
                exit(1);
            }
        }

        bool interrupts(Channel const& c)
        {
            return c.latched and (c.open or (g_keeps_by_interrupting and not c.kept and not stands(c)));
        }

        // Every write of a channel is under the kernel lock.
        Channel& locked(uint32_t channel)
        {
            require(kickos::testfix::irq_depth() > 0u, "a channel written with interrupts on");
#if KICKOS_KERNEL_CORES > 1
            require(kickos::testfix::klock_held(), "a channel written outside the kernel lock");
#endif
            return g_channel[channel];
        }
    }

    void reset()
    {
        for (Channel& c : g_channel)
        {
            c = {};
        }
        g_after_fired = nullptr;
        g_keeps_by_interrupting = false;
        g_closed = false;
    }

    void drive(uint32_t channel, bool level)
    {
        Channel& c = g_channel[channel];
        uint32_t edge = KOS_PIN_TRIGGER_FALL;
        if (level)
        {
            edge = KOS_PIN_TRIGGER_RISE;
        }
        if (level != c.level and (c.trigger & edge) != 0u)
        {
            c.latched = true;
        }
        c.level = level;
        c.latched = c.latched or stands(c);
    }

    bool raised()
    {
        uint32_t first = 0;
        void (*const hook)() = g_after_fired;
        g_after_fired = nullptr;
        bool const is = arch_pin_irq_fired(PARENT, &first) != 0;
        g_after_fired = hook;
        return is;
    }
}

using namespace pinmodel;

extern "C"
{
    int arch_pin_irq_parent(uint32_t)
    {
        if (g_closed)
        {
            return -KOS_EPERM;
        }
        return PARENT;
    }

    uint32_t arch_pin_irq_fired(int parent, uint32_t* first)
    {
        require(parent == PARENT, "no line of the pins");
        *first = 0;
        uint32_t fired = 0;
        for (uint32_t i = 0; i < CHANNELS; i++)
        {
            if (interrupts(g_channel[i]))
            {
                fired |= 1u << i;
            }
        }
        void (*const hook)() = g_after_fired;
        g_after_fired = nullptr;
        if (hook != nullptr)
        {
            hook();
        }
        return fired;
    }

    void arch_pin_irq_set(uint32_t pin, uint32_t channel, uint32_t trigger)
    {
        Channel& c = locked(channel);
        c.pin = pin;
        c.trigger = trigger;
        c.open = false;
        c.latched = stands(c);
        c.kept = false;
    }

    void arch_pin_irq_open(uint32_t channel, uint32_t trigger)
    {
        require(trigger == g_channel[channel].trigger, "opened for a trigger the channel is not set to");
        locked(channel).open = true;
    }

    void arch_pin_irq_close(uint32_t channel, uint32_t)
    {
        Channel& c = locked(channel);
        c.open = false;
        c.kept = c.latched;
    }

    void arch_pin_irq_clear(uint32_t channel, uint32_t trigger)
    {
        Channel& c = locked(channel);
        require(trigger == c.trigger, "cleared for a trigger the channel is not set to");
        c.latched = stands(c);
        c.kept = false;
    }

    bool arch_pin_irq_take(uint32_t channel, uint32_t trigger)
    {
        Channel& c = locked(channel);
        require(trigger == c.trigger or trigger == KOS_PIN_TRIGGER_NONE, "taken for a trigger the channel is not set to");
        if (not interrupts(c))
        {
            return false;
        }
        c.open = false;
        c.latched = stands(c);
        c.kept = false;
        return true;
    }
}
