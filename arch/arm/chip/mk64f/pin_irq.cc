// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The pin interrupts of the K64F: one line for each port, and in each pin's PCR the field IRQC and the
// flag ISF (K64P144M120SF5RM Rev. 5, 11.5.1, 11.5.4, 11.6.3). IRQC 0 stops the flag too, so a closed
// edge takes the code of the same edge that raises a DMA request in place of the interrupt: the flag
// goes on latching, and stands until it is written or a DMA transfer completes (11.5.1, IRQC and ISF). The
// end of a transfer clears the flags of every such pin of the port (11.6.3), so no channel of the DMAMUX
// may take a port as its source, 49 to 53 (3.3.9.1, Table 3-26).

#include <kickos/arch/pin_irq.h>
#include <pin_reg.h>

#include <kickos/chip_limits.h>
#include <kickos/chip_mmap.h>

#include "irq.h"
#include "regs/port.h"
#include "regs/sim.h"

namespace
{
    namespace mmap = kickos::mk64f::mmap;
    namespace port = kickos::mk64f::reg::port;
    namespace sim = kickos::mk64f::reg::sim;
    using kickos::pinreg::change;
    using kickos::pinreg::read;
    using kickos::pinreg::write;

    uintptr_t pcr_of(uint32_t channel)
    {
        return mmap::PORTA_BASE + channel / KICKOS_CHIP_PORT_PINS * mmap::PORT_STRIDE
               + channel % KICKOS_CHIP_PORT_PINS * port::PCR_STRIDE;
    }

    // IRQC of a trigger, closed.
    uint32_t closed(uint32_t trigger)
    {
        if (trigger <= KOS_PIN_TRIGGER_BOTH)
        {
            return trigger; // 1, 2 and 3 are the DMA request on a rise, a fall and either
        }
        return 0u;
    }

    // IRQC of a trigger, open.
    uint32_t opened(uint32_t trigger)
    {
        if (trigger == KOS_PIN_TRIGGER_HIGH)
        {
            return 12u;
        }
        if (trigger == KOS_PIN_TRIGGER_LOW)
        {
            return 8u;
        }
        return 8u + trigger;
    }

    // ISF is written 0, which leaves it, or 1, which clears it.
    void write_irqc(uint32_t channel, uint32_t irqc, uint32_t isf)
    {
        uintptr_t const pcr = pcr_of(channel);
        write(pcr, (read(pcr) & ~(port::PCR_ISF | port::PCR_IRQC_MASK)) | (irqc << port::PCR_IRQC_SHIFT) | isf);
    }
}

extern "C"
{
    int arch_pin_irq_parent(uint32_t channel)
    {
        return kickos::mk64f::irq::PORTA_IRQ + static_cast<int>(channel / KICKOS_CHIP_PORT_PINS);
    }

    uint32_t arch_pin_irq_fired(int parent, uint32_t* first)
    {
        uint32_t const index = static_cast<uint32_t>(parent - kickos::mk64f::irq::PORTA_IRQ);
        *first = index * KICKOS_CHIP_PORT_PINS;
        uint32_t flagged = read(mmap::PORTA_BASE + index * mmap::PORT_STRIDE + port::ISFR);
        uint32_t fired = 0u;
        while (flagged != 0u)
        {
            uint32_t const bit = static_cast<uint32_t>(__builtin_ctz(flagged));
            flagged = flagged & (flagged - 1u);
            // A closed edge has its flag and no interrupt.
            if ((read(pcr_of(*first + bit)) & port::PCR_IRQC_INTERRUPTS) != 0u)
            {
                fired = fired | (1u << bit);
            }
        }
        return fired;
    }

    void arch_pin_irq_set(uint32_t, uint32_t channel, uint32_t trigger)
    {
        // A line is claimed before its pin is ever configured, and an access to a PCR whose port has no
        // clock faults. The gate needs a bus access between its write and the first one behind it.
        uint32_t const gate = 1u << (sim::SCGC5_PORT_SHIFT + channel / KICKOS_CHIP_PORT_PINS);
        change(sim::SCGC5, gate, gate);
        (void)read(sim::SCGC5);
        write_irqc(channel, 0u, port::PCR_ISF);
        write_irqc(channel, closed(trigger), port::PCR_ISF);
    }

    void arch_pin_irq_open(uint32_t channel, uint32_t trigger)
    {
        write_irqc(channel, opened(trigger), 0u);
    }

    void arch_pin_irq_close(uint32_t channel, uint32_t trigger)
    {
        write_irqc(channel, closed(trigger), 0u);
    }

    void arch_pin_irq_clear(uint32_t channel, uint32_t)
    {
        uintptr_t const pcr = pcr_of(channel);
        write(pcr, read(pcr) | port::PCR_ISF);
    }

    bool arch_pin_irq_take(uint32_t channel, uint32_t trigger)
    {
        uint32_t const pcr = read(pcr_of(channel));
        if ((pcr & port::PCR_ISF) == 0u or (pcr & port::PCR_IRQC_INTERRUPTS) == 0u)
        {
            return false;
        }
        write_irqc(channel, closed(trigger), port::PCR_ISF);
        return true;
    }
}
