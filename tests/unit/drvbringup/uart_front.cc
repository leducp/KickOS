// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The UART class's open by name (system/driver/front/uart_front.cc) over a board device table
// and a recording engine: the name finds the raw device, the caller's grant of that device finds
// the window, and the engine is handed that window's place and the raw path.

#include <kickos/driver/uart.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include "window_fake.h"

#include <gtest/gtest.h>

#include <stdint.h>
#include <string>

namespace
{
    constexpr uint16_t PLACE = 6u;
    constexpr int32_t ENGINE_RATE = 115200;

    alignas(16) unsigned char g_window[16];

    uint32_t g_opens = 0;
    uint32_t g_opened_place = 0;
    std::string g_opened_device;
    struct kos_uart_config const* g_opened_cfg = nullptr;

    class UartFront : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            kickos::test::g_window = {PLACE, reinterpret_cast<uintptr_t>(g_window), sizeof(g_window),
                                      KOS_WINDOW_DEVICE, "/raw/uart2"};
            g_opens = 0;
            g_opened_place = 0;
            g_opened_device.clear();
            g_opened_cfg = nullptr;
            uart_.regs = 0xDEAD0000u;
        }

        struct kos_uart uart_ = {};
        struct kos_uart_config cfg_ = {};
    };
}

extern "C"
{
    int32_t kos_uart_open_window(struct kos_uart*, uint32_t window, char const* device,
                                 struct kos_uart_config const* cfg)
    {
        g_opens++;
        g_opened_place = window;
        g_opened_device = device;
        g_opened_cfg = cfg;
        return ENGINE_RATE;
    }
}

TEST_F(UartFront, a_name_opens_the_window_its_raw_device_is_granted_as)
{
    EXPECT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), ENGINE_RATE);
    EXPECT_EQ(g_opened_place, PLACE) << "the engine is handed the grant's place, never its address";
    EXPECT_EQ(g_opened_device, "/dev/uart0") << "the name, which picks the board row whose pins are routed";
    EXPECT_EQ(g_opened_cfg, &cfg_);
}

TEST_F(UartFront, a_name_no_board_device_carries_is_refused)
{
    EXPECT_EQ(kos_uart_open(&uart_, "/dev/uart1", &cfg_), -KOS_ENOENT);
    EXPECT_EQ(uart_.regs, 0u);
    EXPECT_EQ(g_opens, 0u);
}

TEST_F(UartFront, a_device_of_another_class_is_refused)
{
    EXPECT_EQ(kos_uart_open(&uart_, "/dev/spi0", &cfg_), -KOS_ENOENT);
    EXPECT_EQ(uart_.regs, 0u);
    EXPECT_EQ(g_opens, 0u);
}

TEST_F(UartFront, a_device_the_caller_holds_no_grant_of_is_refused)
{
    kickos::test::g_window.granted = "/raw/spi0";
    EXPECT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), -KOS_EACCES);
    EXPECT_EQ(uart_.regs, 0u);
    EXPECT_EQ(g_opens, 0u);
}

TEST_F(UartFront, a_null_argument_is_refused_before_anything_is_asked)
{
    EXPECT_EQ(kos_uart_open(nullptr, "/dev/uart0", &cfg_), -KOS_EINVAL);
    EXPECT_EQ(kos_uart_open(&uart_, nullptr, &cfg_), -KOS_EINVAL);
    EXPECT_EQ(kos_uart_open(&uart_, "/dev/uart0", nullptr), -KOS_EINVAL);
    EXPECT_EQ(g_opens, 0u);
}
