// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The pin interrupts of the CV1800B: one line for each GPIO block (datasheet, 12.5.3.3 and 12.5.5). It
// detects one edge or one level of a pin, never both edges, and nothing of a pin that is an output.
//
// Not in the datasheet, measured on the part, on GPIO0 and on GPIO4 alike: an edge latches while
// GPIO_INTMASK hides it and stays latched when the mask is set over it, so an interrupt is closed by its
// mask alone.

#include <kickos/arch/arch.h>
#include <kickos/arch/pin_irq.h>
#include <pin_reg.h>

#include <kickos/chip_limits.h>
#include <kickos/chip_mmap.h>

#include "irq.h"

namespace
{
    namespace irq = kickos::cv1800b::irq;
    namespace mmap = kickos::cv1800b::mmap;
    using kickos::pinreg::change;
    using kickos::pinreg::read;
    using kickos::pinreg::write;

    constexpr uint32_t PORTS = KICKOS_CHIP_PIN_COUNT / KICKOS_CHIP_PORT_PINS;
    constexpr uint32_t RTC_PORT = 4u; // apart from the others in the memory map and among the lines
    static_assert(PORTS == RTC_PORT + 1u, "four ports, then the RTC domain's");

    constexpr uintptr_t PORT_STRIDE = mmap::GPIO1_BASE - mmap::GPIO0_BASE;
    static_assert(mmap::GPIO2_BASE == mmap::GPIO0_BASE + 2u * PORT_STRIDE
                      and mmap::GPIO3_BASE == mmap::GPIO0_BASE + 3u * PORT_STRIDE,
                  "the ports are not one stride apart");
    static_assert(irq::GPIO1_IRQ == irq::GPIO0_IRQ + 1 and irq::GPIO2_IRQ == irq::GPIO0_IRQ + 2
                      and irq::GPIO3_IRQ == irq::GPIO0_IRQ + 3,
                  "the ports' lines do not follow one another");

#if KICKOS_AMP_OWN_IMAGE
    constexpr size_t PORT_SIZE = 0x1000u; // each port's window (platform/cv1800b/chip.yaml)
#endif

    constexpr uintptr_t INTEN = 0x30u; // a 0 also drops what the pin latched
    constexpr uintptr_t INTMASK = 0x34u;
    constexpr uintptr_t INTTYPE_LEVEL = 0x38u; // 1: an edge
    constexpr uintptr_t INT_POLARITY = 0x3Cu;  // 1: the rise, or the high level
    constexpr uintptr_t INTSTATUS = 0x40u;     // behind the mask
    constexpr uintptr_t PORTA_EOI = 0x4Cu;     // a 1 clears an edge

    uint32_t port_of(uint32_t channel)
    {
        return channel / KICKOS_CHIP_PORT_PINS;
    }

    uint32_t bit_of(uint32_t channel)
    {
        return 1u << (channel % KICKOS_CHIP_PORT_PINS);
    }

    uintptr_t base_of(uint32_t port)
    {
        if (port == RTC_PORT)
        {
            return mmap::GPIO4_BASE;
        }
        return mmap::GPIO0_BASE + port * PORT_STRIDE;
    }

    uint32_t when(bool stated, uint32_t bit)
    {
        if (stated)
        {
            return bit;
        }
        return 0u;
    }
}

extern "C"
{
    int arch_pin_irq_parent(uint32_t channel)
    {
        uint32_t const port = port_of(channel);
#if KICKOS_AMP_OWN_IMAGE
        if (arch_window_gate_open(base_of(port), PORT_SIZE) == 0)
        {
            return -KOS_EPERM;
        }
#endif
        if (port == RTC_PORT)
        {
            return irq::GPIO4_IRQ;
        }
        return irq::GPIO0_IRQ + static_cast<int>(port);
    }

    uint32_t arch_pin_irq_fired(int parent, uint32_t* first)
    {
        uint32_t port = RTC_PORT;
        if (parent != irq::GPIO4_IRQ)
        {
            port = static_cast<uint32_t>(parent - irq::GPIO0_IRQ);
        }
        *first = port * KICKOS_CHIP_PORT_PINS;
        return read(base_of(port) + INTSTATUS);
    }

    void arch_pin_irq_set(uint32_t, uint32_t channel, uint32_t trigger)
    {
        uint32_t const bit = bit_of(channel);
        uintptr_t const base = base_of(port_of(channel));
        change(base + INTEN, bit, 0u);
        change(base + INTMASK, bit, bit);
        if (trigger == KOS_PIN_TRIGGER_NONE)
        {
            return;
        }
        change(base + INTTYPE_LEVEL, bit, when((trigger & KOS_PIN_TRIGGER_BOTH) != 0u, bit));
        change(base + INT_POLARITY, bit, when((trigger & (KOS_PIN_TRIGGER_RISE | KOS_PIN_TRIGGER_HIGH)) != 0u, bit));
        write(base + PORTA_EOI, bit);
        change(base + INTEN, bit, bit);
    }

    void arch_pin_irq_open(uint32_t channel, uint32_t)
    {
        kickos::pinreg::settle();
        change(base_of(port_of(channel)) + INTMASK, bit_of(channel), 0u);
    }

    void arch_pin_irq_close(uint32_t channel, uint32_t)
    {
        change(base_of(port_of(channel)) + INTMASK, bit_of(channel), bit_of(channel));
    }

    void arch_pin_irq_clear(uint32_t channel, uint32_t)
    {
        write(base_of(port_of(channel)) + PORTA_EOI, bit_of(channel));
    }

    bool arch_pin_irq_take(uint32_t channel, uint32_t)
    {
        uint32_t const bit = bit_of(channel);
        uintptr_t const base = base_of(port_of(channel));
        if ((read(base + INTSTATUS) & bit) == 0u)
        {
            return false;
        }
        change(base + INTMASK, bit, bit);
        write(base + PORTA_EOI, bit);
        return true;
    }
}
