// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The pin interrupts of the STM32F411: EXTI line n takes pin n of the one port SYSCFG_EXTICR names, so
// a channel is a line (RM0383 Rev 4, 7.2.3 to 7.2.6, 10.2, 10.3). It detects edges and no level.
// A masked line latches nothing: EXTI_IMR gates what enters EXTI_PR, which then interrupts whatever EXTI_IMR
// holds (10.2.2, Figure 29). So a closed line stays unmasked. Its first edge interrupts once more, is kept
// here and masks the line, and the open replays it through EXTI_SWIER (10.3.5).

#include <kickos/arch/pin_irq.h>
#include <pin_reg.h>

#include <kickos/chip_limits.h>
#include <kickos/chip_mmap.h>

#include "irq.h"

namespace
{
    namespace irq = kickos::stm32f411::irq;
    namespace mmap = kickos::stm32f411::mmap;
    using kickos::pinreg::change;
    using kickos::pinreg::read;
    using kickos::pinreg::write;

    constexpr uintptr_t EXTI_IMR = mmap::EXTI_BASE + 0x00u;
    constexpr uintptr_t EXTI_RTSR = mmap::EXTI_BASE + 0x08u;
    constexpr uintptr_t EXTI_FTSR = mmap::EXTI_BASE + 0x0Cu;
    constexpr uintptr_t EXTI_SWIER = mmap::EXTI_BASE + 0x10u; // a 1 is an edge, until EXTI_PR is cleared
    constexpr uintptr_t EXTI_PR = mmap::EXTI_BASE + 0x14u; // a 1 clears
    constexpr uintptr_t SYSCFG_EXTICR1 = mmap::SYSCFG_BASE + 0x08u; // four lines a register, a port in 4 bits
    constexpr uintptr_t RCC_APB2ENR = mmap::RCC_BASE + 0x44u;
    constexpr uint32_t RCC_SYSCFGEN = 1u << 14; // 6.3.12

    // Bit n: an edge came on line n while it was closed, and the line is masked.
    uint32_t g_held = 0;

    uint32_t when(bool stated, uint32_t bit)
    {
        if (stated)
        {
            return bit;
        }
        return 0u;
    }

    // The EXTI lines that share controller line `parent`.
    uint32_t behind(int parent)
    {
        if (parent == irq::EXTI9_5_IRQ)
        {
            return 0x03E0u;
        }
        if (parent == irq::EXTI15_10_IRQ)
        {
            return 0xFC00u;
        }
        return 1u << (parent - irq::EXTI0_IRQ);
    }
}

extern "C"
{
    int arch_pin_irq_parent(uint32_t channel)
    {
        if (channel < 5u)
        {
            return irq::EXTI0_IRQ + static_cast<int>(channel);
        }
        if (channel < 10u)
        {
            return irq::EXTI9_5_IRQ;
        }
        return irq::EXTI15_10_IRQ;
    }

    uint32_t arch_pin_irq_fired(int parent, uint32_t* first)
    {
        *first = 0;
        return read(EXTI_PR) & behind(parent);
    }

    void arch_pin_irq_set(uint32_t pin, uint32_t channel, uint32_t trigger)
    {
        uint32_t const bit = 1u << channel;
        uint32_t const place = channel % 4u * 4u;
        change(RCC_APB2ENR, RCC_SYSCFGEN, RCC_SYSCFGEN);
        (void)read(RCC_APB2ENR); // the clock takes two cycles to come (6.2.13 leaves them to the reader)
        change(EXTI_IMR, bit, 0u);
        change(EXTI_RTSR, bit, 0u);
        change(EXTI_FTSR, bit, 0u);
        change(SYSCFG_EXTICR1 + channel / 4u * 4u, 0xFu << place, pin / KICKOS_CHIP_PORT_PINS << place);
        change(EXTI_RTSR, bit, when((trigger & KOS_PIN_TRIGGER_RISE) != 0u, bit));
        change(EXTI_FTSR, bit, when((trigger & KOS_PIN_TRIGGER_FALL) != 0u, bit));
        arch_pin_irq_clear(channel, trigger);
    }

    void arch_pin_irq_open(uint32_t channel, uint32_t)
    {
        uint32_t const bit = 1u << channel;
        change(EXTI_IMR, bit, bit);
        if ((g_held & bit) != 0u)
        {
            g_held = g_held & ~bit;
            change(EXTI_SWIER, bit, bit);
        }
    }

    void arch_pin_irq_close(uint32_t channel, uint32_t)
    {
        uint32_t const bit = 1u << channel;
        if ((read(EXTI_PR) & bit) != 0u)
        {
            g_held = g_held | bit;
            change(EXTI_IMR, bit, 0u);
            write(EXTI_PR, bit);
        }
    }

    void arch_pin_irq_clear(uint32_t channel, uint32_t trigger)
    {
        uint32_t const bit = 1u << channel;
        g_held = g_held & ~bit;
        write(EXTI_PR, bit);
        if (trigger != KOS_PIN_TRIGGER_NONE)
        {
            change(EXTI_IMR, bit, bit);
        }
    }

    bool arch_pin_irq_take(uint32_t channel, uint32_t)
    {
        uint32_t const bit = 1u << channel;
        if ((read(EXTI_PR) & bit) == 0u)
        {
            return false;
        }
        write(EXTI_PR, bit);
        return true;
    }
}
