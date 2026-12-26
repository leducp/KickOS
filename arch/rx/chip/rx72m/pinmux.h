// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What KOS_SYS_PINMUX_SET writes of a pin, over the register accessor the chip passes, so a host
// unit test can pin it.

#ifndef KICKOS_ARCH_RX_CHIP_RX72M_PINMUX_H
#define KICKOS_ARCH_RX_CHIP_RX72M_PINMUX_H

#include <kickos/sys/errno.h>

#include <stdint.h>

#include "regs/mpc.h"
#include "regs/port.h"

namespace kickos::rx::pinmux
{
    // The accessor is a template argument, so every register access is a direct call at most: this
    // runs under a system call, whose stack the build bounds.
    using Reg = volatile uint8_t& (*)(uintptr_t address);
    using Unlock = void (*)(bool on);

    // func encoding (UM R01UH0804EJ0120 Rev.1.20, 23.2.2 and 22.3.4 to 22.3.9):
    //   [5:0]   PSEL of PmnPFS. ISEL, bit 6, makes the pin an IRQn input, which is its trigger's to say
    //           (pin_irq.cc), and ASEL, bit 7, routes it to the ADC or the DAC, which no chip-file
    //           function names, so both are refused
    //   [8]     PMR: a peripheral function, taken with bit 9 alone
    //   [9]     write PmnPFS
    //   [10]    ODR: N-channel open drain
    //   [11]    PCR: pull-up
    //   [13:12] 0 normal, 1 high (DSCR), 2 high-speed interface high-drive (DSCR2)
    //   [14]    ODR: P-channel open drain, PE1 alone, without bit 10
    // Bits [14:8] left 0 are written 0, their reset value. PmnPFS without bit 9 is kept, and its
    // ISEL always.
    constexpr uint32_t PFS_MASK = 0x3Fu;
    constexpr uint32_t PFS_ISEL = 1u << 6;
    constexpr uint32_t PMR = 1u << 8;
    constexpr uint32_t PFS_EN = 1u << 9;
    constexpr uint32_t OPEN_DRAIN = 1u << 10;
    constexpr uint32_t PULL_UP = 1u << 11;
    constexpr uint32_t DRIVE_SHIFT = 12u;
    constexpr uint32_t DRIVE_MASK = 0x3u;
    constexpr uint32_t DRIVE_HIGH = 1u;
    constexpr uint32_t DRIVE_HIGH_SPEED = 2u;
    constexpr uint32_t P_OPEN_DRAIN = 1u << 14;
    constexpr uint32_t FIELDS = PFS_MASK | PMR | PFS_EN | OPEN_DRAIN | PULL_UP | (DRIVE_MASK << DRIVE_SHIFT)
                                | P_OPEN_DRAIN;

    // The ports, by index, with a DSCR and with a DSCR2 (the address lists of 22.3.8 and 22.3.9):
    // ports 3, 4, 6 and F lack the first, 4 and F the second.
    constexpr uint32_t NO_DSCR = (1u << 3) | (1u << 4) | (1u << 6) | (1u << 15);
    constexpr uint32_t NO_DSCR2 = (1u << 4) | (1u << 15);

    // The pins of each port, by index, whose drive is fixed, at normal or at high, and those that never
    // drive high: P40 to P47 and P36, fixed at normal, and P35, an input alone (Table 22.2). Their DSCR and DSCR2 bits take a write and change nothing.
    constexpr uint8_t FIXED_DRIVE[24] = {0xA8, 0x61, 0x70, 0xFC, 0xFF, 0x00, 0x00, 0x02, 0x40, 0x00, 0x00, 0x00,
                                         0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x28, 0x00, 0x00, 0x00, 0x00, 0x00};
    constexpr bool never_high(uint32_t port, uint32_t pin)
    {
        return port == 4u or (port == 3u and (pin == 5u or pin == 6u));
    }

    // Whether pin `pin` of port `port` can drive as `drive` asks. 0 asks nothing.
    constexpr bool drives_at(uint32_t port, uint32_t pin, uint32_t drive)
    {
        if (drive == DRIVE_HIGH)
        {
            return not never_high(port, pin);
        }
        return drive != DRIVE_HIGH_SPEED or ((FIXED_DRIVE[port] >> pin) & 1u) == 0u;
    }

    constexpr bool is_pe1(uint32_t port, uint32_t pin) { return port == 0xEu and pin == 1u; }

    constexpr int refusal(uint32_t port, uint32_t pin, uint32_t func)
    {
        uint32_t const drive = (func >> DRIVE_SHIFT) & DRIVE_MASK;
        bool const both_drains = (func & (OPEN_DRAIN | P_OPEN_DRAIN)) == (OPEN_DRAIN | P_OPEN_DRAIN);
        if ((func & ~FIELDS) != 0u or (func & (PMR | PFS_EN)) == PMR or drive > DRIVE_HIGH_SPEED
            or not drives_at(port, pin, drive)
            or ((func & P_OPEN_DRAIN) != 0u and not is_pe1(port, pin)) or both_drains)
        {
            return -KOS_EINVAL;
        }
        return 0;
    }

    template <Reg r>
    void bit_write(uintptr_t address, uint32_t bits, bool on)
    {
        uint8_t value = static_cast<uint8_t>(r(address) & ~bits);
        if (on)
        {
            value = static_cast<uint8_t>(value | bits);
        }
        r(address) = value;
    }

    // `unlock(true)` opens the PmnPFS registers to a write and `unlock(false)` closes them.
    template <Reg r, Unlock unlock>
    void write(uint32_t port, uint32_t pin, uint32_t func)
    {
        uintptr_t const pmr = reg::port::pmr(port);
        uint32_t const bit = 1u << pin;
        uint32_t const drive = (func >> DRIVE_SHIFT) & DRIVE_MASK;
        // PSEL may only change while this pin's PMR bit is 0, else the pin emits an unexpected edge
        // (UM sec.23.4.2 (1)). Clearing it first is step 1 of sec.23.4.1. The pad settles then too.
        bit_write<r>(pmr, bit, false);
        bit_write<r>(reg::port::odr(port, pin), 1u << ((pin % 4u) * 2u), (func & OPEN_DRAIN) != 0u);
        if (is_pe1(port, pin))
        {
            bit_write<r>(reg::port::odr(port, pin), 1u << 3, (func & P_OPEN_DRAIN) != 0u);
        }
        bit_write<r>(reg::port::pcr(port), bit, (func & PULL_UP) != 0u);
        if (((NO_DSCR >> port) & 1u) == 0u)
        {
            bit_write<r>(reg::port::dscr(port), bit, drive == DRIVE_HIGH);
        }
        if (((NO_DSCR2 >> port) & 1u) == 0u)
        {
            bit_write<r>(reg::mpc::dscr2(port), bit, drive == DRIVE_HIGH_SPEED);
        }
        if ((func & PFS_EN) != 0u)
        {
            unlock(true);
            r(reg::mpc::pfs(port, pin)) =
                static_cast<uint8_t>((r(reg::mpc::pfs(port, pin)) & PFS_ISEL) | (func & PFS_MASK));
            unlock(false);
        }
        if ((func & PMR) != 0u)
        {
            bit_write<r>(pmr, bit, true);
        }
    }
}

#endif
