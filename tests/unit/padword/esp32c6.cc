// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The ESP32-C6's pin word (TRM v1.2, Registers 7.13 to 7.20), by the suite both parts share.

#define KICKOS_CHIP_MMAP_H
#define KICKOS_CHIP_LIMITS_H
#define KICKOS_PIN_INPUT_SIGNALS 6, 7, 9, 10,
#define KICKOS_PIN_DIRECT_INPUTS {17, 0, 6},
#include <stdint.h>
namespace kickos::esp32c6::mmap
{
    constexpr uintptr_t GPIO_BASE = 0x60091000u;
    constexpr uintptr_t IO_MUX_BASE = 0x60090000u;
}

#include "arch/riscv/chip/esp32c6/pinmux.h"

namespace kickos::test::esp
{
    using Chip = kickos::esp32c6::pinmux::Chip;
    constexpr uint32_t GPIO_FUNCTION = 1u << 12;
    constexpr uint32_t DRIVES = 1u << 23; // the arm of the output signal
    constexpr uint32_t PLAIN_GPIO = GPIO_FUNCTION | DRIVES | (128u << 24);
    constexpr uint32_t SIMPLE = 128u;
    constexpr uint32_t UART1_TX = 9u;
    constexpr uint32_t UART1_RX = 9u;
    constexpr uint32_t UART0_RX = 6u;
    constexpr uint32_t DIRECT_RX_PIN = 17u;
    constexpr uintptr_t IN_SEL = 0x60091154u;
    constexpr uintptr_t OUT_SEL = 0x60091554u;
    constexpr uintptr_t PIN_REG = 0x60091074u;
    constexpr uintptr_t PAD_18 = 0x6009004Cu;
    constexpr uintptr_t ENABLE_W1TC = kickos::esp32c6::mmap::GPIO_BASE + 0x28u;
}

#include "esp_suite.h"
