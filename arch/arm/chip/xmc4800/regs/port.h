// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// XMC4800 GPIO port registers and IOCR PC-field encoding (RM V1.3 ch.26). The PC codes and the
// shift/mask helpers are SHARED by the pinmux and GPIO backends and the console pin setup.

#ifndef KICKOS_ARCH_ARM_CHIP_XMC4800_REGS_PORT_H
#define KICKOS_ARCH_ARM_CHIP_XMC4800_REGS_PORT_H

#include <kickos/chip_mmap.h>

#include <stdint.h>

namespace kickos::xmc::reg::port
{
    constexpr uintptr_t base(uint32_t port) { return mmap::PORT0_BASE + port * mmap::PORT_STRIDE; }

    namespace off
    {
        constexpr uintptr_t OUT = 0x00;    // the output latches (RM 26.8.4)
        constexpr uintptr_t OMR = 0x04;    // Output Modification (set/reset in one write)
        constexpr uintptr_t IOCR0 = 0x10;  // IOCRx group = IOCR0 + (pin/4)*4 (IOCR0/4/8/12)
        constexpr uintptr_t IN = 0x24;     // RM 26.8.6: read-only pad input (readable even as PP output)
        constexpr uintptr_t PDR0 = 0x40;   // PDR0 pins 0-7, PDR1 8-15
        constexpr uintptr_t PDISC = 0x60;  // RM 26.8.3: 1 turns the digital input of P14.x or P15.x off
        constexpr uintptr_t HWSEL = 0x74;  // RM 26.8.8: 2 bits/pin, non-zero hands the pin to a peripheral
    }

    // The IOCR register controlling `pin` and the PC-field position within it.
    // Each IOCRx holds four 5-bit PC fields; field n is at bit (n*8 + 3).
    constexpr uintptr_t iocr_off(uint32_t pin) { return off::IOCR0 + (pin / 4u) * 4u; }
    constexpr uint32_t pc_shift(uint32_t pin) { return (pin % 4u) * 8u + 3u; }
    constexpr uint32_t PC_FIELD_MASK = 0x1Fu; // PC is 5 bits

    // The PDR register controlling `pin` and the PD field's place in it: eight fields a register,
    // one every four bits (RM 26.8.2).
    constexpr uintptr_t pdr_off(uint32_t pin) { return off::PDR0 + (pin / 8u) * 4u; }
    constexpr uint32_t pd_shift(uint32_t pin) { return (pin % 8u) * 4u; }

    // PC codes (RM Table 26-5 "Port I/O Control").
    constexpr uint32_t PC_INPUT_NOPULL = 0x00u; // input, direct, no internal pull device
    constexpr uint32_t PC_OUTPUT_PP_GP = 0x10u; // output push-pull, general purpose
    constexpr uint32_t pc_pp_alt(uint32_t n) { return PC_OUTPUT_PP_GP + n; } // output push-pull, ALTn

    // Class boundary used by the GPIO backend: a PC code < this is an input
    // configuration, >= it is an output configuration.
    constexpr uint32_t PC_INPUT_CLASS_MAX = 0x08u;

    // OMR: write 1<<pin to drive high, 1<<(pin+OMR_RESET_SHIFT) to drive low.
    constexpr uint32_t OMR_RESET_SHIFT = 16u;
}

#endif
