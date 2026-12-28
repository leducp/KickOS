// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The SPI class's two ways to a bus, over a board device table, a recording engine and a service that
// answers a rate: kos_spi_bus_open reaches the engine alone, kos_spi_bus_connect the service alone, and
// the calls after them go where the bus was opened.

#include <kickos/driver/spi.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <kickos/driver/served.h>
#include <kickos/sys/bus.h>

#include "../../../system/driver/front/spi_engine.h"

#include "window_fake.h"

#include <gtest/gtest.h>

#include <stdint.h>
#include <string>
#include <vector>

namespace
{
    constexpr uint16_t PLACE = 6u;
    constexpr int32_t ENGINE_RATE = 961538;
    constexpr int32_t SERVICE_RATE = 1000000;
    constexpr kos_cap_t EP = 9u;

    alignas(16) unsigned char g_window[16];

    // The path the caller has a use of, nullptr for none, and what a lookup of any other answers.
    char const* g_used = nullptr;
    int32_t g_unused_rc = -KOS_ENOENT;

    // Each call that reached the engine or the service, in order.
    std::vector<std::string> g_calls;
    uint32_t g_opened_place = 0;
    std::string g_opened_device;
    struct kos_spi_bus_config const* g_opened_cfg = nullptr;
    kos_cap_t g_called_ep = 0u;
    int32_t g_engine_rc = 0;
    int32_t g_close_rc = 0;

    using Calls = std::vector<std::string>;

    class SpiFront : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            kickos::test::g_window = {PLACE, reinterpret_cast<uintptr_t>(g_window), sizeof(g_window),
                                      KOS_WINDOW_DEVICE, "/raw/spi0"};
            g_used = nullptr;
            g_unused_rc = -KOS_ENOENT;
            g_calls.clear();
            g_opened_place = 0;
            g_opened_device.clear();
            g_opened_cfg = nullptr;
            g_called_ep = 0u;
            g_engine_rc = 0;
            g_close_rc = 0;
            bus_.calls = reinterpret_cast<struct kos_spi_calls const*>(g_window);
            bus_.regs = 0xDEAD0000u;
            bus_.ep = 0xDEADu;
            bus_.board = this;
            device_cfg_.hz = 1000000u;
        }

        void expect_closed()
        {
            EXPECT_EQ(bus_.calls, nullptr);
            EXPECT_EQ(bus_.regs, 0u);
            EXPECT_EQ(bus_.ep, 0u);
            EXPECT_EQ(bus_.board, nullptr);
            g_calls.clear();
            struct kos_spi_device on_closed = {};
            on_closed.bus = &bus_;
            EXPECT_EQ(transfer(&on_closed), -KOS_EINVAL);
            EXPECT_EQ(kos_spi_device_open(&on_closed, &bus_, &device_cfg_), -KOS_EINVAL);
            EXPECT_EQ(kos_spi_bus_close(&bus_), 0);
            EXPECT_TRUE(g_calls.empty()) << "a closed handle reaches neither side";
        }

        int32_t transfer(struct kos_spi_device* d)
        {
            unsigned char buf[3] = {};
            struct kos_bus_seg const seg = {sizeof(buf), 0u, 0u};
            return kos_spi_transfer(d, &seg, 1u, buf, sizeof(buf));
        }

        struct kos_spi_bus bus_ = {};
        struct kos_spi_device dev_ = {};
        struct kos_spi_bus_config cfg_ = {};
        struct kos_spi_device_config device_cfg_ = {};
    };
}

namespace kickos::spi::engine
{
    int32_t bus_open_window(struct kos_spi_bus* b, uint32_t window, char const* device,
                            struct kos_spi_bus_config const* cfg)
    {
        g_calls.push_back("engine open");
        g_opened_place = window;
        g_opened_device = device;
        g_opened_cfg = cfg;
        if (g_engine_rc == 0)
        {
            b->regs = 1u;
            b->window = static_cast<uint16_t>(window);
        }
        return g_engine_rc;
    }

    int32_t device_open(struct kos_spi_device* d, struct kos_spi_bus* b, struct kos_spi_device_config const*)
    {
        g_calls.push_back("engine device");
        d->bus = b;
        return ENGINE_RATE;
    }

    int32_t transfer(struct kos_spi_device*, struct kos_bus_seg const*, uint8_t, unsigned char*, uint32_t len)
    {
        g_calls.push_back("engine transfer");
        return static_cast<int32_t>(len);
    }

    int32_t bus_close(struct kos_spi_bus*)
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

// The service: a rate for a CONFIG, and dead by the first transfer.
extern "C" int32_t kos_call(kos_cap_t ep, void* buf, size_t, size_t, kos_monotonic_t)
{
    g_called_ep = ep;
    struct kos_bus_req req;
    memcpy(&req, buf, sizeof(req));
    if (req.op != KOS_BUS_OP_CONFIG)
    {
        g_calls.push_back("service transfer");
        return -KOS_ECONNREFUSED;
    }
    g_calls.push_back("service device");
    struct kos_bus_rsp const rsp = {0, sizeof(SERVICE_RATE)};
    memcpy(buf, &rsp, sizeof(rsp));
    memcpy(static_cast<unsigned char*>(buf) + sizeof(rsp), &SERVICE_RATE, sizeof(SERVICE_RATE));
    return static_cast<int32_t>(sizeof(rsp) + sizeof(SERVICE_RATE));
}

TEST_F(SpiFront, a_name_opens_the_window_its_raw_device_is_granted_as)
{
    EXPECT_EQ(kos_spi_bus_open(&bus_, "/dev/spi0", &cfg_), 0);
    EXPECT_EQ(g_opened_place, PLACE) << "the engine is handed the grant's place, never its address";
    EXPECT_EQ(g_opened_device, "/raw/spi0");
    EXPECT_EQ(g_opened_cfg, &cfg_);
}

TEST_F(SpiFront, an_open_never_reaches_a_service)
{
    g_used = "/dev/spi0";
    kickos::test::g_window.granted = "/raw/uart2";
    EXPECT_EQ(kos_spi_bus_open(&bus_, "/dev/spi0", &cfg_), -KOS_EACCES) << "a bus the task is served alone";
    EXPECT_TRUE(g_calls.empty());
    expect_closed();
    g_used = "/svc/sensors";
    EXPECT_EQ(kos_spi_bus_open(&bus_, "/svc/sensors", &cfg_), -KOS_ENOENT);
    EXPECT_TRUE(g_calls.empty());
    expect_closed();
}

TEST_F(SpiFront, a_connect_never_reaches_a_window)
{
    g_unused_rc = -KOS_EACCES;
    EXPECT_EQ(kos_spi_bus_connect(&bus_, "/dev/spi0"), -KOS_EACCES) << "a bus the task drives itself";
    EXPECT_TRUE(g_calls.empty());
    expect_closed();
    g_unused_rc = -KOS_ENOENT;
    EXPECT_EQ(kos_spi_bus_connect(&bus_, "/dev/spi0"), -KOS_ENOENT);
    EXPECT_TRUE(g_calls.empty());
    expect_closed();
}

TEST_F(SpiFront, a_task_with_both_ways_to_one_name_gets_the_one_it_asks_for)
{
    g_used = "/dev/spi0";
    ASSERT_EQ(kos_spi_bus_connect(&bus_, "/dev/spi0"), 0);
    EXPECT_TRUE(g_calls.empty()) << "the connect sends nothing";
    EXPECT_EQ(kos_spi_device_open(&dev_, &bus_, &device_cfg_), SERVICE_RATE);
    struct kos_spi_bus own = {};
    struct kos_spi_device on_own = {};
    ASSERT_EQ(kos_spi_bus_open(&own, "/dev/spi0", &cfg_), 0);
    EXPECT_EQ(kos_spi_device_open(&on_own, &own, &device_cfg_), ENGINE_RATE);
    EXPECT_EQ(g_calls, (Calls{"service device", "engine open", "engine device"}));
}

TEST_F(SpiFront, an_open_the_engine_refuses_leaves_the_handle_closed)
{
    g_used = "/dev/spi0";
    g_engine_rc = -KOS_EIO;
    EXPECT_EQ(kos_spi_bus_open(&bus_, "/dev/spi0", &cfg_), -KOS_EIO);
    EXPECT_EQ(g_calls, (Calls{"engine open"}));
    expect_closed();
    bus_.regs = 0xDEAD0000u;
    EXPECT_EQ(kos_spi_bus_open_window(&bus_, PLACE, "/raw/spi0", &cfg_), -KOS_EIO);
    expect_closed();
}

TEST_F(SpiFront, a_name_no_row_of_the_class_carries_is_refused)
{
    EXPECT_EQ(kos_spi_bus_open(&bus_, "/dev/spi1", &cfg_), -KOS_ENOENT);
    kickos::test::g_window.granted = "/raw/uart2";
    EXPECT_EQ(kos_spi_bus_open(&bus_, "/dev/uart0", &cfg_), -KOS_ENOENT) << "a device of another class";
    EXPECT_TRUE(g_calls.empty());
    expect_closed();
}

TEST_F(SpiFront, a_null_argument_is_refused_before_anything_is_asked)
{
    EXPECT_EQ(kos_spi_bus_open(nullptr, "/dev/spi0", &cfg_), -KOS_EINVAL);
    EXPECT_EQ(kos_spi_bus_open(&bus_, nullptr, &cfg_), -KOS_EINVAL);
    EXPECT_EQ(kos_spi_bus_open(&bus_, "/dev/spi0", nullptr), -KOS_EINVAL);
    EXPECT_EQ(kos_spi_bus_open_window(nullptr, PLACE, "/raw/spi0", &cfg_), -KOS_EINVAL);
    EXPECT_EQ(kos_spi_bus_open_window(&bus_, PLACE, "/raw/spi0", nullptr), -KOS_EINVAL);
    EXPECT_EQ(kos_spi_bus_connect(nullptr, "/dev/spi0"), -KOS_EINVAL);
    EXPECT_EQ(kos_spi_bus_connect(&bus_, nullptr), -KOS_EINVAL);
    EXPECT_TRUE(g_calls.empty());
}

TEST_F(SpiFront, an_own_bus_makes_every_call_on_the_engine)
{
    ASSERT_EQ(kos_spi_bus_open_window(&bus_, PLACE, "/raw/spi0", &cfg_), 0);
    EXPECT_EQ(kos_spi_device_open(&dev_, &bus_, &device_cfg_), ENGINE_RATE);
    EXPECT_EQ(transfer(&dev_), 3);
    EXPECT_EQ(kos_spi_bus_close(&bus_), 0);
    EXPECT_EQ(g_calls, (Calls{"engine open", "engine device", "engine transfer", "engine close"}));
    expect_closed();
}

TEST_F(SpiFront, a_close_the_engine_refuses_leaves_the_handle_open)
{
    ASSERT_EQ(kos_spi_bus_open(&bus_, "/dev/spi0", &cfg_), 0);
    g_close_rc = -KOS_EPERM;
    EXPECT_EQ(kos_spi_bus_close(&bus_), -KOS_EPERM);
    g_close_rc = 0;
    g_calls.clear();
    EXPECT_EQ(kos_spi_bus_close(&bus_), 0);
    EXPECT_EQ(g_calls, (Calls{"engine close"})) << "retried";
    expect_closed();
}

TEST_F(SpiFront, a_served_bus_makes_every_call_on_the_service_and_its_close_none)
{
    g_used = "/svc/sensors";
    ASSERT_EQ(kos_spi_bus_connect(&bus_, "/svc/sensors"), 0);
    EXPECT_EQ(kos_spi_device_open(&dev_, &bus_, &device_cfg_), SERVICE_RATE);
    EXPECT_EQ(transfer(&dev_), -KOS_ECONNREFUSED);
    EXPECT_EQ(g_called_ep, EP);
    EXPECT_EQ(kos_spi_bus_close(&bus_), 0);
    EXPECT_EQ(g_calls, (Calls{"service device", "service transfer"}));
    expect_closed();
}

TEST_F(SpiFront, a_zeroed_handle_is_closed)
{
    bus_ = {};
    expect_closed();
    struct kos_spi_device on_none = {};
    EXPECT_EQ(transfer(&on_none), -KOS_EINVAL) << "a device on no bus";
    EXPECT_EQ(kos_spi_device_open(&on_none, nullptr, &device_cfg_), -KOS_EINVAL);
}

// No state outside the handles: one bus of each kind, open at once.
TEST_F(SpiFront, two_buses_of_both_kinds_are_used_in_turn)
{
    g_used = "/svc/sensors";
    struct kos_spi_bus own = {};
    struct kos_spi_device on_own = {};
    ASSERT_EQ(kos_spi_bus_open(&own, "/dev/spi0", &cfg_), 0);
    ASSERT_EQ(kos_spi_bus_connect(&bus_, "/svc/sensors"), 0);
    ASSERT_EQ(kos_spi_device_open(&on_own, &own, &device_cfg_), ENGINE_RATE);
    ASSERT_EQ(kos_spi_device_open(&dev_, &bus_, &device_cfg_), SERVICE_RATE);
    g_calls.clear();
    EXPECT_EQ(transfer(&on_own), 3);
    EXPECT_EQ(transfer(&dev_), -KOS_ECONNREFUSED);
    EXPECT_EQ(transfer(&on_own), 3);
    EXPECT_EQ(kos_spi_bus_close(&bus_), 0);
    EXPECT_EQ(transfer(&on_own), 3) << "the close of one leaves the other open";
    EXPECT_EQ(g_calls, (Calls{"engine transfer", "service transfer", "engine transfer", "engine transfer"}));
}

TEST_F(SpiFront, a_handle_opened_again_keeps_nothing_of_the_first_open)
{
    g_used = "/svc/sensors";
    ASSERT_EQ(kos_spi_bus_connect(&bus_, "/svc/sensors"), 0);
    ASSERT_EQ(kos_spi_bus_open(&bus_, "/dev/spi0", &cfg_), 0);
    EXPECT_EQ(bus_.ep, 0u);
    ASSERT_EQ(kos_spi_bus_connect(&bus_, "/svc/sensors"), 0);
    EXPECT_EQ(bus_.regs, 0u);
    EXPECT_EQ(kos_spi_device_open(&dev_, &bus_, &device_cfg_), SERVICE_RATE);
}
