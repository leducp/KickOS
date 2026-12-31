// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The SPI class's two ways to a bus, over a board device table, a recording engine and a service that
// answers a rate: kos_spi_bus_open reaches the engine alone, kos_spi_bus_connect the service alone, and
// the calls after them go where the bus was opened. Then the state of a transaction, on both kinds.

#include <kickos/driver/spi.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <kickos/sys/bus.h>

#include "../../../system/driver/front/spi_engine.h"

#include "window_fake.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <stdint.h>
#include <map>
#include <string>
#include <vector>

namespace
{
    constexpr uint16_t PLACE = 6u;
    constexpr int32_t ENGINE_RATE = 961538;
    constexpr int32_t SERVICE_RATE = 1000000;
    constexpr kos_cap_t EP = 9u;
    constexpr kos_cap_t HOLD_EP = 10u;
    constexpr kos_cap_t NOTE = 0x51;

    alignas(16) unsigned char g_window[16];

    // The path the caller has a use of, nullptr for none, and what a lookup of any other answers.
    char const* g_used = nullptr;
    int32_t g_unused_rc = -KOS_ENOENT;

    // Each call that reached the engine or the service, in order.
    std::vector<std::string> g_calls;
    uint32_t g_opened_place = 0;
    std::string g_opened_device;
    struct kos_event g_opened_event = {};
    kos_cap_t g_called_ep = 0u;
    int32_t g_engine_rc = 0;
    int32_t g_close_rc = 0;
    int32_t g_clock_rc = 0;
    int64_t g_select_ns = 0; // how long the engine's select takes
    int64_t g_clock_ns = 0;  // and its clock
    // What the service answers, the deadline of the last call and the one the last BEGIN or XFER carried.
    int32_t g_service_rc = 0;
    int64_t g_answer_ns = 0; // how long it takes
    int64_t g_call_until = 0;
    int64_t g_wire_until = 0;
    // What the engine was told last to clock, and what a transfer carried to the service.
    unsigned char const* g_tx = nullptr;
    unsigned char* g_rx = nullptr;
    uint32_t g_len = 0u;
    int64_t g_until = 0;
    std::vector<unsigned char> g_payload;
    bool g_last = false;
    kos_cap_t g_hold = HOLD_EP;
    int64_t g_now = 0;

    kos_monotonic_t in_ms(int64_t ms)
    {
        return kos_monotonic_t{g_now + ms * 1000000};
    }

    using Calls = std::vector<std::string>;

    class SpiFront : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            kickos::test::g_window = {PLACE, reinterpret_cast<uintptr_t>(g_window), sizeof(g_window),
                                      KOS_WINDOW_DEVICE, "/raw/spi0"};
            kickos::test::events_reset();
            g_used = nullptr;
            g_unused_rc = -KOS_ENOENT;
            g_calls.clear();
            g_opened_place = 0;
            g_opened_device.clear();
            g_opened_event = {};
            g_called_ep = 0u;
            g_engine_rc = 0;
            g_close_rc = 0;
            g_clock_rc = 0;
            g_select_ns = 0;
            g_clock_ns = 0;
            g_service_rc = 0;
            g_answer_ns = 0;
            g_hold = HOLD_EP;
            g_now = 5000000000;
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
            struct kos_spi_device on_none = {};
            for (struct kos_spi_device* const d : {&on_closed, &on_none})
            {
                EXPECT_EQ(transfer(d), -KOS_EBADF);
                EXPECT_EQ(kos_spi_transfer(d, nullptr, nullptr, 0u, KOS_POLL), -KOS_EBADF)
                    << "ahead of its arguments";
                EXPECT_EQ(kos_spi_begin(d, in_ms(100)), -KOS_EBADF);
                EXPECT_EQ(kos_spi_end(d), -KOS_EBADF);
            }
            EXPECT_EQ(kos_spi_device_open(&on_closed, &bus_, &device_cfg_), -KOS_EBADF);
            uint8_t cs = 0u;
            EXPECT_EQ(kos_spi_cs_find(&bus_, "selo0", &cs), -KOS_EBADF);
            EXPECT_EQ(cs, KOS_SPI_CS_NONE);
            EXPECT_EQ(kos_spi_bus_close(&bus_), 0);
            EXPECT_TRUE(g_calls.empty()) << "a closed handle reaches neither side";
        }

        int32_t transfer(struct kos_spi_device* d)
        {
            return transfer(d, in_ms(900));
        }

        int32_t transfer(struct kos_spi_device* d, kos_monotonic_t until)
        {
            unsigned char buf[3] = {};
            return kos_spi_transfer(d, buf, buf, sizeof(buf), until);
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
        g_opened_event = cfg->event;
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
        d->hz = static_cast<uint32_t>(ENGINE_RATE);
        return ENGINE_RATE;
    }

    int32_t select(struct kos_spi_device*)
    {
        g_calls.push_back("engine select");
        g_now += g_select_ns;
        return 0;
    }

    // Stops at the deadline, as an engine does.
    int32_t clock(struct kos_spi_device*, unsigned char const* tx, unsigned char* rx, uint32_t len,
                  kos_monotonic_t until, bool last)
    {
        g_calls.push_back("engine clock");
        g_tx = tx;
        g_rx = rx;
        g_len = len;
        g_until = until.ns;
        g_last = last;
        if (until.ns != KOS_NEVER.ns and until.ns <= g_now + g_clock_ns)
        {
            g_now = std::max(g_now, until.ns);
            return -KOS_ETIMEDOUT;
        }
        g_now += g_clock_ns;
        return g_clock_rc;
    }

    void release(struct kos_spi_device*)
    {
        g_calls.push_back("engine release");
    }

    int32_t bus_close(struct kos_spi_bus*)
    {
        g_calls.push_back("engine close");
        return g_close_rc;
    }
}

extern "C" int kos_find_endpoint(char const* path, kos_cap_t* out)
{
    *out = 0u;
    if (g_used != nullptr and strcmp(path, g_used) == 0)
    {
        *out = EP;
        return 0;
    }
    return g_unused_rc;
}

extern "C" int kos_find_hold(char const*, kos_cap_t* out)
{
    *out = g_hold;
    return 0;
}


extern "C" int64_t kickos_monotonic_now(void)
{
    return g_now;
}

// The service: a rate for a CONFIG, g_service_rc for any other op, the bytes it was sent for a transfer. A
// call whose deadline passed is the kernel's to refuse.
extern "C" int32_t kos_call(kos_cap_t ep, void* buf, size_t sent, size_t, kos_monotonic_t until)
{
    if (until.ns <= g_now)
    {
        return -KOS_ETIMEDOUT;
    }
    g_called_ep = ep;
    g_call_until = until.ns;
    g_now += g_answer_ns;
    struct kos_bus_req req;
    memcpy(&req, buf, sizeof(req));
    unsigned char const* const bytes = static_cast<unsigned char const*>(buf);
    g_payload.clear();
    if (req.op == KOS_BUS_OP_BEGIN or req.op == KOS_BUS_OP_XFER)
    {
        struct kos_bus_deadline deadline;
        memcpy(&deadline, bytes + sizeof(req), sizeof(deadline));
        g_wire_until = static_cast<int64_t>((uint64_t{deadline.hi} << 32) | deadline.lo);
        g_payload.assign(bytes + sizeof(req) + sizeof(deadline), bytes + sent);
    }
    if (req.op != KOS_BUS_OP_CONFIG)
    {
        struct kos_bus_rsp rsp = {static_cast<int16_t>(g_service_rc), 0u};
        g_calls.push_back(std::string("service ") + (std::map<int, char const*>{{KOS_BUS_OP_XFER, "transfer"},
                                                                                {KOS_BUS_OP_BEGIN, "begin"},
                                                                                {KOS_BUS_OP_END, "end"}})[req.op]);
        if (g_now > until.ns)
        {
            g_now = until.ns;
            return -KOS_ETIMEDOUT;
        }
        if (req.op == KOS_BUS_OP_XFER and g_service_rc == 0)
        {
            rsp.len = static_cast<uint16_t>(g_payload.size());
        }
        // The bytes come back as they were sent.
        std::copy_n(g_payload.begin(), rsp.len, static_cast<unsigned char*>(buf) + sizeof(rsp));
        memcpy(buf, &rsp, sizeof(rsp));
        return static_cast<int32_t>(sizeof(rsp) + rsp.len);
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
    EXPECT_EQ(g_opened_event.bits, 0u) << "an engine that polls opens in a task that watches nothing";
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
    EXPECT_EQ(kos_spi_device_open(&dev_, &bus_, &device_cfg_), 0);
    EXPECT_EQ(dev_.hz, static_cast<uint32_t>(SERVICE_RATE));
    struct kos_spi_bus own = {};
    struct kos_spi_device on_own = {};
    ASSERT_EQ(kos_spi_bus_open(&own, "/dev/spi0", &cfg_), 0);
    EXPECT_EQ(kos_spi_device_open(&on_own, &own, &device_cfg_), 0);
    EXPECT_EQ(on_own.hz, static_cast<uint32_t>(ENGINE_RATE));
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

// An event of the controller the open starts could come before its line is armed.
TEST_F(SpiFront, the_open_takes_the_event_of_the_bus_s_lines_and_arms_them_first)
{
    kickos::test::g_events["/raw/spi0"] = {NOTE, 6u};
    kickos::test::g_on_arm = [] { g_calls.push_back("arm"); };
    ASSERT_EQ(kos_spi_bus_open(&bus_, "/dev/spi0", nullptr), 0);
    EXPECT_EQ(g_calls, (Calls{"arm", "engine open"}));
    ASSERT_EQ(kickos::test::g_arms.size(), 1u);
    EXPECT_EQ(kickos::test::g_arms[0].device, "/raw/spi0");
    EXPECT_EQ(kickos::test::g_arms[0].bits, 6u);
    EXPECT_EQ(g_opened_event.notification, NOTE);
    EXPECT_EQ(g_opened_event.bits, 6u);
}

TEST_F(SpiFront, a_bus_opened_by_its_window_takes_the_event_of_its_lines_too)
{
    kickos::test::g_events["/raw/spi0"] = {NOTE, 4u};
    ASSERT_EQ(kos_spi_bus_open_window(&bus_, PLACE, "/raw/spi0", nullptr), 0);
    EXPECT_EQ(g_opened_event.bits, 4u);
}

TEST_F(SpiFront, a_bus_whose_lines_raise_nothing_opens_to_be_polled)
{
    ASSERT_EQ(kos_spi_bus_open(&bus_, "/dev/spi0", nullptr), 0);
    EXPECT_EQ(g_opened_event.bits, 0u);
    EXPECT_TRUE(kickos::test::g_arms.empty());
}

TEST_F(SpiFront, an_event_the_caller_gives_is_the_one_used)
{
    kickos::test::g_events["/raw/spi0"] = {NOTE, 1u};
    cfg_.event = {NOTE + 1u, 8u};
    ASSERT_EQ(kos_spi_bus_open(&bus_, "/dev/spi0", &cfg_), 0);
    EXPECT_EQ(g_opened_event.notification, NOTE + 1u);
    EXPECT_EQ(g_opened_event.bits, 8u);
    ASSERT_EQ(kickos::test::g_arms.size(), 1u);
    EXPECT_EQ(kickos::test::g_arms[0].bits, 8u);
}

TEST_F(SpiFront, half_an_event_or_a_line_not_armed_opens_nothing)
{
    for (struct kos_event const half : {kos_event{NOTE, 0u}, kos_event{0u, 1u}})
    {
        cfg_.event = half;
        EXPECT_EQ(kos_spi_bus_open(&bus_, "/dev/spi0", &cfg_), -KOS_EINVAL);
        EXPECT_TRUE(g_calls.empty());
        expect_closed();
    }
    cfg_.event = {NOTE, 1u};
    kickos::test::g_arm_rc = -KOS_EPERM;
    EXPECT_EQ(kos_spi_bus_open(&bus_, "/dev/spi0", &cfg_), -KOS_EPERM) << "a thread off the line's core";
    EXPECT_TRUE(g_calls.empty());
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
    EXPECT_EQ(kos_spi_bus_open_window(nullptr, PLACE, "/raw/spi0", &cfg_), -KOS_EINVAL);
    EXPECT_EQ(kos_spi_bus_connect(nullptr, "/dev/spi0"), -KOS_EINVAL);
    EXPECT_EQ(kos_spi_bus_connect(&bus_, nullptr), -KOS_EINVAL);
    EXPECT_TRUE(g_calls.empty());
}

TEST_F(SpiFront, an_own_bus_makes_every_call_on_the_engine)
{
    ASSERT_EQ(kos_spi_bus_open_window(&bus_, PLACE, "/raw/spi0", &cfg_), 0);
    EXPECT_EQ(kos_spi_device_open(&dev_, &bus_, &device_cfg_), 0);
    EXPECT_EQ(dev_.hz, static_cast<uint32_t>(ENGINE_RATE));
    EXPECT_EQ(transfer(&dev_), 0);
    EXPECT_EQ(kos_spi_bus_close(&bus_), 0);
    EXPECT_EQ(g_calls, (Calls{"engine open", "engine device", "engine select", "engine clock", "engine release",
                             "engine close"}));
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
    EXPECT_EQ(kos_spi_device_open(&dev_, &bus_, &device_cfg_), 0);
    EXPECT_EQ(dev_.hz, static_cast<uint32_t>(SERVICE_RATE));
    EXPECT_EQ(transfer(&dev_), 0);
    EXPECT_EQ(g_called_ep, EP);
    EXPECT_EQ(g_call_until, in_ms(900).ns) << "the deadline bounds the wait for its turn";
    EXPECT_EQ(g_wire_until, in_ms(900).ns) << "and the service has it too";
    for (int32_t const rc : {-KOS_ECONNREFUSED, -KOS_EPIPE})
    {
        g_service_rc = rc;
        EXPECT_EQ(transfer(&dev_), rc) << "a service that died";
    }
    g_service_rc = 0;
    g_calls.resize(2u);
    EXPECT_EQ(kos_spi_bus_close(&bus_), 0);
    EXPECT_EQ(g_calls, (Calls{"service device", "service transfer"}));
    expect_closed();
}

TEST_F(SpiFront, a_zeroed_handle_is_closed)
{
    bus_ = {};
    expect_closed();
}

TEST_F(SpiFront, a_null_argument_is_einval)
{
    ASSERT_EQ(kos_spi_bus_open(&bus_, "/dev/spi0", &cfg_), 0);
    ASSERT_EQ(kos_spi_device_open(&dev_, &bus_, &device_cfg_), 0);
    g_calls.clear();
    EXPECT_EQ(kos_spi_device_open(nullptr, &bus_, &device_cfg_), -KOS_EINVAL);
    EXPECT_EQ(kos_spi_device_open(&dev_, nullptr, &device_cfg_), -KOS_EINVAL);
    EXPECT_EQ(kos_spi_device_open(&dev_, &bus_, nullptr), -KOS_EINVAL);
    EXPECT_EQ(transfer(nullptr), -KOS_EINVAL);
    EXPECT_EQ(kos_spi_transfer(&dev_, nullptr, nullptr, 1u, KOS_NEVER), -KOS_EINVAL);
    unsigned char byte = 0u;
    EXPECT_EQ(kos_spi_transfer(&dev_, &byte, &byte, 0u, KOS_NEVER), -KOS_EINVAL);
    uint8_t cs = 0u;
    EXPECT_EQ(kos_spi_cs_find(nullptr, "selo0", &cs), -KOS_EINVAL);
    EXPECT_EQ(cs, KOS_SPI_CS_NONE);
    EXPECT_EQ(kos_spi_cs_find(&bus_, nullptr, &cs), -KOS_EINVAL);
    EXPECT_EQ(kos_spi_cs_find(&bus_, "selo0", nullptr), -KOS_EINVAL);
    EXPECT_EQ(kos_spi_begin(nullptr, in_ms(100)), -KOS_EINVAL);
    EXPECT_EQ(kos_spi_end(nullptr), -KOS_EINVAL);
    EXPECT_EQ(kos_spi_bus_close(nullptr), -KOS_EINVAL);
    EXPECT_TRUE(g_calls.empty());
}

// No state outside the handles: one bus of each kind, open at once.
TEST_F(SpiFront, two_buses_of_both_kinds_are_used_in_turn)
{
    g_used = "/svc/sensors";
    struct kos_spi_bus own = {};
    struct kos_spi_device on_own = {};
    ASSERT_EQ(kos_spi_bus_open(&own, "/dev/spi0", &cfg_), 0);
    ASSERT_EQ(kos_spi_bus_connect(&bus_, "/svc/sensors"), 0);
    ASSERT_EQ(kos_spi_device_open(&on_own, &own, &device_cfg_), 0);
    EXPECT_EQ(on_own.hz, static_cast<uint32_t>(ENGINE_RATE));
    ASSERT_EQ(kos_spi_device_open(&dev_, &bus_, &device_cfg_), 0);
    EXPECT_EQ(dev_.hz, static_cast<uint32_t>(SERVICE_RATE));
    g_calls.clear();
    EXPECT_EQ(transfer(&on_own), 0);
    EXPECT_EQ(transfer(&dev_), 0);
    EXPECT_EQ(transfer(&on_own), 0);
    EXPECT_EQ(kos_spi_bus_close(&bus_), 0);
    EXPECT_EQ(transfer(&on_own), 0) << "the close of one leaves the other open";
    Calls const alone = {"engine select", "engine clock", "engine release"};
    Calls want = alone;
    want.push_back("service transfer");
    want.insert(want.end(), alone.begin(), alone.end());
    want.insert(want.end(), alone.begin(), alone.end());
    EXPECT_EQ(g_calls, want);
}

TEST_F(SpiFront, a_handle_opened_again_keeps_nothing_of_the_first_open)
{
    g_used = "/svc/sensors";
    ASSERT_EQ(kos_spi_bus_connect(&bus_, "/svc/sensors"), 0);
    ASSERT_EQ(kos_spi_bus_open(&bus_, "/dev/spi0", &cfg_), 0);
    EXPECT_EQ(bus_.ep, 0u);
    ASSERT_EQ(kos_spi_bus_connect(&bus_, "/svc/sensors"), 0);
    EXPECT_EQ(bus_.regs, 0u);
    EXPECT_EQ(kos_spi_device_open(&dev_, &bus_, &device_cfg_), 0);
    EXPECT_EQ(dev_.hz, static_cast<uint32_t>(SERVICE_RATE));
}

namespace
{
    // A transaction on each kind of bus: true for an own one.
    class SpiTransactions : public SpiFront, public ::testing::WithParamInterface<bool>
    {
      protected:
        void SetUp() override
        {
            SpiFront::SetUp();
            g_used = "/dev/spi0";
            if (own())
            {
                ASSERT_EQ(kos_spi_bus_open(&bus_, "/dev/spi0", &cfg_), 0);
            }
            else
            {
                ASSERT_EQ(kos_spi_bus_connect(&bus_, "/dev/spi0"), 0);
            }
            ASSERT_EQ(kos_spi_device_open(&dev_, &bus_, &device_cfg_), 0);
            ASSERT_EQ(kos_spi_device_open(&other_, &bus_, &device_cfg_), 0);
            g_calls.clear();
        }

        bool own() const
        {
            return GetParam();
        }

        // What a call of the class makes on this kind of bus.
        Calls of(Calls const& engine, Calls const& service) const
        {
            if (own())
            {
                return engine;
            }
            return service;
        }

        void fail_next(int32_t rc)
        {
            g_clock_rc = rc;
            g_service_rc = rc;
        }

        struct kos_spi_device other_ = {};
    };

    INSTANTIATE_TEST_SUITE_P(Both, SpiTransactions, ::testing::Bool(),
                             [](auto const& kind)
                             {
                                 if (kind.param)
                                 {
                                     return "own";
                                 }
                                 return "served";
                             });
}

TEST_P(SpiTransactions, the_chip_select_is_asserted_once_and_released_once)
{
    ASSERT_EQ(kos_spi_begin(&dev_, in_ms(500)), 0);
    EXPECT_EQ(transfer(&dev_), 0);
    if (own())
    {
        EXPECT_FALSE(g_last);
    }
    else
    {
        EXPECT_EQ(g_called_ep, HOLD_EP) << "a transfer inside goes to the hold endpoint";
        EXPECT_EQ(g_wire_until, in_ms(500).ns) << "the service has the deadline of the transaction";
        EXPECT_EQ(g_call_until, in_ms(500).ns) << "and it bounds the call";
    }
    EXPECT_EQ(transfer(&dev_), 0);
    EXPECT_EQ(kos_spi_end(&dev_), 0);
    EXPECT_EQ(g_calls, of({"engine select", "engine clock", "engine clock", "engine release"},
                          {"service begin", "service transfer", "service transfer", "service end"}));
    g_calls.clear();
    EXPECT_EQ(transfer(&dev_), 0);
    EXPECT_EQ(g_calls, of({"engine select", "engine clock", "engine release"}, {"service transfer"}));
}

TEST_P(SpiTransactions, a_second_begin_is_edeadlk_and_the_first_goes_on)
{
    ASSERT_EQ(kos_spi_begin(&dev_, in_ms(500)), 0);
    g_calls.clear();
    EXPECT_EQ(kos_spi_begin(&dev_, in_ms(500)), -KOS_EDEADLK);
    EXPECT_EQ(kos_spi_begin(&other_, in_ms(500)), -KOS_EDEADLK);
    EXPECT_TRUE(g_calls.empty());
    EXPECT_EQ(transfer(&dev_), 0);
    EXPECT_EQ(kos_spi_end(&dev_), 0);
}

TEST_P(SpiTransactions, an_end_with_no_begin_is_eperm)
{
    EXPECT_EQ(kos_spi_end(&dev_), -KOS_EPERM);
    ASSERT_EQ(kos_spi_begin(&dev_, in_ms(500)), 0);
    g_calls.clear();
    EXPECT_EQ(kos_spi_end(&other_), -KOS_EPERM) << "another device's";
    EXPECT_TRUE(g_calls.empty());
    EXPECT_EQ(kos_spi_end(&dev_), 0);
    EXPECT_EQ(kos_spi_end(&dev_), -KOS_EPERM) << "a second end";
}

TEST_P(SpiTransactions, nothing_but_its_own_transfers_goes_through_meanwhile)
{
    ASSERT_EQ(kos_spi_begin(&dev_, in_ms(500)), 0);
    g_calls.clear();
    EXPECT_EQ(transfer(&other_), -KOS_EBUSY);
    struct kos_spi_device d = {};
    EXPECT_EQ(kos_spi_device_open(&d, &bus_, &device_cfg_), -KOS_EBUSY);
    EXPECT_EQ(kos_spi_bus_close(&bus_), -KOS_EBUSY);
    uint8_t cs = 0u;
    EXPECT_EQ(kos_spi_cs_find(&bus_, "selo0", &cs), -KOS_EBUSY);
    EXPECT_TRUE(g_calls.empty());
    EXPECT_EQ(transfer(&dev_), 0) << "and none of them ended it";
    EXPECT_EQ(kos_spi_end(&dev_), 0);
    EXPECT_EQ(transfer(&other_), 0);
    EXPECT_EQ(kos_spi_bus_close(&bus_), 0);
}

TEST_P(SpiTransactions, a_deadline_between_two_transfers_is_etimedout_to_the_end)
{
    ASSERT_EQ(kos_spi_begin(&dev_, in_ms(500)), 0);
    ASSERT_EQ(transfer(&dev_), 0);
    g_calls.clear();
    g_now = in_ms(500).ns;
    EXPECT_EQ(transfer(&dev_), -KOS_ETIMEDOUT);
    EXPECT_EQ(transfer(&dev_), -KOS_ETIMEDOUT);
    EXPECT_EQ(kos_spi_end(&dev_), -KOS_ETIMEDOUT);
    EXPECT_EQ(g_calls, of({"engine release"}, {})) << "the service released it by itself";
    EXPECT_EQ(kos_spi_begin(&dev_, in_ms(500)), 0) << "and the next one is a new one";
    EXPECT_EQ(kos_spi_end(&dev_), 0);
}

TEST_P(SpiTransactions, an_end_past_the_deadline_is_etimedout)
{
    ASSERT_EQ(kos_spi_begin(&dev_, in_ms(500)), 0);
    g_calls.clear();
    g_now = in_ms(500).ns;
    EXPECT_EQ(kos_spi_end(&dev_), -KOS_ETIMEDOUT);
    EXPECT_EQ(g_calls, of({"engine release"}, {}));
    EXPECT_EQ(transfer(&dev_), 0);
}

TEST_P(SpiTransactions, a_failed_transfer_ends_it_and_its_code_answers_the_rest)
{
    ASSERT_EQ(kos_spi_begin(&dev_, in_ms(500)), 0);
    fail_next(-KOS_EIO);
    EXPECT_EQ(transfer(&dev_), -KOS_EIO);
    fail_next(0);
    EXPECT_EQ(g_calls, of({"engine select", "engine clock", "engine release"}, {"service begin", "service transfer"}));
    g_calls.clear();
    EXPECT_EQ(transfer(&dev_), -KOS_EIO);
    EXPECT_EQ(kos_spi_end(&dev_), -KOS_EIO);
    EXPECT_TRUE(g_calls.empty()) << "nothing is sent for a bus that is free already";
    EXPECT_EQ(transfer(&dev_), 0);
}

TEST_P(SpiTransactions, a_transfer_refused_for_its_arguments_ends_nothing)
{
    ASSERT_EQ(kos_spi_begin(&dev_, in_ms(500)), 0);
    g_calls.clear();
    static unsigned char big[KOS_SPI_SERVED_LEN_MAX + 1] = {};
    EXPECT_EQ(kos_spi_transfer(&dev_, nullptr, nullptr, 1u, in_ms(100)), -KOS_EINVAL);
    EXPECT_EQ(kos_spi_transfer(&dev_, big, big, 0u, in_ms(100)), -KOS_EINVAL);
    if (not own())
    {
        EXPECT_EQ(kos_spi_transfer(&dev_, big, big, sizeof(big), in_ms(100)), -KOS_EMSGSIZE);
    }
    EXPECT_TRUE(g_calls.empty());
    EXPECT_EQ(transfer(&dev_), 0);
    EXPECT_EQ(kos_spi_end(&dev_), 0);
}

TEST_P(SpiTransactions, a_transfer_running_at_the_deadline_of_the_transaction_ends_there)
{
    kos_monotonic_t const until = in_ms(50);
    ASSERT_EQ(kos_spi_begin(&dev_, until), 0);
    g_calls.clear();
    g_clock_ns = 60000000;
    g_answer_ns = 60000000;
    EXPECT_EQ(transfer(&dev_), -KOS_ETIMEDOUT);
    EXPECT_EQ(g_now, until.ns);
    g_clock_ns = 0;
    g_answer_ns = 0;
    EXPECT_EQ(transfer(&dev_), -KOS_ETIMEDOUT);
    EXPECT_EQ(kos_spi_end(&dev_), -KOS_ETIMEDOUT);
    EXPECT_EQ(g_calls, of({"engine clock", "engine release"}, {"service transfer"}));
    EXPECT_EQ(transfer(&dev_), 0);
}

TEST_P(SpiTransactions, the_earlier_deadline_of_a_transfer_and_its_transaction_holds)
{
    ASSERT_EQ(kos_spi_begin(&dev_, in_ms(100)), 0);
    for (kos_monotonic_t const own_one : {in_ms(40), in_ms(100), in_ms(900), kos_monotonic_t(KOS_NEVER)})
    {
        EXPECT_EQ(transfer(&dev_, own_one), 0);
        int64_t const want = std::min(own_one.ns, in_ms(100).ns);
        if (own())
        {
            EXPECT_EQ(g_until, want);
        }
        else
        {
            EXPECT_EQ(g_wire_until, want);
            EXPECT_EQ(g_call_until, in_ms(100).ns) << "the service ends the transaction for both sides";
        }
    }
    EXPECT_EQ(kos_spi_end(&dev_), 0);
}

TEST_P(SpiTransactions, a_transfer_past_its_own_deadline_clocks_nothing_and_ends_the_transaction)
{
    EXPECT_EQ(transfer(&dev_, in_ms(0)), -KOS_ETIMEDOUT);
    EXPECT_EQ(transfer(&dev_, KOS_POLL), -KOS_ETIMEDOUT);
    EXPECT_TRUE(g_calls.empty()) << "alone, there is nothing to end";
    ASSERT_EQ(kos_spi_begin(&dev_, in_ms(500)), 0);
    g_calls.clear();
    EXPECT_EQ(transfer(&dev_, in_ms(0)), -KOS_ETIMEDOUT);
    EXPECT_EQ(g_calls, of({"engine release"}, {"service end"})) << "the next client has the bus at once";
    EXPECT_EQ(transfer(&dev_), -KOS_ETIMEDOUT);
    EXPECT_EQ(kos_spi_end(&dev_), -KOS_ETIMEDOUT);
    EXPECT_EQ(g_calls.size(), 1u);
}

TEST_P(SpiTransactions, a_served_bus_alone_bounds_a_deadline)
{
    g_calls.clear();
    int32_t far = 0;
    if (not own())
    {
        far = -KOS_EINVAL;
    }
    for (int64_t const ns : {KOS_NEVER.ns, int64_t{KOS_SPI_SERVED_DEADLINE_MAX_MS + 1} * 1000000})
    {
        kos_monotonic_t const until = kos_after(kos_monotonic_now(), kos_ns(ns));
        EXPECT_EQ(transfer(&dev_, until), far);
        EXPECT_EQ(kos_spi_begin(&dev_, until), far);
        if (own())
        {
            EXPECT_EQ(g_until, until.ns);
            g_now += 3600000000000;
            if (until.ns == KOS_NEVER.ns)
            {
                EXPECT_EQ(transfer(&dev_, KOS_NEVER), 0) << "an hour later";
                EXPECT_EQ(kos_spi_end(&dev_), 0);
            }
            else
            {
                EXPECT_EQ(kos_spi_end(&dev_), -KOS_ETIMEDOUT);
            }
        }
    }
    if (not own())
    {
        EXPECT_TRUE(g_calls.empty()) << "refused with nothing sent";
    }
    EXPECT_EQ(kos_spi_begin(&dev_, in_ms(0)), -KOS_ETIMEDOUT);
    EXPECT_EQ(kos_spi_begin(&dev_, KOS_POLL), -KOS_ETIMEDOUT);
    EXPECT_EQ(transfer(&dev_, in_ms(KOS_SPI_SERVED_DEADLINE_MAX_MS)), 0);
    EXPECT_EQ(kos_spi_begin(&dev_, in_ms(KOS_SPI_SERVED_DEADLINE_MAX_MS)), 0);
    EXPECT_EQ(kos_spi_end(&dev_), 0);
}

TEST_P(SpiTransactions, a_served_bus_alone_bounds_a_length)
{
    static unsigned char bytes[KOS_SPI_SERVED_LEN_MAX + 1] = {};
    EXPECT_EQ(kos_spi_transfer(&dev_, bytes, bytes, sizeof(bytes) - 1u, in_ms(100)), 0);
    g_calls.clear();
    if (not own())
    {
        EXPECT_EQ(kos_spi_transfer(&dev_, bytes, bytes, sizeof(bytes), in_ms(100)), -KOS_EMSGSIZE);
        EXPECT_EQ(kos_spi_transfer(&dev_, bytes, bytes, UINT32_MAX, in_ms(100)), -KOS_EMSGSIZE);
        EXPECT_TRUE(g_calls.empty());
        return;
    }
    // The engine below only records the length.
    EXPECT_EQ(kos_spi_transfer(&dev_, bytes, bytes, UINT32_MAX, in_ms(100)), 0) << "success at every length";
    EXPECT_EQ(g_len, UINT32_MAX);
}

TEST_P(SpiTransactions, each_buffer_goes_its_own_way_and_may_be_missing)
{
    unsigned char const out[4] = {1u, 2u, 3u, 4u};
    unsigned char in[4] = {9u, 9u, 9u, 9u};
    ASSERT_EQ(kos_spi_transfer(&dev_, out, in, 4u, in_ms(100)), 0);
    if (own())
    {
        EXPECT_EQ(g_tx, out);
        EXPECT_EQ(g_rx, in);
        ASSERT_EQ(kos_spi_transfer(&dev_, nullptr, in, 4u, in_ms(100)), 0);
        EXPECT_EQ(g_tx, nullptr);
        ASSERT_EQ(kos_spi_transfer(&dev_, out, nullptr, 4u, in_ms(100)), 0);
        EXPECT_EQ(g_rx, nullptr);
        return;
    }
    EXPECT_EQ(std::vector<unsigned char>(in, in + 4), std::vector<unsigned char>(out, out + 4));
    ASSERT_EQ(kos_spi_transfer(&dev_, nullptr, in, 4u, in_ms(100)), 0);
    EXPECT_EQ(g_payload, std::vector<unsigned char>(4u)) << "zeros go out, and nothing the stack held";
    EXPECT_EQ(std::vector<unsigned char>(in, in + 4), std::vector<unsigned char>(4u));
    ASSERT_EQ(kos_spi_transfer(&dev_, out, nullptr, 4u, in_ms(100)), 0);
    EXPECT_EQ(g_payload, std::vector<unsigned char>(out, out + 4));
}

// The select waits for what an earlier transfer left in the controller.
TEST_F(SpiFront, a_deadline_that_passes_in_the_select_clocks_nothing)
{
    ASSERT_EQ(kos_spi_bus_open(&bus_, "/dev/spi0", &cfg_), 0);
    ASSERT_EQ(kos_spi_device_open(&dev_, &bus_, &device_cfg_), 0);
    g_select_ns = 20000000;
    Calls const refused = {"engine select", "engine release"};
    g_calls.clear();
    EXPECT_EQ(kos_spi_begin(&dev_, in_ms(20)), -KOS_ETIMEDOUT);
    EXPECT_EQ(g_calls, refused);
    EXPECT_EQ(kos_spi_end(&dev_), -KOS_EPERM) << "nothing is held";
    EXPECT_EQ(kos_spi_begin(&dev_, in_ms(21)), 0) << "the control";
    EXPECT_EQ(kos_spi_end(&dev_), 0);
}

// The service that began the transaction died, and another client holds the bus on the new one.
TEST_F(SpiFront, a_transaction_a_restarted_service_does_not_know_is_epipe)
{
    g_used = "/dev/spi0";
    ASSERT_EQ(kos_spi_bus_connect(&bus_, "/dev/spi0"), 0);
    ASSERT_EQ(kos_spi_device_open(&dev_, &bus_, &device_cfg_), 0);
    ASSERT_EQ(kos_spi_begin(&dev_, in_ms(500)), 0);
    g_service_rc = -KOS_EPERM;
    EXPECT_EQ(transfer(&dev_), -KOS_EPIPE);
    EXPECT_EQ(kos_spi_end(&dev_), -KOS_EPIPE);
    g_service_rc = 0;
    ASSERT_EQ(kos_spi_begin(&dev_, in_ms(500)), 0);
    g_service_rc = -KOS_EPERM;
    EXPECT_EQ(kos_spi_end(&dev_), -KOS_EPIPE) << "an end with no transfer before it";

    g_service_rc = 0;
    ASSERT_EQ(kos_spi_begin(&dev_, in_ms(500)), 0);
    g_service_rc = -KOS_EPERM;
    g_answer_ns = 500000000;
    EXPECT_EQ(transfer(&dev_), -KOS_ETIMEDOUT) << "answered past the deadline, the bus was the next client's by right";
    g_answer_ns = 0;
    EXPECT_EQ(kos_spi_end(&dev_), -KOS_ETIMEDOUT);
    EXPECT_EQ(kos_spi_begin(&dev_, in_ms(500)), -KOS_EPERM) << "a refusal on the first endpoint is left as it is";
}

TEST_F(SpiFront, a_refused_begin_holds_nothing)
{
    g_used = "/svc/sensors";
    ASSERT_EQ(kos_spi_bus_connect(&bus_, "/svc/sensors"), 0);
    ASSERT_EQ(kos_spi_device_open(&dev_, &bus_, &device_cfg_), 0);
    g_service_rc = -KOS_EACCES;
    EXPECT_EQ(kos_spi_begin(&dev_, in_ms(500)), -KOS_EACCES);
    g_service_rc = 0;
    EXPECT_EQ(transfer(&dev_), 0);
    EXPECT_EQ(g_called_ep, EP);

    g_hold = KOS_CAP_NONE;
    ASSERT_EQ(kos_spi_bus_connect(&bus_, "/svc/sensors"), 0);
    g_calls.clear();
    EXPECT_EQ(kos_spi_begin(&dev_, in_ms(500)), -KOS_ENOTSUP) << "a server with no hold endpoint";
    EXPECT_TRUE(g_calls.empty());
}
