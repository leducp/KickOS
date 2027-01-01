// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The UART class's two ways to a UART, over a board device table, a recording engine and a service of
// one answer: kos_uart_open reaches the engine alone, kos_uart_connect the service alone, and the calls
// after them go where the handle was opened.

#include <kickos/driver/uart.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include "../../../system/driver/front/uart_engine.h"

#include "window_fake.h"

#include <gtest/gtest.h>

#include <stdint.h>
#include <string>
#include <deque>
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

    constexpr kos_cap_t NOTE = 0x51;
    constexpr int64_t NOW_MAX = 1000000000;
    int32_t g_read_rc = 1;
    int32_t g_write_rc = 2;
    // What the next tries of the engine answer, ahead of g_read_rc and g_write_rc.
    std::deque<int32_t> g_tries;
    std::vector<uint32_t> g_wrote; // the length of each write
    // How long each wait for the event takes, and past the last for good.
    std::deque<int64_t> g_event_ns;
    bool g_raised_for_good = false;
    int64_t g_try_ns = 0; // how long a try of the engine takes
    int64_t g_now = 0;
    int64_t g_empty_at = 0; // when the engine's shifter empties
    std::vector<int64_t> g_wakes; // the sleeps' ends
    int64_t g_service_until = 0; // the deadline of the last call to the service

    class UartFront : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            kickos::test::g_window = {PLACE, reinterpret_cast<uintptr_t>(g_window), sizeof(g_window),
                                      KOS_WINDOW_DEVICE, "/raw/uart2"};
            kickos::test::events_reset();
            g_read_rc = 1;
            g_write_rc = 2;
            g_tries.clear();
            g_wrote.clear();
            g_event_ns.clear();
            g_raised_for_good = false;
            g_try_ns = 0;
            g_now = 1000;
            g_empty_at = 0;
            g_wakes.clear();
            g_service_until = 0;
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
            EXPECT_EQ(kos_uart_read(&uart_, b, 1u, KOS_POLL), -KOS_EBADF);
            EXPECT_EQ(kos_uart_write(&uart_, b, 1u, KOS_POLL), -KOS_EBADF);
            EXPECT_EQ(kos_uart_flush(&uart_, KOS_POLL), -KOS_EBADF);
            EXPECT_EQ(kos_uart_close(&uart_), 0);
            EXPECT_TRUE(g_calls.empty()) << "a closed handle reaches neither side";
        }

        struct kos_uart_stats stats_ = {};
        struct kos_uart uart_ = {};
        struct kos_uart_config cfg_ = {};
    };
}

static int32_t next_try(int32_t otherwise)
{
    g_now += g_try_ns;
    if (g_now > NOW_MAX)
    {
        ADD_FAILURE() << "a call that never ends";
        return -KOS_EIO;
    }
    if (g_tries.empty())
    {
        return otherwise;
    }
    int32_t const rc = g_tries.front();
    g_tries.pop_front();
    return rc;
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
        return next_try(g_read_rc);
    }

    int32_t write(struct kos_uart*, unsigned char const*, uint32_t n)
    {
        g_calls.push_back("engine write");
        g_wrote.push_back(n);
        if (n == 0u)
        {
            return 0;
        }
        return next_try(g_write_rc);
    }

    bool drained(struct kos_uart*)
    {
        g_calls.push_back("engine drained");
        return g_now >= g_empty_at;
    }

    int32_t close(struct kos_uart*)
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

extern "C" int64_t kickos_monotonic_now(void)
{
    return g_now;
}

extern "C" void kos_sleep_until(kos_monotonic_t until)
{
    EXPECT_GT(until.ns, g_now) << "a sleep that ends before it starts";
    g_wakes.push_back(until.ns);
    g_now = until.ns;
}

extern "C" int kos_notify_wait(kos_cap_t notify, uint32_t mask, kos_monotonic_t until, uint32_t*)
{
    EXPECT_EQ(notify, NOTE);
    EXPECT_EQ(mask, 4u);
    g_calls.push_back("wait");
    if (g_raised_for_good)
    {
        return 0; // what is raised already comes ahead of the deadline
    }
    if (g_event_ns.empty() or g_event_ns.front() >= until.ns - g_now)
    {
        g_now = until.ns;
        return -KOS_ETIMEDOUT;
    }
    g_now += g_event_ns.front();
    g_event_ns.pop_front();
    return 0;
}

// The service answers a CONFIGURE with g_service_rc and refuses every other request.
extern "C" int32_t kos_call(kos_cap_t ep, void* buf, size_t, size_t, kos_monotonic_t until)
{
    EXPECT_EQ(ep, EP);
    g_service_until = until.ns;
    struct kos_uart_req req;
    memcpy(&req, buf, sizeof(req));
    char const* const names[] = {"service configure", "service write", "service read", "service stats",
                                 "service mode", "service drain"};
    g_calls.push_back(names[req.op]);
    int32_t result = -KOS_EACCES;
    if (req.op == KOS_UART_CONFIGURE)
    {
        g_asked = req;
        result = g_service_rc;
    }
    return static_cast<int32_t>(kos_answer_put(buf, result, 0u));
}

TEST_F(UartFront, a_name_opens_the_window_its_raw_device_is_granted_as)
{
    EXPECT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), 0);
    EXPECT_EQ(uart_.baud, static_cast<uint32_t>(ENGINE_RATE));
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
    EXPECT_EQ(kos_uart_connect(&uart_, "/dev/uart0", &cfg_, KOS_NEVER), -KOS_EACCES) << "a UART the task drives itself";
    EXPECT_TRUE(g_calls.empty());
    expect_closed();
    g_unused_rc = -KOS_ENOENT;
    EXPECT_EQ(kos_uart_connect(&uart_, "/dev/uart0", &cfg_, KOS_NEVER), -KOS_ENOENT);
    EXPECT_TRUE(g_calls.empty());
    expect_closed();
}

TEST_F(UartFront, a_task_with_both_ways_to_one_name_gets_the_one_it_asks_for)
{
    g_used = "/dev/uart0";
    EXPECT_EQ(kos_uart_connect(&uart_, "/dev/uart0", &cfg_, KOS_NEVER), 0);
    EXPECT_EQ(uart_.baud, static_cast<uint32_t>(SERVICE_RATE));
    struct kos_uart own = {};
    EXPECT_EQ(kos_uart_open(&own, "/dev/uart0", &cfg_), 0);
    EXPECT_EQ(own.baud, static_cast<uint32_t>(ENGINE_RATE));
    EXPECT_EQ(g_calls, (Calls{"service configure", "engine open"}));
}

TEST_F(UartFront, a_connect_asks_the_service_for_the_setting)
{
    g_used = "/svc/gps";
    cfg_.baud = 57600u;
    cfg_.data_bits = 7u;
    cfg_.parity = KOS_UART_PARITY_EVEN;
    cfg_.stop_bits = 2u;
    EXPECT_EQ(kos_uart_connect(&uart_, "/svc/gps", &cfg_, KOS_NEVER), 0);
    EXPECT_EQ(uart_.baud, static_cast<uint32_t>(SERVICE_RATE));
    EXPECT_EQ(g_asked.baud, 57600u);
    EXPECT_EQ(g_asked.data_bits, 7u);
    EXPECT_EQ(g_asked.parity, KOS_UART_PARITY_EVEN);
    EXPECT_EQ(g_asked.stop_bits, 2u);
}

TEST_F(UartFront, a_refused_open_or_connect_leaves_the_handle_closed)
{
    g_used = "/svc/gps";
    g_service_rc = -KOS_EACCES;
    EXPECT_EQ(kos_uart_connect(&uart_, "/svc/gps", &cfg_, KOS_NEVER), -KOS_EACCES);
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
    ASSERT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), 0);
    EXPECT_EQ(uart_.baud, static_cast<uint32_t>(ENGINE_RATE));
    EXPECT_NE(g_opened_with.stats, nullptr);
    EXPECT_EQ(g_opened_with.baud, 57600u);
    EXPECT_EQ(cfg_.stats, nullptr) << "the caller's own config was written";
}

TEST_F(UartFront, a_malformed_config_is_refused_before_the_name_is_looked_up)
{
    cfg_.rsv = 1u;
    EXPECT_EQ(kos_uart_open(&uart_, "/dev/uart1", &cfg_), -KOS_EINVAL);
    expect_closed();
    EXPECT_EQ(kos_uart_connect(&uart_, "/svc/gps", &cfg_, KOS_NEVER), -KOS_EINVAL);
    expect_closed();
}

TEST_F(UartFront, a_null_argument_is_refused_before_anything_is_asked)
{
    EXPECT_EQ(kos_uart_open(nullptr, "/dev/uart0", &cfg_), -KOS_EINVAL);
    EXPECT_EQ(kos_uart_open(&uart_, nullptr, &cfg_), -KOS_EINVAL);
    EXPECT_EQ(kos_uart_open(&uart_, "/dev/uart0", nullptr), -KOS_EINVAL);
    EXPECT_EQ(kos_uart_open_window(nullptr, PLACE, "/raw/uart2", &cfg_), -KOS_EINVAL);
    EXPECT_EQ(kos_uart_open_window(&uart_, PLACE, "/raw/uart2", nullptr), -KOS_EINVAL);
    EXPECT_EQ(kos_uart_connect(nullptr, "/svc/gps", &cfg_, KOS_NEVER), -KOS_EINVAL);
    EXPECT_EQ(kos_uart_connect(&uart_, nullptr, &cfg_, KOS_NEVER), -KOS_EINVAL);
    EXPECT_EQ(kos_uart_connect(&uart_, "/svc/gps", nullptr, KOS_NEVER), -KOS_EINVAL);
    unsigned char b[1] = {};
    EXPECT_EQ(kos_uart_read(nullptr, b, 1u, KOS_POLL), -KOS_EINVAL);
    EXPECT_EQ(kos_uart_write(nullptr, b, 1u, KOS_POLL), -KOS_EINVAL);
    EXPECT_EQ(kos_uart_flush(nullptr, KOS_NEVER), -KOS_EINVAL);
    EXPECT_EQ(kos_uart_close(nullptr), -KOS_EINVAL);
    EXPECT_TRUE(g_calls.empty());
}

TEST_F(UartFront, an_own_uart_makes_every_call_on_the_engine)
{
    ASSERT_EQ(kos_uart_open_window(&uart_, PLACE, "/raw/uart2", &cfg_), 0);
    EXPECT_EQ(uart_.baud, static_cast<uint32_t>(ENGINE_RATE));
    unsigned char b[4] = {};
    EXPECT_EQ(kos_uart_read(&uart_, b, sizeof(b), KOS_POLL), 1);
    EXPECT_EQ(kos_uart_write(&uart_, b, sizeof(b), KOS_POLL), 2);
    EXPECT_EQ(kos_uart_flush(&uart_, KOS_NEVER), 0);
    EXPECT_TRUE(g_wakes.empty()) << "nothing to wait for";
    EXPECT_EQ(kos_uart_close(&uart_), 0);
    EXPECT_EQ(g_calls, (Calls{"engine open", "engine read", "engine write", "engine drained", "engine close"}));
    expect_closed();
}

// Twelve bits at 115200, rounded up.
constexpr int64_t CHARACTER = 104167;

TEST_F(UartFront, a_flush_looks_once_a_character_until_the_bytes_have_left)
{
    ASSERT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), 0);
    // Far past any bound of a FIFO's worth.
    g_empty_at = 1000 + 900 * CHARACTER + 1;
    EXPECT_EQ(kos_uart_flush(&uart_, KOS_NEVER), 0);
    EXPECT_EQ(g_now, 1000 + 901 * CHARACTER) << "within a character of the last bit";
    EXPECT_EQ(g_wakes.size(), 901u);

    // At the rate really set.
    ASSERT_EQ(kos_uart_close(&uart_), 0);
    g_engine_rc = 1200;
    ASSERT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), 0);
    g_wakes.clear();
    g_empty_at = g_now + 1;
    int64_t const began = g_now;
    EXPECT_EQ(kos_uart_flush(&uart_, KOS_NEVER), 0);
    EXPECT_EQ(g_now, began + 10000000);
}

TEST_F(UartFront, a_flush_ends_at_its_deadline)
{
    ASSERT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), 0);
    g_empty_at = INT64_MAX;
    kos_monotonic_t const until = {g_now + 10 * CHARACTER + 7};
    EXPECT_EQ(kos_uart_flush(&uart_, until), -KOS_ETIMEDOUT);
    EXPECT_EQ(g_now, until.ns);
    EXPECT_EQ(kos_uart_flush(&uart_, until), -KOS_ETIMEDOUT) << "passed already";
    g_wakes.clear();
    EXPECT_EQ(kos_uart_flush(&uart_, KOS_POLL), -KOS_EAGAIN);
    EXPECT_TRUE(g_wakes.empty()) << "a test alone waits for nothing";
    g_empty_at = 0;
    EXPECT_EQ(kos_uart_flush(&uart_, KOS_POLL), 0);
    EXPECT_EQ(kos_uart_flush(&uart_, until), 0) << "a deadline that passed asks once too";
}

// What the open's early byte needs: the line armed ahead of the UART, and nothing taken.
TEST_F(UartFront, the_open_takes_the_event_of_the_uart_s_lines_and_arms_them_first)
{
    kickos::test::g_events["/raw/uart2"] = {NOTE, 2u};
    kickos::test::g_on_arm = [] { g_calls.push_back("arm"); };
    ASSERT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), 0);
    EXPECT_EQ(g_calls, (Calls{"arm", "engine open"}));
    ASSERT_EQ(kickos::test::g_arms.size(), 1u);
    EXPECT_EQ(kickos::test::g_arms[0].device, "/raw/uart2");
    EXPECT_EQ(kickos::test::g_arms[0].bits, 2u);
    EXPECT_EQ(uart_.event.notification, NOTE);
    EXPECT_EQ(uart_.event.bits, 2u);
}

TEST_F(UartFront, a_refused_config_arms_nothing)
{
    kickos::test::g_events["/raw/uart2"] = {NOTE, 2u};
    cfg_.rsv = 1u;
    EXPECT_EQ(kos_uart_open_window(&uart_, PLACE, "/raw/uart2", &cfg_), -KOS_EINVAL);
    EXPECT_TRUE(kickos::test::g_arms.empty());
    EXPECT_TRUE(g_calls.empty());
    expect_closed();
}

TEST_F(UartFront, a_uart_the_task_does_not_watch_opens_to_be_polled)
{
    ASSERT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), 0);
    EXPECT_EQ(uart_.event.bits, 0u);
    EXPECT_TRUE(kickos::test::g_arms.empty());
}

TEST_F(UartFront, an_event_the_caller_gives_is_the_one_used)
{
    kickos::test::g_events["/raw/uart2"] = {NOTE, 1u};
    cfg_.event = {NOTE + 1u, 8u};
    ASSERT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), 0);
    EXPECT_EQ(uart_.event.notification, NOTE + 1u);
    EXPECT_EQ(uart_.event.bits, 8u);
    cfg_.event = {NOTE, 0u};
    EXPECT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), -KOS_EINVAL) << "half an event";
    expect_closed();
    cfg_.event = {};
    kickos::test::g_arm_rc = -KOS_EPERM;
    EXPECT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), -KOS_EPERM) << "a thread off the line's core";
    expect_closed();
}

TEST_F(UartFront, a_connect_carries_the_event_of_the_path_and_arms_nothing)
{
    g_used = "/svc/gps";
    kickos::test::g_events["/svc/gps"] = {NOTE, 4u};
    cfg_.event = {NOTE + 1u, 8u};
    ASSERT_EQ(kos_uart_connect(&uart_, "/svc/gps", &cfg_, KOS_NEVER), 0);
    EXPECT_EQ(uart_.event.notification, NOTE) << "the service's, whatever the config says";
    EXPECT_EQ(uart_.event.bits, 4u);
    EXPECT_TRUE(kickos::test::g_arms.empty());
}

TEST_F(UartFront, nothing_now_is_eagain)
{
    ASSERT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), 0);
    unsigned char b[4] = {};
    g_read_rc = -KOS_EAGAIN;
    EXPECT_EQ(kos_uart_read(&uart_, b, sizeof(b), KOS_POLL), -KOS_EAGAIN);
    g_read_rc = 0;
    EXPECT_EQ(kos_uart_read(&uart_, b, sizeof(b), KOS_POLL), 0) << "every word damaged, and maybe more behind them";
    g_write_rc = 0;
    EXPECT_EQ(kos_uart_write(&uart_, b, sizeof(b), KOS_POLL), -KOS_EAGAIN);
    EXPECT_EQ(kos_uart_write(&uart_, b, 0u, KOS_POLL), 0) << "nothing to send is no refusal";
}

TEST_F(UartFront, a_read_with_a_deadline_waits_for_a_first_byte_and_no_longer)
{
    ASSERT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), 0);
    uart_.event = {NOTE, 4u};
    g_calls.clear();
    unsigned char b[4] = {};
    kos_monotonic_t const until = {g_now + 100};
    EXPECT_EQ(kos_uart_read(&uart_, b, sizeof(b), until), 1) << "a byte is there";
    EXPECT_EQ(g_calls, (Calls{"engine read"}));

    g_calls.clear();
    g_tries = {-KOS_EAGAIN, 0, -KOS_EAGAIN, 2};
    g_event_ns = {10, 10};
    EXPECT_EQ(kos_uart_read(&uart_, b, sizeof(b), until), 2);
    EXPECT_EQ(g_calls, (Calls{"engine read", "engine write", "wait", "engine read", "engine read", "engine write",
                              "wait", "engine read"}))
        << "words all dropped are no reason to wait, and a wake with nothing is one to wait again";
    EXPECT_EQ(g_wrote, (std::vector<uint32_t>{0u, 0u})) << "a transmit interrupt left armed would end the wait";

    g_read_rc = -KOS_EAGAIN;
    EXPECT_EQ(kos_uart_read(&uart_, b, sizeof(b), until), -KOS_ETIMEDOUT);
    EXPECT_EQ(g_now, until.ns);
    EXPECT_EQ(kos_uart_read(&uart_, b, 0u, until), 0);
}

TEST_F(UartFront, a_write_with_a_deadline_waits_for_room_until_all_is_taken)
{
    ASSERT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), 0);
    uart_.event = {NOTE, 4u};
    g_calls.clear();
    unsigned char b[6] = {};
    kos_monotonic_t const until = {g_now + 100};
    g_tries = {2, -KOS_EAGAIN, 0, 4};
    g_event_ns = {10, 10, 10};
    EXPECT_EQ(kos_uart_write(&uart_, b, sizeof(b), until), 6);
    EXPECT_EQ(g_wrote, (std::vector<uint32_t>{6u, 4u, 4u, 4u}));
    EXPECT_EQ(g_now, until.ns - 70);

    g_wrote.clear();
    g_tries = {2, -KOS_EAGAIN};
    g_event_ns = {10};
    EXPECT_EQ(kos_uart_write(&uart_, b, sizeof(b), until), 2) << "what it took by then";
    EXPECT_EQ(g_now, until.ns);
    EXPECT_EQ(g_wrote, (std::vector<uint32_t>{6u, 4u, 0u})) << "the last one disarms the transmit interrupt";

    g_write_rc = -KOS_EAGAIN;
    EXPECT_EQ(kos_uart_write(&uart_, b, sizeof(b), {g_now + 5}), -KOS_ETIMEDOUT);
}

// The event is of both directions: what the caller does not serve raises it for good.
TEST_F(UartFront, an_event_that_never_stops_does_not_outlast_the_deadline)
{
    ASSERT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), 0);
    uart_.event = {NOTE, 4u};
    unsigned char b[4] = {};
    g_read_rc = -KOS_EAGAIN;
    g_write_rc = -KOS_EAGAIN;
    for (int direction = 0; direction < 2; direction++)
    {
        kos_monotonic_t const until = {g_now + 100};
        g_raised_for_good = true;
        g_try_ns = 1;
        int32_t rc = 0;
        if (direction == 0)
        {
            rc = kos_uart_read(&uart_, b, sizeof(b), until);
        }
        else
        {
            rc = kos_uart_write(&uart_, b, sizeof(b), until);
        }
        EXPECT_EQ(rc, -KOS_ETIMEDOUT);
        EXPECT_EQ(g_now, until.ns);
    }

    kos_monotonic_t const until = {g_now + 100};
    g_read_rc = 0;
    EXPECT_EQ(kos_uart_read(&uart_, b, sizeof(b), until), -KOS_ETIMEDOUT) << "nothing but damaged bytes";
    EXPECT_EQ(g_now, until.ns);
}

TEST_F(UartFront, a_deadline_with_no_event_to_wait_for_is_refused)
{
    ASSERT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), 0);
    ASSERT_EQ(uart_.event.bits, 0u);
    g_calls.clear();
    unsigned char b[4] = {};
    for (kos_monotonic_t const until : {KOS_NEVER, kos_monotonic_t{g_now + 1}})
    {
        EXPECT_EQ(kos_uart_read(&uart_, b, sizeof(b), until), -KOS_ENOTSUP);
        EXPECT_EQ(kos_uart_write(&uart_, b, sizeof(b), until), -KOS_ENOTSUP);
    }
    EXPECT_TRUE(g_calls.empty());
}

TEST_F(UartFront, a_close_the_engine_refuses_leaves_the_handle_open)
{
    ASSERT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), 0);
    EXPECT_EQ(uart_.baud, static_cast<uint32_t>(ENGINE_RATE));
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
    ASSERT_EQ(kos_uart_connect(&uart_, "/svc/gps", &cfg_, KOS_NEVER), 0);
    EXPECT_EQ(uart_.baud, static_cast<uint32_t>(SERVICE_RATE));
    unsigned char b[4] = {};
    EXPECT_EQ(kos_uart_read(&uart_, b, sizeof(b), KOS_POLL), -KOS_EACCES);
    EXPECT_EQ(kos_uart_write(&uart_, b, sizeof(b), KOS_POLL), -KOS_EACCES);
    EXPECT_EQ(kos_uart_flush(&uart_, KOS_NEVER), -KOS_EACCES);
    EXPECT_EQ(kos_uart_flush(&uart_, KOS_POLL), -KOS_EACCES);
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
    ASSERT_EQ(kos_uart_open(&own, "/dev/uart0", &cfg_), 0);
    EXPECT_EQ(own.baud, static_cast<uint32_t>(ENGINE_RATE));
    ASSERT_EQ(kos_uart_connect(&uart_, "/svc/gps", &cfg_, KOS_NEVER), 0);
    EXPECT_EQ(uart_.baud, static_cast<uint32_t>(SERVICE_RATE));
    g_calls.clear();
    unsigned char b[1] = {};
    EXPECT_EQ(kos_uart_read(&own, b, 1u, KOS_POLL), 1);
    EXPECT_EQ(kos_uart_read(&uart_, b, 1u, KOS_POLL), -KOS_EACCES);
    EXPECT_EQ(g_calls, (Calls{"engine read", "service read"}));
}

TEST_F(UartFront, a_handle_opened_again_keeps_nothing_of_the_first_open)
{
    g_used = "/svc/gps";
    ASSERT_EQ(kos_uart_connect(&uart_, "/svc/gps", &cfg_, KOS_NEVER), 0);
    EXPECT_EQ(uart_.baud, static_cast<uint32_t>(SERVICE_RATE));
    ASSERT_EQ(kos_uart_open(&uart_, "/dev/uart0", &cfg_), 0);
    EXPECT_EQ(uart_.baud, static_cast<uint32_t>(ENGINE_RATE));
    EXPECT_EQ(uart_.ep, 0u);
    ASSERT_EQ(kos_uart_connect(&uart_, "/svc/gps", &cfg_, KOS_NEVER), 0);
    EXPECT_EQ(uart_.baud, static_cast<uint32_t>(SERVICE_RATE));
    EXPECT_EQ(uart_.regs, 0u);
}
