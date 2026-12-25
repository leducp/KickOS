// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The ESP32's pin word (TRM v5.8, Registers 6.30 to 6.34), by the suite both parts share.

#define KICKOS_CHIP_MMAP_H
#define KICKOS_CHIP_LIMITS_H
#define KICKOS_PIN_INPUT_SIGNALS 14, 15, 17, 18, 198, 199,
#define KICKOS_PIN_DIRECT_INPUTS {3, 0, 14}, {9, 4, 17},
#include <stdint.h>
namespace kickos::esp32::mmap
{
    constexpr uintptr_t GPIO_BASE = 0x3FF44000u;
    constexpr uintptr_t IO_MUX_BASE = 0x3FF49000u;
    constexpr uintptr_t RTC_CNTL_BASE = 0x3FF48000u;
}

#include "arch/xtensa/chip/esp32/pinmux.h"

namespace kickos::test::esp
{
    using Chip = kickos::esp32::pinmux::Chip;
    constexpr uint32_t GPIO_FUNCTION = 2u << 12;
    constexpr uint32_t DRIVES = 1u << 15; // the arm of the output signal
    constexpr uint32_t PLAIN_GPIO = GPIO_FUNCTION;
    constexpr uint32_t SIMPLE = 256u;
    constexpr uint32_t UART1_TX = 17u;
    constexpr uint32_t UART1_RX = 17u;
    constexpr uint32_t UART0_RX = 14u;
    constexpr uint32_t DIRECT_RX_PIN = 3u;
    constexpr uintptr_t IN_SEL = 0x3FF44130u;
    constexpr uintptr_t OUT_SEL = 0x3FF44530u;
    constexpr uintptr_t PIN_REG = 0x3FF44088u;
    constexpr uintptr_t PAD_18 = 0x3FF49070u;
    constexpr uintptr_t ENABLE_W1TC = kickos::esp32::mmap::GPIO_BASE + 0x28u;
}

#include "esp_suite.h"

namespace kickos::test::esp
{
    // RTCIO_TOUCH_PAD7_REG, whose reset value has the pull-down on (Register 6.53).
    constexpr uintptr_t TOUCH_PAD7 = 0x3FF484B0u;
    constexpr uint32_t TOUCH_RESET = 0x52000000u;

    TEST_F(EspPadWord, an_rtc_pad_takes_its_pulls_and_drive_in_its_rtc_register_too)
    {
        File::file[TOUCH_PAD7] = TOUCH_RESET;
        write(27u, PLAIN_GPIO | FUN_WPU | (3u << 10));
        EXPECT_EQ(File::file[TOUCH_PAD7], 0x6A000000u);
        write(27u, PLAIN_GPIO | (1u << 7));
        EXPECT_EQ(File::file[TOUCH_PAD7], 0x12000000u);
        write(27u, PLAIN_GPIO);
        EXPECT_EQ(File::file[TOUCH_PAD7], 0x02000000u);
    }

    TEST_F(EspPadWord, the_two_crystal_pads_share_one_register)
    {
        write(33u, PLAIN_GPIO | FUN_WPU);
        write(32u, PLAIN_GPIO | (1u << 7) | (2u << 10));
        EXPECT_EQ(File::file[0x3FF4848Cu], (1u << 27) | (1u << 23) | (2u << 25));
    }

    TEST_F(EspPadWord, a_pad_with_no_driver_takes_no_output_signal)
    {
        write(33u, GPIO_FUNCTION | DRIVES | (UART1_TX << 24));
        EXPECT_EQ(pm::refusal<Chip>(34u, GPIO_FUNCTION | DRIVES | (UART1_TX << 24)), -KOS_EINVAL);
        write(34u, PLAIN_GPIO | hears(UART1_RX));
        EXPECT_EQ(File::file[in_sel(UART1_RX)], ROUTED | 34u);
        EXPECT_EQ(File::file.count(out_sel(34u)), 0u);
    }

    TEST_F(EspPadWord, a_pad_with_no_rtc_function_reaches_no_rtc_register)
    {
        write(PIN, PLAIN_GPIO | FUN_WPU);
        for (auto const& reg : File::file)
        {
            EXPECT_FALSE(reg.first >= 0x3FF48000u and reg.first < 0x3FF49000u);
        }
    }
}
