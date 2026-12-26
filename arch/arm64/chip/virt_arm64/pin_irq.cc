// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The pin interrupts of the PL061 (Arm PrimeCell GPIO PL061 TRM, DDI 0190). GPIORIS latches an edge
// whatever GPIOIE holds, so an interrupt is closed by its GPIOIE bit alone. The emulator does so
// (gpiowatch, "two rises before the ack come as one"); the manual is not among those read here.

#include <kickos/arch/pin_irq.h>
#include <pin_reg.h>

#include <kickos/chip_mmap.h>

#include "irq.h"

namespace
{
    using kickos::pinreg::change;
    using kickos::pinreg::read;
    using kickos::pinreg::write;
    using kickos::virt_arm64::mmap::GPIO_BASE;

    constexpr uintptr_t GPIOIS = GPIO_BASE + 0x404u;  // 1: the pin interrupts on a level
    constexpr uintptr_t GPIOIBE = GPIO_BASE + 0x408u; // 1: on both edges, whatever GPIOIEV
    constexpr uintptr_t GPIOIEV = GPIO_BASE + 0x40Cu; // 1: on the rise or the high level
    constexpr uintptr_t GPIOIE = GPIO_BASE + 0x410u;
    constexpr uintptr_t GPIOMIS = GPIO_BASE + 0x418u;
    constexpr uintptr_t GPIOIC = GPIO_BASE + 0x41Cu;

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
    int arch_pin_irq_parent(uint32_t)
    {
        return kickos::virt_arm64::irq::GPIO_IRQ;
    }

    uint32_t arch_pin_irq_fired(int, uint32_t* first)
    {
        *first = 0;
        return read(GPIOMIS) & 0xFFu;
    }

    void arch_pin_irq_set(uint32_t, uint32_t channel, uint32_t trigger)
    {
        uint32_t const bit = 1u << channel;
        change(GPIOIE, bit, 0u);
        change(GPIOIS, bit, when((trigger & (KOS_PIN_TRIGGER_HIGH | KOS_PIN_TRIGGER_LOW)) != 0u, bit));
        change(GPIOIBE, bit, when(trigger == KOS_PIN_TRIGGER_BOTH, bit));
        change(GPIOIEV, bit, when((trigger & (KOS_PIN_TRIGGER_RISE | KOS_PIN_TRIGGER_HIGH)) != 0u, bit));
        write(GPIOIC, bit);
    }

    void arch_pin_irq_open(uint32_t channel, uint32_t)
    {
        kickos::pinreg::settle();
        change(GPIOIE, 1u << channel, 1u << channel);
    }

    void arch_pin_irq_close(uint32_t channel, uint32_t)
    {
        change(GPIOIE, 1u << channel, 0u);
    }

    void arch_pin_irq_clear(uint32_t channel, uint32_t)
    {
        write(GPIOIC, 1u << channel);
    }

    bool arch_pin_irq_take(uint32_t channel, uint32_t)
    {
        uint32_t const bit = 1u << channel;
        if ((read(GPIOMIS) & bit) == 0u)
        {
            return false;
        }
        change(GPIOIE, bit, 0u);
        write(GPIOIC, bit);
        return true;
    }
}
