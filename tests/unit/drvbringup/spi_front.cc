// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The SPI class's choice (system/driver/front/spi_front.cc) between the image's engine and a service, over
// a board device table, a recording engine and a recording proxy: by name, the caller's window of the raw
// device, else its endpoint of that name; after the open, by the bus.

#include <kickos/driver/spi.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include "../../../system/driver/front/spi_engine.h"
#include "../../../system/driver/front/spi_proxy.h"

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

    // The path the caller holds an endpoint of, nullptr for none.
    char const* g_endpoint = nullptr;

    // Each call that reached the engine or the proxy, in order.
    std::vector<std::string> g_calls;
    uint32_t g_opened_place = 0;
    std::string g_opened_device;
    struct kos_spi_bus_config const* g_opened_cfg = nullptr;
    kos_cap_t g_called_ep = 0u;
    int32_t g_engine_rc = 0;

    using Calls = std::vector<std::string>;

    class SpiFront : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            kickos::test::g_window = {PLACE, reinterpret_cast<uintptr_t>(g_window), sizeof(g_window),
                                      KOS_WINDOW_DEVICE, "/raw/spi0"};
            g_endpoint = nullptr;
            g_calls.clear();
            g_opened_place = 0;
            g_opened_device.clear();
            g_opened_cfg = nullptr;
            g_called_ep = 0u;
            g_engine_rc = 0;
            bus_.regs = 0xDEAD0000u;
            bus_.ep = 0xDEADu;
            bus_.board = this;
            device_cfg_.hz = 1000000u;
        }

        void expect_closed()
        {
            EXPECT_EQ(bus_.regs, 0u);
            EXPECT_EQ(bus_.ep, KOS_CAP_NONE);
            EXPECT_EQ(bus_.window, KOS_TABLE_NONE);
            EXPECT_EQ(bus_.board, nullptr);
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
        b->regs = 0u;
        b->ep = KOS_CAP_NONE;
        if (g_engine_rc == 0)
        {
            b->regs = 1u;
            b->window = static_cast<uint16_t>(window);
        }
        return g_engine_rc;
    }

    int32_t device_open(struct kos_spi_device* d, struct kos_spi_bus* b, struct kos_spi_device_config const*)
    {
        if (b->regs == 0u)
        {
            g_calls.push_back("engine device on a closed bus");
            return -KOS_EINVAL;
        }
        g_calls.push_back("engine device");
        d->bus = b;
        return ENGINE_RATE;
    }

    int32_t transfer(struct kos_spi_device* d, struct kos_bus_seg const*, uint8_t, unsigned char*, uint32_t len)
    {
        if (d->bus == nullptr or d->bus->regs == 0u)
        {
            g_calls.push_back("engine transfer on a closed bus");
            return -KOS_EINVAL;
        }
        g_calls.push_back("engine transfer");
        return static_cast<int32_t>(len);
    }

    int32_t bus_close(struct kos_spi_bus* b)
    {
        if (b->regs != 0u)
        {
            g_calls.push_back("engine close");
        }
        b->regs = 0u;
        return 0;
    }
}

namespace kickos::spi::proxy
{
    int32_t device_open(struct kos_spi_device* d, struct kos_spi_bus* b, struct kos_spi_device_config const*)
    {
        g_calls.push_back("service device");
        g_called_ep = b->ep;
        d->bus = b;
        return SERVICE_RATE;
    }

    int32_t transfer(struct kos_spi_device* d, struct kos_bus_seg const*, uint8_t, unsigned char*, uint32_t)
    {
        g_calls.push_back("service transfer");
        g_called_ep = d->bus->ep;
        return -KOS_ECONNREFUSED;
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

TEST_F(SpiFront, a_name_opens_the_window_its_raw_device_is_granted_as)
{
    EXPECT_EQ(kos_spi_bus_open(&bus_, "/dev/spi0", &cfg_), 0);
    EXPECT_EQ(g_opened_place, PLACE) << "the engine is handed the grant's place, never its address";
    EXPECT_EQ(g_opened_device, "/raw/spi0");
    EXPECT_EQ(g_opened_cfg, &cfg_);
    EXPECT_EQ(bus_.ep, KOS_CAP_NONE);
}

TEST_F(SpiFront, the_window_wins_over_an_endpoint_of_the_same_name)
{
    g_endpoint = "/dev/spi0";
    EXPECT_EQ(kos_spi_bus_open(&bus_, "/dev/spi0", &cfg_), 0);
    EXPECT_EQ(g_calls, (Calls{"engine open"}));
    EXPECT_EQ(bus_.ep, KOS_CAP_NONE);
}

TEST_F(SpiFront, a_row_the_caller_holds_no_window_of_opens_its_endpoint)
{
    kickos::test::g_window.granted = "/raw/uart2";
    g_endpoint = "/dev/spi0";
    EXPECT_EQ(kos_spi_bus_open(&bus_, "/dev/spi0", &cfg_), 0);
    EXPECT_TRUE(g_calls.empty()) << "the open of a served bus sends nothing";
    EXPECT_EQ(bus_.ep, EP);
    EXPECT_EQ(bus_.regs, 0u);
    EXPECT_EQ(bus_.window, KOS_TABLE_NONE);
    EXPECT_EQ(bus_.board, nullptr);
}

TEST_F(SpiFront, a_served_bus_may_have_any_path)
{
    g_endpoint = "/svc/sensors";
    EXPECT_EQ(kos_spi_bus_open(&bus_, "/svc/sensors", &cfg_), 0);
    EXPECT_EQ(bus_.ep, EP);
}

TEST_F(SpiFront, an_open_the_engine_refuses_does_not_fall_back_to_the_service)
{
    g_endpoint = "/dev/spi0";
    g_engine_rc = -KOS_EIO;
    EXPECT_EQ(kos_spi_bus_open(&bus_, "/dev/spi0", &cfg_), -KOS_EIO);
    expect_closed();
}

TEST_F(SpiFront, a_name_no_row_carries_and_no_endpoint_has_is_refused)
{
    EXPECT_EQ(kos_spi_bus_open(&bus_, "/dev/spi1", &cfg_), -KOS_ENOENT);
    expect_closed();
    EXPECT_TRUE(g_calls.empty());
}

TEST_F(SpiFront, a_device_of_another_class_is_refused)
{
    kickos::test::g_window.granted = "/raw/uart2";
    EXPECT_EQ(kos_spi_bus_open(&bus_, "/dev/uart0", &cfg_), -KOS_ENOENT);
    expect_closed();
    EXPECT_TRUE(g_calls.empty());
}

TEST_F(SpiFront, a_row_the_caller_holds_neither_way_is_refused)
{
    kickos::test::g_window.granted = "/raw/uart2";
    EXPECT_EQ(kos_spi_bus_open(&bus_, "/dev/spi0", &cfg_), -KOS_EACCES);
    expect_closed();
    EXPECT_TRUE(g_calls.empty());
}

TEST_F(SpiFront, a_null_argument_is_refused_before_anything_is_asked)
{
    EXPECT_EQ(kos_spi_bus_open(nullptr, "/dev/spi0", &cfg_), -KOS_EINVAL);
    EXPECT_EQ(kos_spi_bus_open(&bus_, nullptr, &cfg_), -KOS_EINVAL);
    EXPECT_EQ(kos_spi_bus_open(&bus_, "/dev/spi0", nullptr), -KOS_EINVAL);
    EXPECT_TRUE(g_calls.empty());
}

TEST_F(SpiFront, an_own_bus_makes_every_call_on_the_engine)
{
    ASSERT_EQ(kos_spi_bus_open_window(&bus_, PLACE, "/raw/spi0", &cfg_), 0);
    EXPECT_EQ(kos_spi_device_open(&dev_, &bus_, &device_cfg_), ENGINE_RATE);
    EXPECT_EQ(transfer(&dev_), 3);
    EXPECT_EQ(kos_spi_bus_close(&bus_), 0);
    EXPECT_EQ(g_calls, (Calls{"engine open", "engine device", "engine transfer", "engine close"}));
}

TEST_F(SpiFront, a_served_bus_makes_every_call_on_the_service_and_its_close_none)
{
    g_endpoint = "/svc/sensors";
    ASSERT_EQ(kos_spi_bus_open(&bus_, "/svc/sensors", &cfg_), 0);
    EXPECT_EQ(kos_spi_device_open(&dev_, &bus_, &device_cfg_), SERVICE_RATE);
    EXPECT_EQ(transfer(&dev_), -KOS_ECONNREFUSED);
    EXPECT_EQ(g_called_ep, EP);
    EXPECT_EQ(kos_spi_bus_close(&bus_), 0);
    expect_closed();
    EXPECT_EQ(g_calls, (Calls{"service device", "service transfer"}));
}

// What a device keeps is its bus, so it follows the bus's close.
TEST_F(SpiFront, a_device_of_a_closed_bus_reaches_no_service)
{
    g_endpoint = "/svc/sensors";
    ASSERT_EQ(kos_spi_bus_open(&bus_, "/svc/sensors", &cfg_), 0);
    ASSERT_EQ(kos_spi_device_open(&dev_, &bus_, &device_cfg_), SERVICE_RATE);
    ASSERT_EQ(kos_spi_bus_close(&bus_), 0);
    g_calls.clear();
    EXPECT_EQ(transfer(&dev_), -KOS_EINVAL);
    struct kos_spi_device again = {};
    EXPECT_EQ(kos_spi_device_open(&again, &bus_, &device_cfg_), -KOS_EINVAL);
    EXPECT_EQ(kos_spi_bus_close(&bus_), 0);
    EXPECT_EQ(g_calls, (Calls{"engine transfer on a closed bus", "engine device on a closed bus"}));
}

TEST_F(SpiFront, a_zeroed_handle_is_closed)
{
    struct kos_spi_bus zeroed = {};
    struct kos_spi_device on_none = {};
    EXPECT_EQ(kos_spi_device_open(&dev_, &zeroed, &device_cfg_), -KOS_EINVAL);
    EXPECT_EQ(transfer(&on_none), -KOS_EINVAL) << "a device on no bus";
    EXPECT_EQ(kos_spi_bus_close(&zeroed), 0);
    EXPECT_EQ(g_calls, (Calls{"engine device on a closed bus", "engine transfer on a closed bus"}));
}

// No state outside the handles: one bus of each kind, open at once.
TEST_F(SpiFront, two_buses_of_both_kinds_are_used_in_turn)
{
    g_endpoint = "/svc/sensors";
    struct kos_spi_bus own = {};
    struct kos_spi_device on_own = {};
    ASSERT_EQ(kos_spi_bus_open(&own, "/dev/spi0", &cfg_), 0);
    ASSERT_EQ(kos_spi_bus_open(&bus_, "/svc/sensors", &cfg_), 0);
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

// A handle opened again takes the new kind whole.
TEST_F(SpiFront, a_handle_opened_again_keeps_nothing_of_the_first_open)
{
    g_endpoint = "/svc/sensors";
    ASSERT_EQ(kos_spi_bus_open(&bus_, "/svc/sensors", &cfg_), 0);
    ASSERT_EQ(kos_spi_bus_open(&bus_, "/dev/spi0", &cfg_), 0);
    EXPECT_EQ(bus_.ep, KOS_CAP_NONE);
    ASSERT_EQ(kos_spi_bus_open(&bus_, "/svc/sensors", &cfg_), 0);
    EXPECT_EQ(bus_.regs, 0u);
    EXPECT_EQ(bus_.window, KOS_TABLE_NONE);
    EXPECT_EQ(kos_spi_device_open(&dev_, &bus_, &device_cfg_), SERVICE_RATE);
}
