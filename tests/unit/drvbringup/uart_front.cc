// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The UART class's two ways to a UART, over a board device table, a recording engine and a service of
// one answer: kos_uart_open reaches the engine alone, kos_uart_connect the service alone, and the calls
// after them go where the handle was opened.

#include <kickos/driver/uart.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <kickos/driver/served.h>

#include "../../../system/driver/front/uart_engine.h"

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

    // The path the caller has a use of, nullptr for none, and what a lookup of any other answers.
    char const* g_used = nullptr;
    int32_t g_unused_rc = -KOS_ENOENT;

    // Each call that reached the engine or the service, in order.
    std::vector<std::string> g_calls;
    uint32_t g_opened_place = 0;
    std::string g_opened_device;
    struct kos_uart_config const* g_opened_cfg = nullptr;
    struct kos_uart_config g_opened_with = {};
    struct kos_uart_req g_asked = {};
    int32_t g_service_rc = SERVICE_RATE;
    int32_t g_close_rc = 0;
    int32_t g_engine_rc = ENGINE_RATE;

    using Calls = std::vector<std::string>;

    class UartFront : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            kickos::test::g_window = {PLACE, reinterpret_cast<uintptr_t>(g_window), sizeof(g_window),
                                      KOS_WINDOW_DEVICE, "/raw/uart2"};
            g_used = nullptr;
            g_unused_rc = -KOS_ENOENT;
            g_calls.clear();
            g_opened_place = 0;
            g_opened_device.clear();
            g_opened_cfg = nullptr;
            g_service_rc = SERVICE_RATE;
            g_close_rc = 0;
            g_engine_rc = ENGINE_RATE;
            uart_.calls = reinterpret_cast<struct kos_uart_calls const*>(g_window);
            uart_.regs = 0xDEAD0000u;
            uart_.ep = 0xDEADu;
            cfg_.stats = &stats_;
        }

        void expect_closed()
        {
            EXPECT_EQ(uart_.calls, nullptr);
            EXPECT_EQ(uart_.regs, 0u);
            EXPECT_EQ(uart_.ep, 0u);
            g_calls.clear();
            unsigned char b[1] = {};
            EXPECT_EQ(kos_uart_read(&uart_, b, 1u), -KOS_EBADF);
            EXPECT_EQ(kos_uart_write(&uart_, b, 1u), -KOS_EBADF);
            EXPECT_EQ(kos_uart_flush(&uart_), -KOS_EBADF);
            EXPECT_EQ(kos_uart_drained(&uart_), -KOS_EBADF);
            EXPECT_EQ(kos_uart_close(&uart_), 0);
            EXPECT_TRUE(g_calls.empty()) << "a closed handle reaches neither side";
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
        g_opened_with = *cfg;
        *u = {};
        if (g_engine_rc > 0)
        {
            u->regs = 1u;
        }
        return g_engine_rc;
    }

    int32_t read(struct kos_uart*, unsigned char*, uint32_t)
    {
        g_calls.push_back("engine read");
        return 1;
    }

    int32_t write(struct kos_uart*, unsigned char const*, uint32_t)
    {
        g_calls.push_back("engine write");
        return 2;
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

    int32_t close(struct kos_uart*)
    {
        g_calls.push_back("engine close");
        return g_close_rc;
    }
}

namespace kickos::driver
{
    int32_t served_endpoint(char const* path)
    {
        if (g_used != nullptr and strcmp(path, g_used) == 0)
        {
            return static_cast<int32_t>(EP);
        }
        return g_unused_rc;
    }
}

// The service answers a CONFIGURE with g_service_rc and refuses every other request.
extern "C" int32_t kos_call(kos_cap_t ep, void* buf, size_t, size_t, kos_monotonic_t)
{
    EXPECT_EQ(ep, EP);
    struct kos_uart_req req;
    memcpy(&req, buf, sizeof(req));
    char const* const names[] = {"service configure", "service write", "service read", "service stats",
                                 "service mode", "service drain"};
    g_calls.push_back(names[req.op]);
    struct kos_uart_rsp rsp = {};
    rsp.status = -KOS_EACCES;
    if (req.op == KOS_UART_CONFIGURE)
    {
        g_asked = req;
        rsp.status = 0;
        rsp.len = sizeof(uint32_t);
        if (g_service_rc < 0)
        {
            rsp.status = g_service_rc;
        }
    }
    memcpy(buf, &rsp, sizeof(rsp));
    memcpy(static_cast<unsigned char*>(buf) + sizeof(rsp), &g_service_rc, sizeof(g_service_rc));
    return static_cast<int32_t>(sizeof(rsp) + sizeof(g_service_rc));
}

TEST_F(UartFront, a_name_opens_the_window_its_raw_device_is_granted_as)
{
    EXPECT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), ENGINE_RATE);
    EXPECT_EQ(g_opened_place, PLACE) << "the engine is handed the grant's place, never its address";
    EXPECT_EQ(g_opened_device, "/dev/uart0") << "the name, which picks the board row whose pins are routed";
    EXPECT_EQ(g_opened_cfg, &cfg_);
}

TEST_F(UartFront, an_open_never_reaches_a_service)
{
    g_used = "/dev/uart0";
    kickos::test::g_window.granted = "/raw/spi0";
    EXPECT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), -KOS_EACCES) << "a UART the task is served alone";
    EXPECT_TRUE(g_calls.empty());
    expect_closed();
    g_used = "/svc/gps";
    EXPECT_EQ(kos_uart_open(&uart_, "/svc/gps", &cfg_), -KOS_ENOENT);
    EXPECT_TRUE(g_calls.empty());
    expect_closed();
}

TEST_F(UartFront, a_connect_never_reaches_a_window)
{
    g_unused_rc = -KOS_EACCES;
    EXPECT_EQ(kos_uart_connect(&uart_, "/dev/uart0", &cfg_), -KOS_EACCES) << "a UART the task drives itself";
    EXPECT_TRUE(g_calls.empty());
    expect_closed();
    g_unused_rc = -KOS_ENOENT;
    EXPECT_EQ(kos_uart_connect(&uart_, "/dev/uart0", &cfg_), -KOS_ENOENT);
    EXPECT_TRUE(g_calls.empty());
    expect_closed();
}

TEST_F(UartFront, a_task_with_both_ways_to_one_name_gets_the_one_it_asks_for)
{
    g_used = "/dev/uart0";
    EXPECT_EQ(kos_uart_connect(&uart_, "/dev/uart0", &cfg_), SERVICE_RATE);
    struct kos_uart own = {};
    EXPECT_EQ(kos_uart_open(&own, "/dev/uart0", &cfg_), ENGINE_RATE);
    EXPECT_EQ(g_calls, (Calls{"service configure", "engine open"}));
}

TEST_F(UartFront, a_connect_asks_the_service_for_the_setting)
{
    g_used = "/svc/gps";
    cfg_.baud = 57600u;
    cfg_.data_bits = 7u;
    cfg_.parity = KOS_UART_PARITY_EVEN;
    cfg_.stop_bits = 2u;
    EXPECT_EQ(kos_uart_connect(&uart_, "/svc/gps", &cfg_), SERVICE_RATE);
    EXPECT_EQ(g_asked.baud, 57600u);
    EXPECT_EQ(g_asked.data_bits, 7u);
    EXPECT_EQ(g_asked.parity, KOS_UART_PARITY_EVEN);
    EXPECT_EQ(g_asked.stop_bits, 2u);
}

TEST_F(UartFront, a_refused_open_or_connect_leaves_the_handle_closed)
{
    g_used = "/svc/gps";
    g_service_rc = -KOS_EACCES;
    EXPECT_EQ(kos_uart_connect(&uart_, "/svc/gps", &cfg_), -KOS_EACCES);
    expect_closed();
    uart_.regs = 0xDEAD0000u;
    g_engine_rc = -KOS_EIO;
    EXPECT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), -KOS_EIO);
    expect_closed();
}

TEST_F(UartFront, a_name_no_row_of_the_class_carries_is_refused)
{
    EXPECT_EQ(kos_uart_open(&uart_, "/dev/uart1", &cfg_), -KOS_ENOENT);
    EXPECT_EQ(kos_uart_open(&uart_, "/dev/spi0", &cfg_), -KOS_ENOENT) << "a device of another class";
    EXPECT_TRUE(g_calls.empty());
    expect_closed();
}

TEST_F(UartFront, an_open_with_no_counters_gives_the_engine_a_place_to_count)
{
    cfg_.stats = nullptr;
    cfg_.baud = 57600u;
    ASSERT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), ENGINE_RATE);
    EXPECT_NE(g_opened_with.stats, nullptr);
    EXPECT_EQ(g_opened_with.baud, 57600u);
    EXPECT_EQ(cfg_.stats, nullptr) << "the caller's own config was written";
}

TEST_F(UartFront, a_malformed_config_is_refused_before_the_name_is_looked_up)
{
    cfg_.rsv = 1u;
    EXPECT_EQ(kos_uart_open(&uart_, "/dev/uart1", &cfg_), -KOS_EINVAL);
    expect_closed();
    EXPECT_EQ(kos_uart_connect(&uart_, "/svc/gps", &cfg_), -KOS_EINVAL);
    expect_closed();
}

TEST_F(UartFront, a_null_argument_is_refused_before_anything_is_asked)
{
    EXPECT_EQ(kos_uart_open(nullptr, "/dev/uart0", &cfg_), -KOS_EINVAL);
    EXPECT_EQ(kos_uart_open(&uart_, nullptr, &cfg_), -KOS_EINVAL);
    EXPECT_EQ(kos_uart_open(&uart_, "/dev/uart0", nullptr), -KOS_EINVAL);
    EXPECT_EQ(kos_uart_open_window(nullptr, PLACE, "/raw/uart2", &cfg_), -KOS_EINVAL);
    EXPECT_EQ(kos_uart_open_window(&uart_, PLACE, "/raw/uart2", nullptr), -KOS_EINVAL);
    EXPECT_EQ(kos_uart_connect(nullptr, "/svc/gps", &cfg_), -KOS_EINVAL);
    EXPECT_EQ(kos_uart_connect(&uart_, nullptr, &cfg_), -KOS_EINVAL);
    EXPECT_EQ(kos_uart_connect(&uart_, "/svc/gps", nullptr), -KOS_EINVAL);
    unsigned char b[1] = {};
    EXPECT_EQ(kos_uart_read(nullptr, b, 1u), -KOS_EINVAL);
    EXPECT_EQ(kos_uart_write(nullptr, b, 1u), -KOS_EINVAL);
    EXPECT_EQ(kos_uart_flush(nullptr), -KOS_EINVAL);
    EXPECT_EQ(kos_uart_drained(nullptr), -KOS_EINVAL);
    EXPECT_EQ(kos_uart_close(nullptr), -KOS_EINVAL);
    EXPECT_TRUE(g_calls.empty());
}

TEST_F(UartFront, an_own_uart_makes_every_call_on_the_engine)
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
    expect_closed();
}

TEST_F(UartFront, a_close_the_engine_refuses_leaves_the_handle_open)
{
    ASSERT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), ENGINE_RATE);
    g_close_rc = -KOS_EPERM;
    EXPECT_EQ(kos_uart_close(&uart_), -KOS_EPERM);
    g_close_rc = 0;
    g_calls.clear();
    EXPECT_EQ(kos_uart_close(&uart_), 0);
    EXPECT_EQ(g_calls, (Calls{"engine close"})) << "retried";
    expect_closed();
}

TEST_F(UartFront, a_served_uart_makes_every_call_on_the_service_and_its_close_none)
{
    g_used = "/svc/gps";
    ASSERT_EQ(kos_uart_connect(&uart_, "/svc/gps", &cfg_), SERVICE_RATE);
    unsigned char b[4] = {};
    EXPECT_EQ(kos_uart_read(&uart_, b, sizeof(b)), -KOS_EACCES);
    EXPECT_EQ(kos_uart_write(&uart_, b, sizeof(b)), -KOS_EACCES);
    EXPECT_EQ(kos_uart_flush(&uart_), -KOS_EACCES);
    EXPECT_EQ(kos_uart_drained(&uart_), -KOS_EACCES);
    EXPECT_EQ(kos_uart_close(&uart_), 0);
    EXPECT_EQ(g_calls, (Calls{"service configure", "service read", "service write", "service drain",
                              "service drain"}));
    expect_closed();
}

TEST_F(UartFront, a_zeroed_handle_is_closed)
{
    uart_ = {};
    expect_closed();
}

// No state outside the handle: one of each kind, open at once.
TEST_F(UartFront, a_second_open_of_the_other_kind_leaves_the_first_handle_as_it_was)
{
    g_used = "/svc/gps";
    struct kos_uart own = {};
    ASSERT_EQ(kos_uart_open(&own, "/dev/uart0", &cfg_), ENGINE_RATE);
    ASSERT_EQ(kos_uart_connect(&uart_, "/svc/gps", &cfg_), SERVICE_RATE);
    g_calls.clear();
    unsigned char b[1] = {};
    EXPECT_EQ(kos_uart_read(&own, b, 1u), 1);
    EXPECT_EQ(kos_uart_read(&uart_, b, 1u), -KOS_EACCES);
    EXPECT_EQ(g_calls, (Calls{"engine read", "service read"}));
}

TEST_F(UartFront, a_handle_opened_again_keeps_nothing_of_the_first_open)
{
    g_used = "/svc/gps";
    ASSERT_EQ(kos_uart_connect(&uart_, "/svc/gps", &cfg_), SERVICE_RATE);
    ASSERT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), ENGINE_RATE);
    EXPECT_EQ(uart_.ep, 0u);
    ASSERT_EQ(kos_uart_connect(&uart_, "/svc/gps", &cfg_), SERVICE_RATE);
    EXPECT_EQ(uart_.regs, 0u);
}
