// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What the ESP32-C6 has of its own in the pin interrupts of its family.

#include <kickos/chip_mmap.h>

#include "irq.h"
#include "regs/gpio.h"

#include <stdint.h>

namespace kickos::esppin
{
    constexpr int LINE = kickos::esp32c6::irq::GPIO_IRQ;
    constexpr uint32_t BANKS = 1u;
    // Read from two registers, no sentence says it: the status is what INT_TYPE detects, and INT_ENA
    // stands between it and the CPU (ESP32-C6 TRM v1.2, Registers 7.9 and 7.12).
    constexpr bool LATCHES_DISABLED = true;

    constexpr uintptr_t pin_of(uint32_t pin)
    {
        return kickos::esp32c6::reg::gpio::pin_reg(pin);
    }

    constexpr uintptr_t cpu_int_of(uint32_t)
    {
        return kickos::esp32c6::mmap::GPIO_BASE + 0x5Cu; // GPIO_PCPU_INT_REG
    }

    constexpr uintptr_t status_clear_of(uint32_t)
    {
        return kickos::esp32c6::mmap::GPIO_BASE + 0x4Cu; // GPIO_STATUS_W1TC_REG
    }

    constexpr uint32_t enable()
    {
        return 1u << 13;
    }
}

#include "esp_pin_irq.h"
