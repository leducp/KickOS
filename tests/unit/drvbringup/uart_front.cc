// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The UART class's choice (system/driver/front/uart_front.cc) between the image's engine and a
// service, over a board device table, a recording engine and a recording proxy: by name, the caller's
// window of the raw device, else its endpoint of that name; after the open, by the handle.

#include <kickos/driver/uart.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include "../../../system/driver/front/uart_engine.h"
#include "../../../system/driver/front/uart_proxy.h"

#include "window_fake.h"

#include <gtest/gtest.h>

#include <stdint.h>
#include <string>
#include <vector>

namespace
{
    constexpr uint16_t PLACE = 6u;
    constexpr int32_t ENGINE_RATE = 115200;
    constexpr int32_t SERVICE_RATE = 57603;
    constexpr kos_cap_t EP = 9u;

    alignas(16) unsigned char g_window[16];

    // The path the caller holds an endpoint of, nullptr for none.
    char const* g_endpoint = nullptr;

    // Each call that reached the engine or the proxy, in order.
    std::vector<std::string> g_calls;
    uint32_t g_opened_place = 0;
    std::string g_opened_device;
    struct kos_uart_config const* g_opened_cfg = nullptr;
    int32_t g_service_rc = SERVICE_RATE;

    using Calls = std::vector<std::string>;

    class UartFront : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            kickos::test::g_window = {PLACE, reinterpret_cast<uintptr_t>(g_window), sizeof(g_window),
                                      KOS_WINDOW_DEVICE, "/raw/uart2"};
            g_endpoint = nullptr;
            g_calls.clear();
            g_opened_place = 0;
            g_opened_device.clear();
            g_opened_cfg = nullptr;
            g_service_rc = SERVICE_RATE;
            uart_.regs = 0xDEAD0000u;
            uart_.ep = 0xDEADu;
            cfg_.stats = &stats_;
        }

        void expect_closed()
        {
            EXPECT_EQ(uart_.regs, 0u);
            EXPECT_EQ(uart_.ep, 0u);
        }

        struct kos_uart_stats stats_ = {};
        struct kos_uart uart_ = {};
        struct kos_uart_config cfg_ = {};
    };
}

namespace kickos::uart::engine
{
    int32_t open_window(struct kos_uart* u, uint32_t window, char const* device, struct kos_uart_config const* cfg)
    {
        g_calls.push_back("engine open");
        g_opened_place = window;
        g_opened_device = device;
        g_opened_cfg = cfg;
        *u = {};
        u->regs = 1u;
        return ENGINE_RATE;
    }

    uint32_t read(struct kos_uart*, unsigned char*, uint32_t)
    {
        g_calls.push_back("engine read");
        return 1u;
    }

    uint32_t write(struct kos_uart*, unsigned char const*, uint32_t)
    {
        g_calls.push_back("engine write");
        return 2u;
    }

    int32_t flush(struct kos_uart*)
    {
        g_calls.push_back("engine flush");
        return 0;
    }

    int32_t drained(struct kos_uart*)
    {
        g_calls.push_back("engine drained");
        return -KOS_EBUSY;
    }

    int32_t close(struct kos_uart* u)
    {
        if (u->regs != 0u)
        {
            g_calls.push_back("engine close");
        }
        u->regs = 0u;
        return 0;
    }
}

namespace kickos::uart::proxy
{
    int32_t open(struct kos_uart* u, kos_cap_t ep, struct kos_uart_config const* cfg)
    {
        g_calls.push_back("service open");
        g_opened_cfg = cfg;
        if (g_service_rc > 0)
        {
            u->ep = ep;
        }
        return g_service_rc;
    }

    int32_t read(struct kos_uart*, unsigned char*, uint32_t)
    {
        g_calls.push_back("service read");
        return -KOS_EACCES;
    }

    int32_t write(struct kos_uart*, unsigned char const*, uint32_t)
    {
        g_calls.push_back("service write");
        return -KOS_ECONNREFUSED;
    }

    int32_t flush(struct kos_uart*)
    {
        g_calls.push_back("service flush");
        return -KOS_EACCES;
    }

    int32_t drained(struct kos_uart*)
    {
        g_calls.push_back("service drained");
        return -KOS_EACCES;
    }
}

extern "C" kos_cap_t kos_grant_endpoint(char const* name)
{
    if (g_endpoint != nullptr and strcmp(name, g_endpoint) == 0)
    {
        return EP;
    }
    return KOS_CAP_NONE;
}

TEST_F(UartFront, a_name_opens_the_window_its_raw_device_is_granted_as)
{
    EXPECT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), ENGINE_RATE);
    EXPECT_EQ(g_opened_place, PLACE) << "the engine is handed the grant's place, never its address";
    EXPECT_EQ(g_opened_device, "/dev/uart0") << "the name, which picks the board row whose pins are routed";
    EXPECT_EQ(g_opened_cfg, &cfg_);
    EXPECT_EQ(uart_.ep, 0u);
}

TEST_F(UartFront, the_window_wins_over_an_endpoint_of_the_same_name)
{
    g_endpoint = "/dev/uart0";
    EXPECT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), ENGINE_RATE);
    EXPECT_EQ(g_calls, (Calls{"engine open"}));
}

TEST_F(UartFront, a_row_the_caller_holds_no_window_of_opens_its_endpoint)
{
    kickos::test::g_window.granted = "/raw/spi0";
    g_endpoint = "/dev/uart0";
    EXPECT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), SERVICE_RATE);
    EXPECT_EQ(g_calls, (Calls{"service open"}));
    EXPECT_EQ(g_opened_cfg, &cfg_);
    EXPECT_EQ(uart_.ep, EP);
    EXPECT_EQ(uart_.regs, 0u);
}

TEST_F(UartFront, a_served_uart_may_have_any_path)
{
    g_endpoint = "/svc/gps";
    EXPECT_EQ(kos_uart_open(&uart_, "/svc/gps", &cfg_), SERVICE_RATE);
    EXPECT_EQ(uart_.ep, EP);
}

TEST_F(UartFront, an_open_the_service_refuses_leaves_the_handle_closed)
{
    g_endpoint = "/svc/gps";
    g_service_rc = -KOS_EACCES;
    EXPECT_EQ(kos_uart_open(&uart_, "/svc/gps", &cfg_), -KOS_EACCES);
    expect_closed();
}

TEST_F(UartFront, a_name_no_row_carries_and_no_endpoint_has_is_refused)
{
    EXPECT_EQ(kos_uart_open(&uart_, "/dev/uart1", &cfg_), -KOS_ENOENT);
    expect_closed();
    EXPECT_TRUE(g_calls.empty());
}

TEST_F(UartFront, a_device_of_another_class_is_refused)
{
    EXPECT_EQ(kos_uart_open(&uart_, "/dev/spi0", &cfg_), -KOS_ENOENT);
    expect_closed();
    EXPECT_TRUE(g_calls.empty());
}

TEST_F(UartFront, a_row_the_caller_holds_neither_way_is_refused)
{
    kickos::test::g_window.granted = "/raw/spi0";
    EXPECT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), -KOS_EACCES);
    expect_closed();
    EXPECT_TRUE(g_calls.empty());
}

TEST_F(UartFront, a_malformed_config_is_refused_before_the_name_is_looked_up)
{
    cfg_.stats = nullptr;
    EXPECT_EQ(kos_uart_open(&uart_, "/dev/uart1", &cfg_), -KOS_EINVAL);
    expect_closed();
    g_endpoint = "/svc/gps";
    EXPECT_EQ(kos_uart_open(&uart_, "/svc/gps", &cfg_), -KOS_EINVAL);
    EXPECT_TRUE(g_calls.empty());
}

TEST_F(UartFront, a_null_argument_is_refused_before_anything_is_asked)
{
    EXPECT_EQ(kos_uart_open(nullptr, "/dev/uart0", &cfg_), -KOS_EINVAL);
    EXPECT_EQ(kos_uart_open(&uart_, nullptr, &cfg_), -KOS_EINVAL);
    EXPECT_EQ(kos_uart_open(&uart_, "/dev/uart0", nullptr), -KOS_EINVAL);
    EXPECT_TRUE(g_calls.empty());
}

TEST_F(UartFront, a_window_handle_makes_every_call_on_the_engine)
{
    ASSERT_EQ(kos_uart_open_window(&uart_, PLACE, "/raw/uart2", &cfg_), ENGINE_RATE);
    unsigned char b[4] = {};
    EXPECT_EQ(kos_uart_read(&uart_, b, sizeof(b)), 1);
    EXPECT_EQ(kos_uart_write(&uart_, b, sizeof(b)), 2);
    EXPECT_EQ(kos_uart_flush(&uart_), 0);
    EXPECT_EQ(kos_uart_drained(&uart_), -KOS_EBUSY);
    EXPECT_EQ(kos_uart_close(&uart_), 0);
    EXPECT_EQ(g_calls, (Calls{"engine open", "engine read", "engine write", "engine flush", "engine drained",
                              "engine close"}));
}

TEST_F(UartFront, a_served_handle_makes_every_call_on_the_service_and_its_close_none)
{
    g_endpoint = "/svc/gps";
    ASSERT_EQ(kos_uart_open(&uart_, "/svc/gps", &cfg_), SERVICE_RATE);
    unsigned char b[4] = {};
    EXPECT_EQ(kos_uart_read(&uart_, b, sizeof(b)), -KOS_EACCES);
    EXPECT_EQ(kos_uart_write(&uart_, b, sizeof(b)), -KOS_ECONNREFUSED);
    EXPECT_EQ(kos_uart_flush(&uart_), -KOS_EACCES);
    EXPECT_EQ(kos_uart_drained(&uart_), -KOS_EACCES);
    EXPECT_EQ(kos_uart_close(&uart_), 0);
    expect_closed();
    EXPECT_EQ(kos_uart_close(&uart_), 0);
    EXPECT_EQ(g_calls, (Calls{"service open", "service read", "service write", "service flush", "service drained"}));
}

TEST_F(UartFront, a_zeroed_handle_is_closed)
{
    struct kos_uart zeroed = {};
    EXPECT_EQ(kos_uart_close(&zeroed), 0);
    EXPECT_TRUE(g_calls.empty());
}

// No state outside the handle: one of each kind, open at once.
TEST_F(UartFront, a_second_open_of_the_other_kind_leaves_the_first_handle_as_it_was)
{
    g_endpoint = "/svc/gps";
    struct kos_uart own = {};
    ASSERT_EQ(kos_uart_open(&own, "/dev/uart0", &cfg_), ENGINE_RATE);
    ASSERT_EQ(kos_uart_open(&uart_, "/svc/gps", &cfg_), SERVICE_RATE);
    g_calls.clear();
    unsigned char b[1] = {};
    EXPECT_EQ(kos_uart_read(&own, b, 1u), 1);
    EXPECT_EQ(kos_uart_read(&uart_, b, 1u), -KOS_EACCES);
    EXPECT_EQ(g_calls, (Calls{"engine read", "service read"}));
}

// A handle opened again takes the new kind whole.
TEST_F(UartFront, a_handle_opened_again_keeps_nothing_of_the_first_open)
{
    g_endpoint = "/svc/gps";
    ASSERT_EQ(kos_uart_open(&uart_, "/svc/gps", &cfg_), SERVICE_RATE);
    ASSERT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), ENGINE_RATE);
    EXPECT_EQ(uart_.ep, 0u);
    ASSERT_EQ(kos_uart_open(&uart_, "/svc/gps", &cfg_), SERVICE_RATE);
    EXPECT_EQ(uart_.regs, 0u);
}
