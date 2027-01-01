// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The UART class on a served UART (user/src/uart_connect.cc): its messages answered by a service of two queues,
// or by a reply forged here.

#include <kickos/driver/uart.h>

#include <kickos/sys/byte_ring.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/rights.h>

#include <gtest/gtest.h>

#include <algorithm>

#include <stdint.h>
#include <string.h>

#include <deque>
#include <functional>
#include <vector>

namespace
{
    constexpr kos_cap_t EP = 5u;
    constexpr char NAME[] = "/svc/uart";
    constexpr uint32_t ALL = KOS_RIGHT_WRITE | KOS_RIGHT_READ | KOS_RIGHT_CONFIG;
    constexpr uint32_t WRITE_MAX = KOS_EP_MSG_MAX - sizeof(struct kos_uart_req);
    constexpr uint32_t READ_MAX = WRITE_MAX; // one piece either way
    constexpr uint32_t TX_ROOM = 1023u;
    constexpr uint32_t RX_ROOM = 511u;

    unsigned char g_tx_bytes[TX_ROOM + 1u];
    unsigned char g_rx_bytes[RX_ROOM + 1u];
    struct kos_byte_ring g_tx;
    struct kos_byte_ring g_rx;
    uint32_t g_badge = ALL;

    // Every request sent, in order.
    std::vector<struct kos_uart_req> g_sent;
    // From the call of this index on, kos_call answers g_call_rc in place of the service.
    uint32_t g_fail_from = UINT32_MAX;
    int32_t g_call_rc = 0;
    // From the call of this index on, a reply of g_forged_size bytes, g_forged at its head.
    uint32_t g_forge_from = UINT32_MAX;
    int32_t g_forged = 0;
    int32_t g_forged_size = 0;
    int64_t g_now = 0;
    std::vector<int64_t> g_untils; // the deadline of every call
    // The service holds no more drains or changes for this many calls.
    uint32_t g_full = 0u;
    int64_t g_answer_ns = 0; // how long the service keeps a request, past any deadline for INT64_MAX

    class UartProxy : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            kos_byte_ring_init(&g_tx, g_tx_bytes, sizeof(g_tx_bytes));
            kos_byte_ring_init(&g_rx, g_rx_bytes, sizeof(g_rx_bytes));
            g_badge = ALL;
            g_sent.clear();
            g_fail_from = UINT32_MAX;
            g_forge_from = UINT32_MAX;
            g_forged = 0;
            g_now = 1000000;
            g_full = 0u;
            g_answer_ns = 0;
            cfg_.stats = &stats_;
            cfg_.baud = 115200u;
            cfg_.data_bits = 8u;
            cfg_.stop_bits = 1u;
            ASSERT_EQ(kos_uart_connect(&uart_, NAME, &cfg_, KOS_NEVER), 0);
            EXPECT_EQ(uart_.baud, 115199u);
            stats_ = {};
            g_sent.clear();
            g_untils.clear();
            for (uint32_t i = 0; i < sizeof(src_); i++)
            {
                src_[i] = static_cast<unsigned char>(i * 7u + 1u);
            }
        }

        void received(uint32_t n)
        {
            ASSERT_EQ(kos_byte_ring_push(&g_rx, src_, n), n);
        }

        // An answer of `result` with `data` bytes behind it.
        void forge(int32_t result, int32_t data = 0)
        {
            g_forge_from = 0u;
            g_forged = result;
            g_forged_size = KOS_ANSWER_DATA + data;
        }

        struct kos_uart_stats stats_ = {};
        struct kos_uart_config cfg_ = {};
        struct kos_uart uart_ = {};
        unsigned char src_[TX_ROOM + 1u];
        unsigned char dst_[TX_ROOM + 1u] = {};
    };

    // The service: the reply to `req` in place of it, its length.
    int32_t answered(struct kos_uart_req const& req, unsigned char* msg)
    {
        int32_t result = 0;
        size_t data = 0u;
        uint32_t right = KOS_RIGHT_WRITE;
        if (req.op == KOS_UART_READ)
        {
            right = KOS_RIGHT_READ;
        }
        if (not kos_badge_grants(g_badge, right))
        {
            result = -KOS_EACCES;
        }
        else if (req.op == KOS_UART_WRITE)
        {
            result = static_cast<int32_t>(kos_byte_ring_push(&g_tx, msg + sizeof(req), req.len));
        }
        else if (req.op == KOS_UART_READ)
        {
            data = kos_byte_ring_pop(&g_rx, msg + KOS_ANSWER_DATA, req.len);
            result = static_cast<int32_t>(data);
        }
        return static_cast<int32_t>(kos_answer_put(msg, result, data));
    }
}

// What the service raises to this task, none in one that does not watch the path.
static struct kos_event g_event = {};

extern "C"
{
    int64_t kickos_monotonic_now(void)
    {
        return g_now;
    }

    void kos_sleep_until(kos_monotonic_t until)
    {
        g_now = std::max(g_now, until.ns);
    }

    // As the kernel: a call under KOS_POLL has no answer in time, and one whose deadline passed sends nothing.
    int32_t kos_call(kos_cap_t ep, void* buf, size_t, size_t, kos_monotonic_t until)
    {
        EXPECT_EQ(ep, EP);
        if (until.ns <= kos_monotonic_t(KOS_POLL).ns)
        {
            return -KOS_EAGAIN;
        }
        if (until.ns <= g_now)
        {
            return -KOS_ETIMEDOUT;
        }
        g_untils.push_back(until.ns);
        uint32_t const at = static_cast<uint32_t>(g_sent.size());
        struct kos_uart_req req;
        memcpy(&req, buf, sizeof(req));
        g_sent.push_back(req);
        if (at >= g_fail_from)
        {
            return g_call_rc;
        }
        if (at >= g_forge_from)
        {
            memcpy(buf, &g_forged, sizeof(g_forged));
            return g_forged_size;
        }
        if (req.op == KOS_UART_CONFIGURE or req.op == KOS_UART_DRAIN)
        {
            if (g_full != 0u)
            {
                g_full--;
                return static_cast<int32_t>(kos_answer_put(buf, -KOS_EAGAIN, 0u));
            }
            if ((req.flags & KOS_UART_F_NONBLOCK) == 0u and g_answer_ns >= until.ns - g_now)
            {
                g_now = until.ns;
                return -KOS_ETIMEDOUT;
            }
        }
        if (req.op == KOS_UART_CONFIGURE)
        {
            return static_cast<int32_t>(kos_answer_put(buf, static_cast<int32_t>(req.baud) - 1, 0u));
        }
        return answered(req, static_cast<unsigned char*>(buf));
    }
}

extern "C"
{
    int kos_find_endpoint(char const* path, kos_cap_t* out)
    {
        EXPECT_STREQ(path, NAME);
        *out = EP;
        return 0;
    }

    int kos_find_event(char const* name, struct kos_event* out)
    {
        EXPECT_STREQ(name, NAME);
        *out = g_event;
        if (g_event.bits == 0u)
        {
            return -KOS_ENOENT;
        }
        return 0;
    }
}

// What the service does before it raises the event, one entry a wait, and nothing past the last.
static std::deque<std::function<void()>> g_raises;

extern "C" int kos_notify_wait(kos_cap_t notify, uint32_t mask, kos_monotonic_t until, uint32_t*)
{
    EXPECT_EQ(notify, 0x42u);
    EXPECT_EQ(mask, 4u);
    if (g_raises.empty())
    {
        g_now = until.ns;
        return -KOS_ETIMEDOUT;
    }
    g_raises.front()();
    g_raises.pop_front();
    return 0;
}

TEST_F(UartProxy, a_read_with_a_deadline_waits_for_the_service_to_have_a_byte)
{
    uart_.event = {0x42u, 4u};
    kos_monotonic_t const until = {g_now + 5000};
    g_raises = {[] {}, [this] { received(3u); }};
    EXPECT_EQ(kos_uart_read(&uart_, dst_, 8u, until), 3);
    EXPECT_EQ(memcmp(dst_, src_, 3u), 0);
    EXPECT_EQ(g_untils, (std::vector<int64_t>(3u, until.ns))) << "each call ends by it too";
    EXPECT_EQ(kos_uart_read(&uart_, dst_, 8u, until), -KOS_ETIMEDOUT);
    EXPECT_EQ(g_now, until.ns);

    g_raises = {[] { g_fail_from = 0u; g_call_rc = -KOS_ECONNREFUSED; }};
    EXPECT_EQ(kos_uart_read(&uart_, dst_, 8u, KOS_NEVER), -KOS_ECONNREFUSED) << "the death of the service wakes it";
}

TEST_F(UartProxy, a_write_with_a_deadline_goes_on_as_the_service_makes_room)
{
    uart_.event = {0x42u, 4u};
    kos_monotonic_t const until = {g_now + 5000};
    unsigned char left[TX_ROOM];
    g_raises = {[&left] { (void)kos_byte_ring_pop(&g_tx, left, sizeof(left)); }};
    ASSERT_EQ(kos_uart_write(&uart_, src_, sizeof(src_), until), static_cast<int32_t>(sizeof(src_)));
    EXPECT_EQ(memcmp(left, src_, TX_ROOM), 0);
    unsigned char last = 0u;
    ASSERT_EQ(kos_byte_ring_pop(&g_tx, &last, 1u), 1u);
    EXPECT_EQ(last, src_[TX_ROOM]) << "where the short answer stopped";

    ASSERT_EQ(kos_byte_ring_push(&g_tx, src_, TX_ROOM), TX_ROOM);
    EXPECT_EQ(kos_uart_write(&uart_, src_, 4u, until), -KOS_ETIMEDOUT);
    EXPECT_EQ(g_now, until.ns);
}

// A service that dies with a piece in hand may have sent it.
TEST_F(UartProxy, a_write_never_sends_a_piece_again_after_a_refusal)
{
    uart_.event = {0x42u, 4u};
    g_raises = {[] { g_fail_from = UINT32_MAX; }};
    g_fail_from = 1u;
    g_call_rc = -KOS_EPIPE;
    EXPECT_EQ(kos_uart_write(&uart_, src_, WRITE_MAX + 5u, {g_now + 5000}), static_cast<int32_t>(WRITE_MAX));
    EXPECT_EQ(g_sent.size(), 2u);
    EXPECT_EQ(g_raises.size(), 1u) << "no wait for the next service";
    g_raises.clear();
}

TEST_F(UartProxy, a_connect_carries_the_event_of_the_path_it_watches)
{
    struct kos_uart u = {};
    g_event = {0x42u, 4u};
    ASSERT_EQ(kos_uart_connect(&u, NAME, &cfg_, KOS_NEVER), 0);
    EXPECT_EQ(u.event.notification, 0x42u);
    EXPECT_EQ(u.event.bits, 4u);
    g_event = {};
    ASSERT_EQ(kos_uart_connect(&u, NAME, &cfg_, KOS_NEVER), 0);
    EXPECT_EQ(u.event.bits, 0u);
}

TEST_F(UartProxy, a_connect_keeps_the_channel_s_rate_and_binds_the_handle)
{
    struct kos_uart u = {};
    EXPECT_EQ(kos_uart_connect(&u, NAME, &cfg_, KOS_NEVER), 0);
    EXPECT_EQ(u.baud, 115199u);
    EXPECT_EQ(u.ep, EP);
    EXPECT_EQ(u.regs, 0u);
    EXPECT_EQ(u.stats, &stats_);
    EXPECT_EQ(kos_counter_load(&stats_.measured), static_cast<uint32_t>(KOS_UART_STAT_RX_BYTES));
}

TEST_F(UartProxy, a_connect_sends_the_whole_setting)
{
    struct kos_uart u = {};
    cfg_.baud = 9600u;
    cfg_.data_bits = 7u;
    cfg_.parity = KOS_UART_PARITY_ODD;
    cfg_.stop_bits = 2u;
    EXPECT_EQ(kos_uart_connect(&u, NAME, &cfg_, KOS_NEVER), 0);
    EXPECT_EQ(u.baud, 9599u);
    ASSERT_EQ(g_sent.size(), 1u);
    EXPECT_EQ(g_sent[0].op, KOS_UART_CONFIGURE);
    EXPECT_EQ(g_sent[0].baud, 9600u);
    EXPECT_EQ(g_sent[0].data_bits, 7u);
    EXPECT_EQ(g_sent[0].parity, KOS_UART_PARITY_ODD);
    EXPECT_EQ(g_sent[0].stop_bits, 2u);
}

TEST_F(UartProxy, a_refused_connect_leaves_the_handle_closed_and_states_no_counter)
{
    struct kos_uart u = {};
    forge(-KOS_EACCES);
    EXPECT_EQ(kos_uart_connect(&u, NAME, &cfg_, KOS_NEVER), -KOS_EACCES);
    g_fail_from = 0u;
    g_call_rc = -KOS_ECONNREFUSED;
    EXPECT_EQ(kos_uart_connect(&u, NAME, &cfg_, KOS_NEVER), -KOS_ECONNREFUSED);
    EXPECT_EQ(u.calls, nullptr);
    EXPECT_EQ(kos_counter_load(&stats_.measured), 0u);
}

TEST_F(UartProxy, a_connect_answered_with_a_rate_of_0_is_an_io_error)
{
    struct kos_uart u = {};
    forge(0);
    EXPECT_EQ(kos_uart_connect(&u, NAME, &cfg_, KOS_NEVER), -KOS_EIO);
    EXPECT_EQ(u.calls, nullptr);
}

TEST_F(UartProxy, a_read_past_one_message_asks_again_until_the_service_has_no_more)
{
    received(RX_ROOM);
    ASSERT_EQ(kos_uart_read(&uart_, dst_, sizeof(dst_), KOS_POLL), static_cast<int32_t>(RX_ROOM));
    EXPECT_EQ(memcmp(dst_, src_, RX_ROOM), 0);
    ASSERT_EQ(g_sent.size(), RX_ROOM / READ_MAX + 1u) << "the last one came back short";
    EXPECT_EQ(g_sent[0].len, READ_MAX);
    EXPECT_EQ(g_sent[1].len, READ_MAX);
    EXPECT_EQ(kos_counter_load(&stats_.rx_bytes), RX_ROOM);
}

TEST_F(UartProxy, a_handle_with_no_counters_reads)
{
    struct kos_uart u = {};
    cfg_.stats = nullptr;
    ASSERT_EQ(kos_uart_connect(&u, NAME, &cfg_, KOS_NEVER), 0);
    received(1u);
    EXPECT_EQ(kos_uart_read(&u, dst_, sizeof(dst_), KOS_POLL), 1);
}

TEST_F(UartProxy, a_read_stops_at_n)
{
    received(RX_ROOM);
    ASSERT_EQ(kos_uart_read(&uart_, dst_, READ_MAX + 2u, KOS_POLL), static_cast<int32_t>(READ_MAX + 2u));
    ASSERT_EQ(g_sent.size(), 2u);
    EXPECT_EQ(g_sent[1].len, 2u);
    EXPECT_EQ(memcmp(dst_, src_, READ_MAX + 2u), 0);
    EXPECT_EQ(dst_[READ_MAX + 2u], 0u);
    EXPECT_EQ(kos_byte_ring_used(&g_rx), RX_ROOM - READ_MAX - 2u);
}

TEST_F(UartProxy, a_read_of_an_empty_receiver_returns_0)
{
    EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u, KOS_POLL), -KOS_EAGAIN);
    EXPECT_EQ(g_sent.size(), 1u);
}

TEST_F(UartProxy, a_write_past_one_message_goes_on_until_the_service_takes_one_short)
{
    ASSERT_EQ(kos_uart_write(&uart_, src_, sizeof(src_), KOS_POLL), static_cast<int32_t>(TX_ROOM));
    ASSERT_EQ(g_sent.size(), TX_ROOM / WRITE_MAX + 1u);
    EXPECT_EQ(g_sent[0].len, WRITE_MAX);
    unsigned char queued[TX_ROOM];
    ASSERT_EQ(kos_byte_ring_pop(&g_tx, queued, sizeof(queued)), TX_ROOM);
    EXPECT_EQ(memcmp(queued, src_, TX_ROOM), 0) << "a message carried other bytes than the caller's next ones";
    EXPECT_EQ(kos_counter_load(&stats_.tx_bytes), 0u) << "the service counts them";
}

TEST_F(UartProxy, a_write_the_service_takes_whole_returns_n)
{
    EXPECT_EQ(kos_uart_write(&uart_, src_, 300u, KOS_POLL), 300);
    ASSERT_EQ(g_sent.size(), 2u);
    EXPECT_EQ(g_sent[1].len, 300u - WRITE_MAX);
}

TEST_F(UartProxy, a_write_into_a_full_queue_returns_0)
{
    ASSERT_EQ(kos_uart_write(&uart_, src_, TX_ROOM, KOS_POLL), static_cast<int32_t>(TX_ROOM));
    EXPECT_EQ(kos_uart_write(&uart_, src_, 1u, KOS_POLL), -KOS_EAGAIN);
}

TEST_F(UartProxy, nothing_to_move_sends_nothing)
{
    EXPECT_EQ(kos_uart_read(&uart_, dst_, 0u, KOS_POLL), 0);
    EXPECT_EQ(kos_uart_write(&uart_, src_, 0u, KOS_POLL), 0);
    EXPECT_TRUE(g_sent.empty());
}

TEST_F(UartProxy, a_call_without_its_right_is_refused)
{
    received(4u);
    g_badge = KOS_RIGHT_WRITE;
    EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u, KOS_POLL), -KOS_EACCES);
    EXPECT_EQ(kos_counter_load(&stats_.rx_bytes), 0u);
    g_badge = KOS_RIGHT_READ;
    EXPECT_EQ(kos_uart_write(&uart_, src_, 4u, KOS_POLL), -KOS_EACCES);
    EXPECT_EQ(kos_uart_flush(&uart_, KOS_NEVER), -KOS_EACCES);
    EXPECT_EQ(kos_uart_flush(&uart_, KOS_POLL), -KOS_EACCES);
}

TEST_F(UartProxy, a_refusal_before_any_byte_moved_is_returned)
{
    g_fail_from = 0u;
    g_call_rc = -KOS_ECONNREFUSED;
    EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u, KOS_POLL), -KOS_ECONNREFUSED);
    EXPECT_EQ(kos_uart_write(&uart_, src_, 4u, KOS_POLL), -KOS_ECONNREFUSED);
    EXPECT_EQ(kos_uart_flush(&uart_, KOS_NEVER), -KOS_ECONNREFUSED);
    EXPECT_EQ(kos_uart_flush(&uart_, KOS_POLL), -KOS_ECONNREFUSED);
}

TEST_F(UartProxy, a_refusal_after_bytes_moved_gives_their_count_and_the_next_call_the_refusal)
{
    received(RX_ROOM);
    g_fail_from = 1u;
    g_call_rc = -KOS_ECONNREFUSED;
    EXPECT_EQ(kos_uart_read(&uart_, dst_, sizeof(dst_), KOS_POLL), static_cast<int32_t>(READ_MAX));
    EXPECT_EQ(kos_counter_load(&stats_.rx_bytes), READ_MAX);
    EXPECT_EQ(kos_uart_read(&uart_, dst_, sizeof(dst_), KOS_POLL), -KOS_ECONNREFUSED);
    g_sent.clear();
    EXPECT_EQ(kos_uart_write(&uart_, src_, sizeof(src_), KOS_POLL), static_cast<int32_t>(WRITE_MAX));
    EXPECT_EQ(kos_uart_write(&uart_, src_, sizeof(src_), KOS_POLL), -KOS_ECONNREFUSED);
}

TEST_F(UartProxy, an_answer_with_no_whole_result_is_an_io_error)
{
    forge(0, -1);
    EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u, KOS_POLL), -KOS_EIO);
    EXPECT_EQ(kos_uart_write(&uart_, src_, 4u, KOS_POLL), -KOS_EIO);
    EXPECT_EQ(kos_uart_flush(&uart_, KOS_NEVER), -KOS_EIO);
    EXPECT_EQ(kos_uart_flush(&uart_, KOS_POLL), -KOS_EIO);
    EXPECT_EQ(kos_uart_connect(&uart_, NAME, &cfg_, KOS_NEVER), -KOS_EIO);
}

TEST_F(UartProxy, an_answer_of_more_than_was_asked_is_an_io_error)
{
    forge(8, 8);
    EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u, KOS_POLL), -KOS_EIO);
    EXPECT_EQ(dst_[0], 0u);
    EXPECT_EQ(dst_[4], 0u) << "written past the caller's buffer";
    EXPECT_EQ(kos_uart_write(&uart_, src_, 4u, KOS_POLL), -KOS_EIO);
}

TEST_F(UartProxy, a_flush_is_one_drain_and_one_under_poll_waits_for_nothing)
{
    kos_monotonic_t const until = {g_now + 5000000};
    EXPECT_EQ(kos_uart_flush(&uart_, until), 0);
    EXPECT_EQ(kos_uart_flush(&uart_, KOS_POLL), 0);
    ASSERT_EQ(g_sent.size(), 2u);
    EXPECT_EQ(g_sent[0].op, KOS_UART_DRAIN);
    EXPECT_EQ(g_sent[0].flags, 0u);
    EXPECT_EQ(g_untils[0], until.ns);
    EXPECT_EQ(g_sent[1].op, KOS_UART_DRAIN);
    EXPECT_EQ(g_sent[1].flags, static_cast<uint8_t>(KOS_UART_F_NONBLOCK));
    forge(-KOS_EAGAIN);
    EXPECT_EQ(kos_uart_flush(&uart_, KOS_POLL), -KOS_EAGAIN) << "bytes left";
    EXPECT_EQ(g_sent.size(), 3u) << "asked once";
    forge(-KOS_EIO);
    EXPECT_EQ(kos_uart_flush(&uart_, until), -KOS_EIO) << "the service's answer is the flush's";
}

// As an own UART answers: the deadline says how long to wait, not whether the bytes have left.
TEST_F(UartProxy, a_flush_past_its_deadline_asks_once_whether_the_bytes_have_left)
{
    for (int64_t const past : {g_now, g_now - 1, int64_t{1}})
    {
        g_sent.clear();
        g_forge_from = UINT32_MAX;
        EXPECT_EQ(kos_uart_flush(&uart_, {past}), 0) << past;
        ASSERT_EQ(g_sent.size(), 1u);
        EXPECT_EQ(g_sent[0].flags, static_cast<uint8_t>(KOS_UART_F_NONBLOCK));
        forge(-KOS_EAGAIN);
        EXPECT_EQ(kos_uart_flush(&uart_, {past}), -KOS_ETIMEDOUT) << "bytes left";
        EXPECT_EQ(g_sent.size(), 2u);
        forge(-KOS_EIO);
        EXPECT_EQ(kos_uart_flush(&uart_, {past}), -KOS_EIO);
    }
}

TEST_F(UartProxy, a_flush_and_a_connect_end_at_their_deadline)
{
    g_answer_ns = INT64_MAX;
    kos_monotonic_t until = {g_now + 5000000};
    EXPECT_EQ(kos_uart_flush(&uart_, until), -KOS_ETIMEDOUT);
    EXPECT_EQ(g_now, until.ns);
    EXPECT_EQ(kos_uart_flush(&uart_, KOS_POLL), 0) << "a line that never moves holds no test";

    struct kos_uart u = {};
    until.ns = g_now + 5000000;
    EXPECT_EQ(kos_uart_connect(&u, NAME, &cfg_, until), -KOS_ETIMEDOUT);
    EXPECT_EQ(g_now, until.ns);
    EXPECT_EQ(u.calls, nullptr);
    EXPECT_EQ(kos_uart_connect(&u, NAME, &cfg_, KOS_POLL), -KOS_EAGAIN);
    EXPECT_EQ(u.calls, nullptr);
    g_answer_ns = 0;
    EXPECT_EQ(kos_uart_connect(&u, NAME, &cfg_, {g_now + 1}), 0);
}

// A full service is not the caller's affair: its deadline is.
TEST_F(UartProxy, a_service_with_no_place_is_asked_again_to_the_deadline)
{
    int64_t const began = g_now;
    g_full = 3u;
    EXPECT_EQ(kos_uart_flush(&uart_, {g_now + 100000000}), 0);
    EXPECT_EQ(g_sent.size(), 4u);
    EXPECT_EQ(g_now - began, 6000000) << "2 ms between two tries";
    g_full = UINT32_MAX;
    kos_monotonic_t until = {g_now + 5000000};
    EXPECT_EQ(kos_uart_flush(&uart_, until), -KOS_ETIMEDOUT);
    EXPECT_EQ(g_now, until.ns) << "the last wait is cut to it";

    struct kos_uart u = {};
    g_full = 2u;
    EXPECT_EQ(kos_uart_connect(&u, NAME, &cfg_, KOS_NEVER), 0);
    g_full = UINT32_MAX;
    until.ns = g_now + 5000000;
    EXPECT_EQ(kos_uart_connect(&u, NAME, &cfg_, until), -KOS_ETIMEDOUT);
    EXPECT_EQ(g_now, until.ns);
}
