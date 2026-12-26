// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The pin interrupts of the RX72M (R01UH0804EJ0120 Rev.1.20, 15.2.9, 15.7.4, 23.2.2): a channel is an IRQn and has
// a vector of its own, 64 + n, whose IRn.IR latches an edge whatever the vector's enable (15.2.2).

#include <pin_reg.h>
#include <kickos/sys/abi.h>

#include "regs/icu.h"
#include "regs/mpc.h"
#include "regs/port.h"

namespace kickos::ownline
{
    namespace icu = kickos::rx::reg::icu;
    namespace mpc = kickos::rx::reg::mpc;
    namespace port = kickos::rx::reg::port;
    using kickos::pinreg::read8;
    using kickos::pinreg::write8;

    constexpr int LINE0 = icu::IRQ0_VECTOR;
    constexpr uint32_t ISEL = 1u << 6; // of PmnPFS: the pin feeds its IRQn

    uint32_t irqmd_of(uint32_t trigger)
    {
        if (trigger == KOS_PIN_TRIGGER_LOW)
        {
            return 0u;
        }
        // 1 is the fall, 2 the rise and 3 either.
        return (((trigger & KOS_PIN_TRIGGER_RISE) << 1) | ((trigger & KOS_PIN_TRIGGER_FALL) >> 1)) << 2;
    }

    void point(uint32_t pin, uint32_t channel, uint32_t trigger)
    {
        uintptr_t const pfs = mpc::pfs(port::port_of(pin), port::pin_of(pin));
        uint32_t const held = read8(pfs);
        uint32_t value = held & ~ISEL;
        if (trigger != KOS_PIN_TRIGGER_NONE)
        {
            value |= ISEL;
        }
        if (value != held)
        {
            // PmnPFS may only change while the pin is no peripheral's, or an edge that is not there may
            // come in (23.4.1, 23.4.2 (1)), and only a write between the two of PWPR reaches it (23.2.1).
            uintptr_t const pmr = port::pmr(port::port_of(pin));
            uint32_t const mode = read8(pmr);
            write8(pmr, mode & ~static_cast<uint32_t>(port::mask_of(pin)));
            write8(mpc::PWPR, 0u);
            write8(mpc::PWPR, mpc::PWPR_PFSWE);
            write8(pfs, value);
            write8(mpc::PWPR, mpc::PWPR_B0WI);
            write8(pmr, mode);
        }
        write8(icu::IRQCR0 + channel, irqmd_of(trigger));
    }
}

#include "own_line_pin_irq.h"
