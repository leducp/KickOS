// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The pin interrupts of the SAM3X8E: one line for each PIO controller (Atmel-11057, 31.5.10, 31.7).
// An edge sets its flag of PIO_ISR, and PIO_IMR says only whether the flag asserts the line (31.5.10), so an
// interrupt is closed by its mask alone. A read clears all 32 flags, so what a read finds is kept here
// until its pin takes or drops it. A flag kept for an open pin asserts no line any more: the controller
// line is then pended by software.

#include <kickos/arch/arch.h> // arch_irq_inject
#include <kickos/arch/pin_irq.h>
#include <pin_reg.h>

#include <kickos/chip_limits.h>
#include <kickos/chip_mmap.h>

#include "irq.h"

namespace
{
    namespace mmap = kickos::sam3x8e::mmap;
    using kickos::pinreg::read;
    using kickos::pinreg::write;

    constexpr uint32_t PORTS = (KICKOS_CHIP_PIN_COUNT + KICKOS_CHIP_PORT_PINS - 1u) / KICKOS_CHIP_PORT_PINS;
    constexpr uintptr_t PMC_PCER0 = mmap::PMC_BASE + 0x10u; // a 1 turns a clock on, PIOA's being bit 11
    constexpr uint32_t PMC_PIOA_SHIFT = 11u;
    constexpr uintptr_t IER = 0x40u;
    constexpr uintptr_t IDR = 0x44u;
    constexpr uintptr_t IMR = 0x48u;
    constexpr uintptr_t ISR = 0x4Cu;
    constexpr uintptr_t AIMER = 0xB0u;  // the mode of ELSR and FRLHSR
    constexpr uintptr_t AIMDR = 0xB4u;  // both edges
    constexpr uintptr_t ESR = 0xC0u;    // an edge
    constexpr uintptr_t LSR = 0xC4u;    // a level
    constexpr uintptr_t FELLSR = 0xD0u; // the fall, or the low level
    constexpr uintptr_t REHLSR = 0xD4u; // the rise, or the high level

    // Per controller, the flags read and not dealt with yet.
    uint32_t g_seen[PORTS] = {};

    uint32_t port_of(uint32_t channel)
    {
        return channel / KICKOS_CHIP_PORT_PINS;
    }

    uint32_t bit_of(uint32_t channel)
    {
        return 1u << (channel % KICKOS_CHIP_PORT_PINS);
    }

    uintptr_t reg(uint32_t port, uintptr_t offset)
    {
        return mmap::PIOA_BASE + port * mmap::PIO_STRIDE + offset;
    }

    void pend(uint32_t port)
    {
        (void)arch_irq_inject(kickos::sam3x8e::irq::PIOA_IRQ + static_cast<int>(port));
    }

    // Keeps what the controller latched. A flag of an open pin other than `mine`, which this read takes
    // from the controller line, is pended in its place.
    void look(uint32_t port, uint32_t mine)
    {
        uint32_t const fresh = read(reg(port, ISR));
        g_seen[port] = g_seen[port] | fresh;
        if ((fresh & ~mine & read(reg(port, IMR))) != 0u)
        {
            pend(port);
        }
    }

    void drop(uint32_t channel)
    {
        uint32_t const port = port_of(channel);
        look(port, bit_of(channel));
        g_seen[port] = g_seen[port] & ~bit_of(channel);
    }
}

extern "C"
{
    int arch_pin_irq_parent(uint32_t channel)
    {
        return kickos::sam3x8e::irq::PIOA_IRQ + static_cast<int>(port_of(channel));
    }

    // The one writer of g_seen that holds no lock: this chip has one core, and nothing that holds
    // the lock is interrupted.
    uint32_t arch_pin_irq_fired(int parent, uint32_t* first)
    {
        uint32_t const port = static_cast<uint32_t>(parent - kickos::sam3x8e::irq::PIOA_IRQ);
        *first = port * KICKOS_CHIP_PORT_PINS;
        look(port, UINT32_MAX);
        return g_seen[port] & read(reg(port, IMR));
    }

    void arch_pin_irq_set(uint32_t, uint32_t channel, uint32_t trigger)
    {
        uint32_t const port = port_of(channel);
        uint32_t const bit = bit_of(channel);
        write(PMC_PCER0, 1u << (PMC_PIOA_SHIFT + port)); // it detects nothing without (31.5.10)
        write(reg(port, IDR), bit);
        if (trigger == KOS_PIN_TRIGGER_NONE or trigger == KOS_PIN_TRIGGER_BOTH)
        {
            write(reg(port, AIMDR), bit);
        }
        else
        {
            uintptr_t kind = ESR;
            if ((trigger & (KOS_PIN_TRIGGER_HIGH | KOS_PIN_TRIGGER_LOW)) != 0u)
            {
                kind = LSR;
            }
            uintptr_t way = FELLSR;
            if ((trigger & (KOS_PIN_TRIGGER_RISE | KOS_PIN_TRIGGER_HIGH)) != 0u)
            {
                way = REHLSR;
            }
            write(reg(port, kind), bit);
            write(reg(port, way), bit);
            write(reg(port, AIMER), bit);
        }
        drop(channel);
    }

    void arch_pin_irq_open(uint32_t channel, uint32_t)
    {
        uint32_t const port = port_of(channel);
        write(reg(port, IER), bit_of(channel));
        if ((g_seen[port] & bit_of(channel)) != 0u)
        {
            pend(port);
        }
    }

    void arch_pin_irq_close(uint32_t channel, uint32_t)
    {
        write(reg(port_of(channel), IDR), bit_of(channel));
    }

    void arch_pin_irq_clear(uint32_t channel, uint32_t)
    {
        drop(channel);
    }

    bool arch_pin_irq_take(uint32_t channel, uint32_t)
    {
        uint32_t const port = port_of(channel);
        look(port, bit_of(channel));
        if ((g_seen[port] & read(reg(port, IMR)) & bit_of(channel)) == 0u)
        {
            return false;
        }
        write(reg(port, IDR), bit_of(channel));
        drop(channel);
        return true;
    }
}
