// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The pin interrupts of the XMC4800 (Reference Manual V1.3, 4.5, 4.10.2, 4.11): a channel is one of the
// four inputs of ERU0, then of ERU1. Each picks one of eight pins, detects its edges, and sends a pulse
// through the output unit of its own number to a service request line of its own, which the interrupt
// controller latches while it is masked (2.8.4.1, 2.8.4.2).

#include <pin_reg.h>
#include <kickos/chip_limits.h>
#include <kickos/chip_mmap.h>
#include <kickos/sys/abi.h>

#include "irq.h"
#include "regs/scu.h"

#include <stdint.h>

namespace kickos::ownline
{
    namespace irq = kickos::xmc::irq;
    namespace mmap = kickos::xmc::mmap;
    namespace scu = kickos::xmc::reg::scu;
    using kickos::pinreg::change;
    using kickos::pinreg::write;

    constexpr int LINE0 = irq::ERU0_SR0_IRQ;
    static_assert(irq::ERU1_SR0_IRQ == irq::ERU0_SR0_IRQ + 4, "a channel's line is not its number past the first");

    constexpr uint32_t UNIT_CHANNELS = 4u;
    constexpr uintptr_t EXISEL = 0x00u;   // four bits a channel, two of the A input and two of the B
    constexpr uintptr_t EXICON0 = 0x10u;  // a register a channel
    constexpr uintptr_t EXOCON0 = 0x20u;  // a register an output
    constexpr uint32_t EXICON_PE = 1u << 0;
    constexpr uint32_t EXICON_RE = 1u << 2;
    constexpr uint32_t EXICON_FE = 1u << 3;
    constexpr uint32_t EXICON_OCS_SHIFT = 4u;
    constexpr uint32_t EXICON_SS_B = 1u << 8; // the B input alone; the A alone is 0
    constexpr uint32_t EXOCON_GP_OPEN = 1u << 4;

    // The chip file's selection of a pin: bit 2 is the B input, 1:0 which of its four.
    uint32_t selection_of(uint32_t pin)
    {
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
                return row.selection;
            }
        }
        return 0u;
    }

    void point(uint32_t pin, uint32_t channel, uint32_t trigger)
    {
        uint32_t const input = channel % UNIT_CHANNELS;
        uintptr_t unit = mmap::SCU_ERU0_BASE;
        if (channel >= UNIT_CHANNELS)
        {
            unit = mmap::ERU1_BASE;
            write(scu::CGATCLR0, scu::ERU1_GATE_BIT);
            write(scu::PRCLR0, scu::ERU1_GATE_BIT); // held there since power-on (PRSTAT0, 11.10.4)
        }
        write(unit + EXICON0 + input * 4u, 0u);
        if (trigger == KOS_PIN_TRIGGER_NONE)
        {
            return;
        }
        uint32_t const selection = selection_of(pin);
        uint32_t place = input * 4u;
        uint32_t control = EXICON_PE | (input << EXICON_OCS_SHIFT);
        if ((selection & 4u) != 0u)
        {
            place += 2u;
            control |= EXICON_SS_B;
        }
        if ((trigger & KOS_PIN_TRIGGER_RISE) != 0u)
        {
            control |= EXICON_RE;
        }
        if ((trigger & KOS_PIN_TRIGGER_FALL) != 0u)
        {
            control |= EXICON_FE;
        }
        change(unit + EXISEL, 3u << place, (selection & 3u) << place);
        write(unit + EXOCON0 + input * 4u, EXOCON_GP_OPEN);
        write(unit + EXICON0 + input * 4u, control);
    }
}

#include "own_line_pin_irq.h"
