// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What the ESP32 has of its own in the pin interrupts of its family: two banks of pins, and an interrupt
// for each core. The pins' go to the core their line is routed to.

#include <kickos/arch/arch.h> // arch_irq_line_core
#include <kickos/chip_mmap.h>

#include "irq.h"
#include "regs/gpio.h"

#include <stdint.h>

namespace kickos::esppin
{
    constexpr int LINE = kickos::esp32::irq::GPIO_IRQ;
    constexpr uint32_t BANKS = 2u;
    // "The enable bits in GPIO_PINn_INT_ENA [...] should be set to 1" (ESP32 TRM v5.8, Register 6.16): that
    // the status latches without them is not said, so it is not relied on.
    constexpr bool LATCHES_DISABLED = false;

    constexpr uintptr_t pin_of(uint32_t pin)
    {
        return kickos::esp32::reg::gpio::pin_reg(pin);
    }

    inline bool on_app_cpu()
    {
        return arch_irq_line_core(LINE) == 1;
    }

    // GPIO_PCPU_INT_REG and GPIO_PCPU_INT1_REG, or GPIO_ACPU_INT_REG and GPIO_ACPU_INT1_REG.
    inline uintptr_t cpu_int_of(uint32_t bank)
    {
        uintptr_t offset = 0x68u;
        if (on_app_cpu())
        {
            offset = 0x60u;
        }
        return kickos::esp32::mmap::GPIO_BASE + offset + bank * 0x14u;
    }

    // GPIO_STATUS_W1TC_REG and GPIO_STATUS1_W1TC_REG.
    constexpr uintptr_t status_clear_of(uint32_t bank)
    {
        return kickos::esp32::mmap::GPIO_BASE + 0x4Cu + bank * 0xCu;
    }

    inline uint32_t enable()
    {
        if (on_app_cpu())
        {
            return 1u << 13;
        }
        return 1u << 15;
    }
}

#include "esp_pin_irq.h"
