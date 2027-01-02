// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The interrupt lines of the pins, numbered past the interrupt controller's: line KICKOS_MAX_IRQ + n is
// pin n's. They have no entry in the dispatch table. The kernel takes the controller lines their
// interrupts arrive on, and irq_pin_isr turns each into the pins that fired. Everything here runs
// under IrqLock, the kernel lock above one core, so a binding is never read once its line is
// released, and no pin line needs the grace period of a controller's.

#include <kickos/chip_limits.h>

#ifdef KICKOS_PIN_INTERRUPTS

#include <kickos/arch/pin_irq.h>
#include <kickos/instance.h>
#include <kickos/irq.h>
#include <kickos/irqlock.h>
#include <kickos/notify.h>
#include <kickos/task.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>

namespace kickos
{
    namespace
    {
        // Clearing the latch of a level drops nothing, and an edge's drops the edge.
        constexpr uint32_t LEVELS = KOS_PIN_TRIGGER_HIGH | KOS_PIN_TRIGGER_LOW;

        static_assert(KICKOS_MAX_IRQ + KICKOS_CHIP_PIN_COUNT < 0xFFFF, "the system table holds a line in 16 bits");
        static_assert(KICKOS_IRQ_BINDING_CEILING < 255, "Kernel::pin_binding holds a slot plus one in a byte");

        // Pin `pin`'s channel, or -1 for one that raises no interrupt.
        int channel_of(uint32_t pin)
        {
#ifdef KICKOS_PIN_CHANNEL_ROWS
            struct Row
            {
                uint8_t pin;
                uint8_t channel;
                uint8_t selection;
            };
            static constexpr Row ROWS[] = {KICKOS_PIN_CHANNEL_ROWS};
            for (Row const& row : ROWS)
            {
                if (row.pin == pin)
                {
                    return row.channel;
                }
            }
            return -1;
#else
            return static_cast<int>(KICKOS_PIN_CHANNEL(pin));
#endif
        }

        uint32_t pin_of(int line)
        {
            return static_cast<uint32_t>(line - KICKOS_MAX_IRQ);
        }

        // The binding of channel `channel`, or null.
        IrqBinding* binding_of(uint32_t channel)
        {
            uint8_t const seat = kernel().pin_binding[channel];
            if (seat == 0u)
            {
                return nullptr;
            }
            return kernel().irq_bindings.slot(seat - 1);
        }

        // Whether the holder waits for `b`'s next event: its channel is open where it has a trigger.
        bool armed(IrqBinding const* b)
        {
            return b->notify != nullptr and not b->needs_rearm and not b->fired;
        }

        void set(IrqBinding* b, uint32_t trigger)
        {
            uint32_t const pin = pin_of(b->line);
            uint32_t const channel = static_cast<uint32_t>(channel_of(pin));
            arch_pin_irq_set(pin, channel, trigger);
            b->trigger = static_cast<uint8_t>(trigger);
            if (trigger != KOS_PIN_TRIGGER_NONE and armed(b))
            {
                arch_pin_irq_open(channel, trigger);
            }
        }

        // One channel irq_pin_isr found firing. noinline: its lock frame is one pin's.
        [[gnu::hot]] __attribute__((noinline)) void fire(uint32_t channel)
        {
            IrqLock lock;
            IrqBinding* const b = binding_of(channel);
            if (b == nullptr)
            {
                // A holder of the port's window can open a channel nobody bound. One released since
                // the look has nothing standing.
                if (arch_pin_irq_take(channel, KOS_PIN_TRIGGER_NONE))
                {
                    kernel().irq_spurious_count[kickos_kernel_core()]++;
                }
                return;
            }
            if (not armed(b))
            {
                // An edge before the ack, on a chip that keeps it by interrupting (pin_irq.h).
                arch_pin_irq_close(channel, b->trigger);
                return;
            }
            if (not arch_pin_irq_take(channel, b->trigger))
            {
                return;
            }
            // Ahead of the raise, which publishes it to the take.
            b->fired = true;
            (void)notify_raise(b->notify, 1u << b->badge);
        }

        // The first level: a controller line pins arrive on, `arg` being its number. Bounded by the
        // channels behind the line, each looked at once: one that fires again interrupts again.
        [[gnu::hot]]
        void irq_pin_isr(void* arg)
        {
            uint32_t first = 0;
            uint32_t fired = arch_pin_irq_fired(static_cast<int>(reinterpret_cast<intptr_t>(arg)), &first);
            while (fired != 0u)
            {
                uint32_t const bit = static_cast<uint32_t>(__builtin_ctz(fired));
                fired = fired & (fired - 1u);
                fire(first + bit);
            }
        }
    }

    int irq_pin_line_admit(int line)
    {
        if (line < KICKOS_MAX_IRQ or not task_pin_exists(pin_of(line)))
        {
            return -KOS_EINVAL;
        }
        int const channel = channel_of(pin_of(line));
        if (channel < 0)
        {
            return -KOS_ENOTSUP;
        }
        int const parent = arch_pin_irq_parent(static_cast<uint32_t>(channel));
        if (parent < 0)
        {
            return parent;
        }
        return 0;
    }

    int irq_pin_holder_admit(int line, Task const* t, bool gives)
    {
        uint32_t const pin = pin_of(line);
        int const rc = task_pin_check(t, pin);
        if (rc == -KOS_EACCES and gives and task_pin_free(pin))
        {
            return 0;
        }
        return rc;
    }

    int irq_pin_claim_admit(int line)
    {
        uint32_t const channel = static_cast<uint32_t>(channel_of(pin_of(line)));
#if KICKOS_KERNEL_CORES > 1
        if (irq_line_retiring(arch_pin_irq_parent(channel)))
        {
            return IRQ_CLAIM_RETIRING;
        }
#endif
        if (binding_of(channel) != nullptr or not irq_shared_admit(arch_pin_irq_parent(channel), irq_pin_isr))
        {
            return -KOS_EBUSY;
        }
        return 0;
    }

    void irq_pin_seat(IrqBinding* b, int slot, uint32_t core, Held held)
    {
        uint32_t const channel = static_cast<uint32_t>(channel_of(pin_of(b->line)));
        int const parent = arch_pin_irq_parent(channel);
        kernel().pin_binding[channel] = static_cast<uint8_t>(slot + 1);
        irq_shared_attach(parent, irq_pin_isr, reinterpret_cast<void*>(static_cast<intptr_t>(parent)), core, held);
        set(b, KOS_PIN_TRIGGER_NONE);
    }

    void irq_pin_release(IrqBinding* b)
    {
        set(b, KOS_PIN_TRIGGER_NONE);
        kernel().pin_binding[channel_of(pin_of(b->line))] = 0;
    }

    void irq_pin_let_go(IrqBinding* b)
    {
        set(b, b->trigger);
    }

    void irq_pin_rearm(IrqBinding* b)
    {
        if (b->trigger == KOS_PIN_TRIGGER_NONE)
        {
            return;
        }
        uint32_t const channel = static_cast<uint32_t>(channel_of(pin_of(b->line)));
        if ((b->trigger & LEVELS) != 0u)
        {
            arch_pin_irq_clear(channel, b->trigger);
        }
        arch_pin_irq_open(channel, b->trigger);
    }

    void irq_pin_discard(IrqBinding const* b)
    {
        arch_pin_irq_clear(static_cast<uint32_t>(channel_of(pin_of(b->line))), b->trigger);
    }

    void irq_pin_quiet(uint32_t pin)
    {
        int const channel = channel_of(pin);
        if (channel < 0)
        {
            return;
        }
        IrqBinding* const b = binding_of(static_cast<uint32_t>(channel));
        if (b != nullptr and pin_of(b->line) == pin)
        {
            set(b, KOS_PIN_TRIGGER_NONE);
        }
    }

    int irq_pin_trigger_set(Task const* t, uint32_t pin, uint32_t trigger)
    {
        if (not irq_pin_trigger_named(trigger))
        {
            return -KOS_EINVAL;
        }
        int const rc = task_pin_check(t, pin);
        if (rc != 0)
        {
            return rc;
        }
        int const channel = channel_of(pin);
        if (channel < 0 or (trigger != KOS_PIN_TRIGGER_NONE and ((KICKOS_PIN_TRIGGERS >> trigger) & 1u) == 0u))
        {
            return -KOS_ENOTSUP;
        }
        IrqBinding* const b = binding_of(static_cast<uint32_t>(channel));
        if (b == nullptr)
        {
            return -KOS_ENXIO;
        }
        if (pin_of(b->line) != pin)
        {
            return -KOS_EBUSY;
        }
        set(b, trigger);
        return 0;
    }
}

#endif
