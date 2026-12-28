// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include <kickos/sys/uart_service.h>

#include <kickos/sys/errno.h>
#include <kickos/sys/rights.h>

#include "kos_seam.h"

#include <gtest/gtest.h>

#include <string.h>

namespace uart = kickos::uart;

namespace
{
    alignas(KICKOS_UART_BLOCK_SIZE) uart::Shared g_sh;
    uint8_t g_msg[KOS_EP_MSG_MAX];
    uint32_t g_badge = KOS_RIGHT_WRITE | KOS_RIGHT_READ | KOS_RIGHT_CONTROL;

    // A misbehaving service's reply: this header, `forged_len` bytes of message in all.
    struct kos_uart_rsp g_forged;
    int32_t g_forged_len = 0;
}

extern "C"
{
    int32_t kos_call(kos_cap_t, void* buf, size_t send_len, size_t, kos_monotonic_t)
    {
        if (g_forged_len != 0)
        {
            memcpy(buf, &g_forged, sizeof(g_forged));
            return g_forged_len;
        }
        return static_cast<int32_t>(
            kickos::console::serve_one<uart::Transport>(&g_sh, g_badge, static_cast<uint8_t*>(buf),
                                                        send_len));
    }
}

namespace
{
    uint8_t* payload()
    {
        return g_msg + sizeof(struct kos_uart_req);
    }

    uint8_t const* reply()
    {
        return g_msg + sizeof(struct kos_uart_rsp);
    }

    int call(uint8_t op, uint8_t flags, uint16_t len, size_t carried)
    {
        return kos_uart_call_in_place(2, g_msg, op, flags, len, carried);
    }

    void fresh()
    {
        g_badge = KOS_RIGHT_WRITE | KOS_RIGHT_READ | KOS_RIGHT_CONTROL;
        g_forged_len = 0;
        kos_seam_reset();
        uart::shared_init(&g_sh);
        g_sh.ucfg.stats = &g_sh.stats;
        memset(g_msg, 0, sizeof(g_msg));
    }

    TEST(UartServe, writes_are_accepted_whole_and_counted_in_the_stats)
    {
        fresh();
        memcpy(payload(), "hi!\n", 4);
        EXPECT_EQ(call(KOS_UART_WRITE, 0, 4, 4), 4);
        memset(payload(), 'x', 200);
        EXPECT_EQ(call(KOS_UART_WRITE, 0, 200, 200), 200);
        ASSERT_EQ(call(KOS_UART_STATS, 0, 0, 0), static_cast<int>(sizeof(struct kos_uart_stats)));
        struct kos_uart_stats s;
        kickos::console::stats_unpack(&s, reply());
        EXPECT_EQ(kos_counter_load(&s.tx_bytes), 204u);
    }

    void forge(uint16_t len, int32_t message_len)
    {
        g_forged = {};
        g_forged.len = len;
        g_forged_len = message_len;
    }

    TEST(UartClient, a_reply_shorter_than_its_header_is_an_io_error)
    {
        fresh();
        forge(0u, static_cast<int32_t>(sizeof(struct kos_uart_rsp) - 1u));
        EXPECT_EQ(call(KOS_UART_READ, 0, 4, 0), -KOS_EIO);
    }

    TEST(UartClient, a_reply_counts_no_more_payload_than_it_carries)
    {
        fresh();
        forge(200u, static_cast<int32_t>(sizeof(struct kos_uart_rsp) + 8u));
        EXPECT_EQ(call(KOS_UART_READ, 0, 24, 0), 8);
        EXPECT_EQ(call(KOS_UART_STATS, 0, 0, 0), 8);
        uint8_t rx[24];
        EXPECT_EQ(kos_uart_call(2, KOS_UART_READ, 0, sizeof(rx), nullptr, rx, sizeof(rx)), 8);
        EXPECT_EQ(call(KOS_UART_WRITE, 0, 200, 0), 200) << "a write's len counts bytes accepted";
    }

    TEST(UartClient, the_count_returned_is_the_count_copied)
    {
        fresh();
        forge(16u, static_cast<int32_t>(sizeof(struct kos_uart_rsp) + 16u));
        uint8_t rx[4];
        EXPECT_EQ(kos_uart_call(2, KOS_UART_READ, 0, 16, nullptr, rx, sizeof(rx)), 4);
    }

    TEST(UartServe, a_write_claiming_more_than_its_frame_carries_is_refused)
    {
        fresh();
        EXPECT_EQ(call(KOS_UART_WRITE, 0, 8, 0), -KOS_EINVAL);
    }

    TEST(UartServe, a_blocking_read_is_refused_not_answered_empty)
    {
        fresh();
        unsigned char const rx[4] = {'R', 'X', 'o', 'k'};
        ASSERT_EQ(kos_byte_ring_push(&g_sh.rx, rx, 4), 4u);
        EXPECT_EQ(call(KOS_UART_READ, KOS_UART_F_BLOCK, 4, 0), -KOS_ENOSYS);
    }

    TEST(UartServe, a_read_returns_the_bytes_of_the_rx_ring)
    {
        fresh();
        unsigned char const rx[4] = {'R', 'X', 'o', 'k'};
        ASSERT_EQ(kos_byte_ring_push(&g_sh.rx, rx, 4), 4u);
        ASSERT_EQ(call(KOS_UART_READ, 0, 4, 0), 4);
        EXPECT_EQ(memcmp(reply(), "RXok", 4), 0);
    }

    TEST(UartServe, set_mode_refuses_an_unknown_bit_and_stores_the_flag_it_accepts)
    {
        fresh();
        EXPECT_EQ(call(KOS_UART_SET_MODE, 0x80, 0, 0), -KOS_EINVAL);
        EXPECT_EQ(call(KOS_UART_SET_MODE, 0, 0, 0), 0);
        EXPECT_EQ(call(KOS_UART_SET_MODE, KOS_UART_F_NONBLOCK, 0, 0), 0);
        EXPECT_EQ(g_sh.mode, static_cast<uint32_t>(KOS_UART_F_NONBLOCK));
    }

    TEST(UartServe, read_and_set_mode_need_their_rights)
    {
        fresh();
        unsigned char const rx[4] = {'R', 'X', 'o', 'k'};
        ASSERT_EQ(kos_byte_ring_push(&g_sh.rx, rx, 4), 4u);
        for (uint32_t const badge : {static_cast<uint32_t>(KOS_BADGE_NONE), static_cast<uint32_t>(KOS_RIGHT_WRITE)})
        {
            g_badge = badge;
            EXPECT_EQ(call(KOS_UART_READ, 0, 4, 0), -KOS_EACCES) << badge;
            EXPECT_EQ(call(KOS_UART_SET_MODE, KOS_UART_F_NONBLOCK, 0, 0), -KOS_EACCES) << badge;
        }
        EXPECT_EQ(g_sh.mode, 0u) << "no refused SET_MODE stored its flag";
        EXPECT_EQ(kos_byte_ring_used(&g_sh.rx), 4u) << "no refused READ took a byte";
        g_badge = KOS_RIGHT_READ;
        EXPECT_EQ(call(KOS_UART_READ, 0, 4, 0), 4);
        EXPECT_EQ(call(KOS_UART_SET_MODE, KOS_UART_F_NONBLOCK, 0, 0), -KOS_EACCES);
        g_badge = KOS_RIGHT_CONTROL;
        EXPECT_EQ(call(KOS_UART_SET_MODE, KOS_UART_F_NONBLOCK, 0, 0), 0);
    }

    TEST(UartServe, configure_needs_config_and_no_other_right_gives_it)
    {
        fresh();
        g_badge = KOS_RIGHT_WRITE | KOS_RIGHT_READ | KOS_RIGHT_CONTROL;
        EXPECT_EQ(kos_uart_configure(2, 9600u, 8u, KOS_UART_PARITY_NONE, 1u), -KOS_EACCES);
        g_badge = KOS_RIGHT_CONFIG;
        EXPECT_EQ(kos_uart_configure(2, 9600u, 8u, KOS_UART_PARITY_SPACE + 1u, 1u), -KOS_EINVAL)
            << "a malformed frame is refused before the device is touched";
        EXPECT_EQ(g_sh.configure_req.load(), 0u);
    }

    TEST(UartServe, a_malformed_setting_is_refused_whoever_asks)
    {
        fresh();
        EXPECT_EQ(kos_uart_configure(2, 0u, 8u, KOS_UART_PARITY_SPACE + 1u, 1u), -KOS_EINVAL);
    }

    TEST(UartClient, a_configure_reply_with_no_rate_is_an_io_error)
    {
        fresh();
        forge(0u, static_cast<int32_t>(sizeof(struct kos_uart_rsp)));
        EXPECT_EQ(kos_uart_configure(2, 9600u, 8u, KOS_UART_PARITY_NONE, 1u), -KOS_EIO);
    }

    TEST(UartServe, write_stats_and_drain_need_write)
    {
        fresh();
        g_badge = KOS_RIGHT_READ | KOS_RIGHT_CONTROL;
        memcpy(payload(), "hi", 2);
        EXPECT_EQ(call(KOS_UART_WRITE, 0, 2, 2), -KOS_EACCES);
        EXPECT_EQ(call(KOS_UART_STATS, 0, 0, 0), -KOS_EACCES);
        EXPECT_EQ(call(KOS_UART_DRAIN, 0, 0, 0), -KOS_EACCES);
        g_badge = KOS_RIGHT_WRITE;
        EXPECT_EQ(call(KOS_UART_WRITE, 0, 2, 2), 2);
    }

    TEST(UartServe, stats_show_receive_activity_only_to_a_reader)
    {
        fresh();
        unsigned char const rx[4] = {'R', 'X', 'o', 'k'};
        ASSERT_EQ(kos_byte_ring_push(&g_sh.rx, rx, 4), 4u);
        kos_counter_increment(&g_sh.stats.rx_bytes, 4u);
        kos_counter_increment(&g_sh.stats.irq_wakes, 2u);
        uint32_t const measured = KOS_UART_STAT_TX_BYTES | KOS_UART_STAT_RX_BYTES
                                  | KOS_UART_STAT_IRQ_WAKES;
        kos_uart_stats_measure(&g_sh.stats, measured);
        struct kos_uart_stats s;
        g_badge = KOS_RIGHT_WRITE;
        ASSERT_EQ(call(KOS_UART_STATS, 0, 0, 0), static_cast<int>(sizeof(struct kos_uart_stats)));
        kickos::console::stats_unpack(&s, reply());
        EXPECT_EQ(kos_counter_load(&s.rx_bytes), 0u) << "a writer saw the console's input";
        EXPECT_EQ(kos_counter_load(&s.irq_wakes), 0u) << "a writer saw the console's input timing";
        EXPECT_EQ(kos_counter_load(&s.measured), static_cast<uint32_t>(KOS_UART_STAT_TX_BYTES))
            << "a counter answered as 0 is stated as measured";
        g_badge = KOS_RIGHT_WRITE | KOS_RIGHT_READ;
        ASSERT_EQ(call(KOS_UART_STATS, 0, 0, 0), static_cast<int>(sizeof(struct kos_uart_stats)));
        kickos::console::stats_unpack(&s, reply());
        EXPECT_EQ(kos_counter_load(&s.rx_bytes), 4u);
        EXPECT_EQ(kos_counter_load(&s.irq_wakes), 2u);
        EXPECT_EQ(kos_counter_load(&s.measured), measured);
    }
    // The KOS_UART_STATS payload is ten 32-bit words in this order, whatever the struct is.
    TEST(UartServe, each_counter_has_its_own_word_of_the_stats_wire_image)
    {
        fresh();
        kos_counter_increment(&g_sh.stats.tx_bytes, 11u);
        kos_counter_increment(&g_sh.stats.rx_bytes, 12u);
        kos_counter_increment(&g_sh.stats.tx_dropped, 13u);
        kos_counter_increment(&g_sh.stats.rx_dropped, 14u);
        kos_counter_increment(&g_sh.stats.rx_framing, 15u);
        kos_counter_increment(&g_sh.stats.rx_parity, 16u);
        kos_counter_increment(&g_sh.stats.irq_wakes, 17u);
        kos_counter_increment(&g_sh.stats.irq_spurious, 18u);
        kos_counter_increment(&g_sh.stats.rx_noise, 19u);
        kos_uart_stats_measure(&g_sh.stats, 20u);
        ASSERT_EQ(call(KOS_UART_STATS, 0, 0, 0), 40);
        uint32_t word[10] = {};
        memcpy(word, reply(), sizeof(word));
        for (uint32_t i = 0; i < 10u; i++)
        {
            EXPECT_EQ(word[i], 11u + i) << "word " << i;
        }
    }

}
