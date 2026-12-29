// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The UART class on a served UART (user/src/uart_connect.cc): its messages answered by the
// real service (<kickos/sys/uart_service.h>) over a fake device, or by a reply forged here. The
// doorbell runs the IRQ thread's half of the handshakes in place.

#include <kickos/driver/served.h>
#include <kickos/driver/uart.h>

#include <kickos/sys/driver_service.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/rights.h>
#include <kickos/sys/uart_service.h>

#include <gtest/gtest.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <vector>

namespace uart = kickos::uart;

namespace
{
    constexpr kos_cap_t EP = 5u;
    constexpr char NAME[] = "/svc/uart";
    constexpr uint32_t ALL = KOS_RIGHT_WRITE | KOS_RIGHT_READ | KOS_RIGHT_CONFIG;
    constexpr uint32_t WRITE_MAX = KOS_EP_MSG_MAX - sizeof(struct kos_uart_req);
    constexpr uint32_t READ_MAX = KOS_EP_MSG_MAX - sizeof(struct kos_uart_rsp);
    constexpr uint32_t TX_ROOM = uart::KOS_UART_TX_SIZE - 1u;
    constexpr uint32_t RX_ROOM = uart::KOS_UART_RX_SIZE - 1u;

    alignas(16) uart::Shared g_sh;
    struct kos_uart g_dev = {};
    uint32_t g_badge = ALL;

    // Every request sent, in order.
    std::vector<struct kos_uart_req> g_sent;
    // From the call of this index on, kos_call answers g_call_rc in place of the service.
    uint32_t g_fail_from = UINT32_MAX;
    int32_t g_call_rc = 0;
    // From the call of this index on, a reply of g_forged_size bytes, g_forged at its head.
    uint32_t g_forge_from = UINT32_MAX;
    struct kos_uart_rsp g_forged = {};
    int32_t g_forged_size = 0;
    uint32_t g_forged_rate = 0u;

    int32_t g_device_drained = 0;
    uint32_t g_drained_tests = 0;
    uint32_t g_device_opens = 0;
    uint32_t g_sleeps = 0;

    class UartProxy : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            uart::shared_init(&g_sh);
            g_sh.ucfg.stats = &g_sh.stats;
            g_sh.ucfg.baud = 115200u;
            g_sh.ucfg.data_bits = 8u;
            g_sh.ucfg.stop_bits = 1u;
            g_sh.rate = 115199;
            g_badge = ALL;
            g_sent.clear();
            g_fail_from = UINT32_MAX;
            g_forge_from = UINT32_MAX;
            g_forged = {};
            g_forged_rate = 0u;
            g_device_drained = 0;
            g_drained_tests = 0;
            g_device_opens = 0;
            g_sleeps = 0;
            cfg_.stats = &stats_;
            cfg_.baud = 115200u;
            cfg_.data_bits = 8u;
            cfg_.stop_bits = 1u;
            ASSERT_EQ(kos_uart_connect(&uart_, NAME, &cfg_), 115199);
            stats_ = {};
            g_sent.clear();
            for (uint32_t i = 0; i < sizeof(src_); i++)
            {
                src_[i] = static_cast<unsigned char>(i * 7u + 1u);
            }
        }

        void received(uint32_t n)
        {
            ASSERT_EQ(kos_byte_ring_push(&g_sh.rx, src_, n), n);
        }

        void forge(int32_t status, uint32_t len, int32_t size)
        {
            g_forge_from = 0u;
            g_forged.status = status;
            g_forged.len = static_cast<uint16_t>(len);
            g_forged_size = size;
        }

        struct kos_uart_stats stats_ = {};
        struct kos_uart_config cfg_ = {};
        struct kos_uart uart_ = {};
        unsigned char src_[1024];
        unsigned char dst_[1024] = {};
    };
}

extern "C"
{
    int32_t kos_call(kos_cap_t ep, void* buf, size_t send_len, size_t, kos_monotonic_t)
    {
        EXPECT_EQ(ep, EP);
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
            if (g_forged_rate != 0u)
            {
                memcpy(static_cast<unsigned char*>(buf) + sizeof(g_forged), &g_forged_rate, sizeof(g_forged_rate));
            }
            return g_forged_size;
        }
        return static_cast<int32_t>(
            kickos::console::serve_one<uart::Transport>(&g_sh, g_badge, static_cast<uint8_t*>(buf), send_len));
    }

    // The service's receive loop runs in no case here.
    int kos_reply_recv(kos_reply_t, void*, uintptr_t, struct kos_reply_recv_opts*)
    {
        abort();
    }

    int kos_notify(kos_cap_t)
    {
        (void)uart::flush_answer(g_dev, &g_sh);
        (void)uart::configure_answer(g_dev, &g_sh);
        return 0;
    }

    // Clears the kernel's bit of the word, as a wake with nobody left waiting does.
    int kos_word_wake(uint32_t* word, uint32_t, uint32_t)
    {
        *word &= ~KOS_WORD_WAITERS;
        return 0;
    }

    // Reached only where the IRQ thread's half above did not answer.
    int kos_word_wait(uint32_t*, uint32_t, kos_monotonic_t)
    {
        abort();
    }

    void kos_sleep_for(kos_duration_t)
    {
        g_sleeps++;
    }
}

namespace kickos::driver
{
    int32_t served_endpoint(char const* path)
    {
        EXPECT_STREQ(path, NAME);
        return static_cast<int32_t>(EP);
    }

    void trap()
    {
        abort();
    }
}

namespace kickos::uart
{
    int32_t dev_drained(struct kos_uart*)
    {
        g_drained_tests++;
        return g_device_drained;
    }

    int32_t dev_configure(struct kos_uart*, Shared* sh)
    {
        g_device_opens++;
        sh->ucfg = sh->ask;
        sh->rate = static_cast<int32_t>(sh->ask.baud) - 1;
        return sh->rate;
    }
}

TEST_F(UartProxy, a_connect_returns_the_channel_s_rate_and_binds_the_handle)
{
    struct kos_uart u = {};
    EXPECT_EQ(kos_uart_connect(&u, NAME, &cfg_), 115199);
    EXPECT_EQ(u.ep, EP);
    EXPECT_EQ(u.regs, 0u);
    EXPECT_EQ(u.stats, &stats_);
    EXPECT_EQ(kos_counter_load(&stats_.measured), static_cast<uint32_t>(KOS_UART_STAT_RX_BYTES));
    EXPECT_EQ(g_device_opens, 0u) << "the setting in place";
}

TEST_F(UartProxy, a_connect_sends_the_whole_setting)
{
    struct kos_uart u = {};
    cfg_.baud = 9600u;
    cfg_.data_bits = 7u;
    cfg_.parity = KOS_UART_PARITY_ODD;
    cfg_.stop_bits = 2u;
    EXPECT_EQ(kos_uart_connect(&u, NAME, &cfg_), 9599);
    EXPECT_EQ(g_device_opens, 1u);
    EXPECT_EQ(g_sh.ucfg.baud, 9600u);
    EXPECT_EQ(g_sh.ucfg.data_bits, 7u);
    EXPECT_EQ(g_sh.ucfg.parity, KOS_UART_PARITY_ODD);
    EXPECT_EQ(g_sh.ucfg.stop_bits, 2u);
}

TEST_F(UartProxy, a_refused_connect_leaves_the_handle_closed_and_states_no_counter)
{
    struct kos_uart u = {};
    g_badge = KOS_RIGHT_WRITE | KOS_RIGHT_READ;
    cfg_.baud = 9600u;
    EXPECT_EQ(kos_uart_connect(&u, NAME, &cfg_), -KOS_EACCES);
    g_fail_from = 0u;
    g_call_rc = -KOS_ECONNREFUSED;
    EXPECT_EQ(kos_uart_connect(&u, NAME, &cfg_), -KOS_ECONNREFUSED);
    EXPECT_EQ(u.calls, nullptr);
    EXPECT_EQ(kos_counter_load(&stats_.measured), 0u);
}

TEST_F(UartProxy, a_connect_answered_with_a_rate_of_0_is_an_io_error)
{
    struct kos_uart u = {};
    forge(0, sizeof(uint32_t), sizeof(struct kos_uart_rsp) + sizeof(uint32_t));
    // The request's own baud field is where the reply's rate lies.
    cfg_.baud = 0u;
    cfg_.data_bits = 0u;
    cfg_.stop_bits = 0u;
    EXPECT_EQ(kos_uart_connect(&u, NAME, &cfg_), -KOS_EIO);
    EXPECT_EQ(u.calls, nullptr);
}

TEST_F(UartProxy, a_connect_answered_with_a_rate_past_the_return_type_is_an_io_error)
{
    struct kos_uart u = {};
    forge(0, sizeof(uint32_t), sizeof(struct kos_uart_rsp) + sizeof(uint32_t));
    for (uint32_t const rate : {0x80000000u, 0xFFFFFFF3u})
    {
        g_forged_rate = rate;
        EXPECT_EQ(kos_uart_connect(&u, NAME, &cfg_), -KOS_EIO) << rate;
        EXPECT_EQ(u.calls, nullptr);
    }
    g_forged_rate = 9600u;
    EXPECT_EQ(kos_uart_connect(&u, NAME, &cfg_), 9600);
}

TEST_F(UartProxy, a_read_past_one_message_asks_again_until_the_service_has_no_more)
{
    received(RX_ROOM);
    ASSERT_EQ(kos_uart_read(&uart_, dst_, sizeof(dst_)), static_cast<int32_t>(RX_ROOM));
    EXPECT_EQ(memcmp(dst_, src_, RX_ROOM), 0);
    ASSERT_EQ(g_sent.size(), 2u) << "the second one came back short";
    EXPECT_EQ(g_sent[0].len, READ_MAX);
    EXPECT_EQ(g_sent[1].len, READ_MAX);
    EXPECT_EQ(kos_counter_load(&stats_.rx_bytes), RX_ROOM);
}

TEST_F(UartProxy, a_read_stops_at_n)
{
    received(RX_ROOM);
    ASSERT_EQ(kos_uart_read(&uart_, dst_, READ_MAX + 2u), static_cast<int32_t>(READ_MAX + 2u));
    ASSERT_EQ(g_sent.size(), 2u);
    EXPECT_EQ(g_sent[1].len, 2u);
    EXPECT_EQ(memcmp(dst_, src_, READ_MAX + 2u), 0);
    EXPECT_EQ(dst_[READ_MAX + 2u], 0u);
    EXPECT_EQ(kos_byte_ring_used(&g_sh.rx), RX_ROOM - READ_MAX - 2u);
}

TEST_F(UartProxy, a_read_of_an_empty_receiver_returns_0)
{
    EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u), 0);
    EXPECT_EQ(g_sent.size(), 1u);
}

TEST_F(UartProxy, a_write_past_one_message_goes_on_until_the_service_takes_one_short)
{
    ASSERT_EQ(kos_uart_write(&uart_, src_, sizeof(src_)), static_cast<int32_t>(TX_ROOM));
    ASSERT_EQ(g_sent.size(), 3u);
    EXPECT_EQ(g_sent[0].len, WRITE_MAX);
    unsigned char queued[TX_ROOM];
    ASSERT_EQ(kos_byte_ring_pop(&g_sh.tx, queued, sizeof(queued)), TX_ROOM);
    EXPECT_EQ(memcmp(queued, src_, TX_ROOM), 0) << "a message carried other bytes than the caller's next ones";
    EXPECT_EQ(kos_counter_load(&stats_.tx_bytes), 0u) << "the service counts them";
}

TEST_F(UartProxy, a_write_the_service_takes_whole_returns_n)
{
    EXPECT_EQ(kos_uart_write(&uart_, src_, 300u), 300);
    ASSERT_EQ(g_sent.size(), 2u);
    EXPECT_EQ(g_sent[1].len, 300u - WRITE_MAX);
}

TEST_F(UartProxy, a_write_into_a_full_queue_returns_0)
{
    ASSERT_EQ(kos_uart_write(&uart_, src_, TX_ROOM), static_cast<int32_t>(TX_ROOM));
    EXPECT_EQ(kos_uart_write(&uart_, src_, 1u), 0);
}

TEST_F(UartProxy, nothing_to_move_sends_nothing)
{
    EXPECT_EQ(kos_uart_read(&uart_, dst_, 0u), 0);
    EXPECT_EQ(kos_uart_write(&uart_, src_, 0u), 0);
    EXPECT_TRUE(g_sent.empty());
}

TEST_F(UartProxy, a_call_without_its_right_is_refused)
{
    received(4u);
    g_badge = KOS_RIGHT_WRITE;
    EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u), -KOS_EACCES);
    EXPECT_EQ(kos_counter_load(&stats_.rx_bytes), 0u);
    g_badge = KOS_RIGHT_READ;
    EXPECT_EQ(kos_uart_write(&uart_, src_, 4u), -KOS_EACCES);
    EXPECT_EQ(kos_uart_flush(&uart_), -KOS_EACCES);
    EXPECT_EQ(kos_uart_drained(&uart_), -KOS_EACCES);
}

TEST_F(UartProxy, a_refusal_before_any_byte_moved_is_returned)
{
    g_fail_from = 0u;
    g_call_rc = -KOS_ECONNREFUSED;
    EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u), -KOS_ECONNREFUSED);
    EXPECT_EQ(kos_uart_write(&uart_, src_, 4u), -KOS_ECONNREFUSED);
    EXPECT_EQ(kos_uart_flush(&uart_), -KOS_ECONNREFUSED);
    EXPECT_EQ(kos_uart_drained(&uart_), -KOS_ECONNREFUSED);
}

TEST_F(UartProxy, a_refusal_after_bytes_moved_gives_their_count_and_the_next_call_the_refusal)
{
    received(RX_ROOM);
    g_fail_from = 1u;
    g_call_rc = -KOS_ECONNREFUSED;
    EXPECT_EQ(kos_uart_read(&uart_, dst_, sizeof(dst_)), static_cast<int32_t>(READ_MAX));
    EXPECT_EQ(kos_counter_load(&stats_.rx_bytes), READ_MAX);
    EXPECT_EQ(kos_uart_read(&uart_, dst_, sizeof(dst_)), -KOS_ECONNREFUSED);
    g_sent.clear();
    EXPECT_EQ(kos_uart_write(&uart_, src_, sizeof(src_)), static_cast<int32_t>(WRITE_MAX));
    EXPECT_EQ(kos_uart_write(&uart_, src_, sizeof(src_)), -KOS_ECONNREFUSED);
}

TEST_F(UartProxy, a_reply_shorter_than_its_header_is_an_io_error)
{
    forge(0, 0u, static_cast<int32_t>(sizeof(struct kos_uart_rsp)) - 1);
    EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u), -KOS_EIO);
    EXPECT_EQ(kos_uart_write(&uart_, src_, 4u), -KOS_EIO);
    EXPECT_EQ(kos_uart_flush(&uart_), -KOS_EIO);
    EXPECT_EQ(kos_uart_connect(&uart_, NAME, &cfg_), -KOS_EIO);
}

TEST_F(UartProxy, a_reply_that_claims_more_than_was_asked_is_an_io_error)
{
    forge(0, 8u, sizeof(struct kos_uart_rsp) + 8);
    EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u), -KOS_EIO);
    EXPECT_EQ(dst_[0], 0u);
    EXPECT_EQ(dst_[4], 0u) << "written past the caller's buffer";
    EXPECT_EQ(kos_uart_write(&uart_, src_, 4u), -KOS_EIO);
}

// A client that polls for days: the count of its tests must not reach the kernel's bit of the word.
TEST_F(UartProxy, a_drained_is_answered_past_two_to_the_31_tests)
{
    g_sh.flush_req = KOS_WORD_WAITERS - 2u;
    for (uint32_t i = 0; i < 4u; i++)
    {
        EXPECT_EQ(kos_uart_drained(&uart_), 0) << i;
    }
}

TEST_F(UartProxy, a_flush_waits_out_the_service_s_budget_and_a_drained_tests_once)
{
    EXPECT_EQ(kos_uart_flush(&uart_), 0);
    EXPECT_EQ(kos_uart_drained(&uart_), 0);
    g_device_drained = -KOS_EBUSY;
    g_drained_tests = 0;
    g_sleeps = 0;
    EXPECT_EQ(kos_uart_drained(&uart_), -KOS_EBUSY);
    EXPECT_EQ(g_drained_tests, 1u);
    EXPECT_EQ(g_sleeps, 0u);
    EXPECT_EQ(kos_uart_flush(&uart_), -KOS_EBUSY);
    EXPECT_EQ(g_sleeps, kickos::console::KOS_CONSOLE_FLUSH_MAX);
}
