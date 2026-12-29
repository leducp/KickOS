// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include <kickos/sys/console_ring.h>

#include <kickos/sys/errno.h>
#include <kickos/sys/rights.h>
#include <kickos/sys/uart.h>

#include <gtest/gtest.h>

#include <string.h>

#include <string>

namespace console = kickos::console;

namespace
{
    struct Cook
    {
        char const* name;
        char const* in;
        uint32_t room;
        uint32_t taken;
        char const* out;
    };

    class CookCrlf : public ::testing::TestWithParam<Cook>
    {
    };

    TEST_P(CookCrlf, cooks_its_input)
    {
        Cook const& c = GetParam();
        unsigned char out[16];
        uint32_t taken = 99;
        uint32_t const n = console::cook_crlf(reinterpret_cast<unsigned char const*>(c.in),
                                              static_cast<uint32_t>(strlen(c.in)), out, c.room, &taken);
        ASSERT_EQ(n, strlen(c.out));
        EXPECT_EQ(taken, c.taken);
        EXPECT_EQ(memcmp(out, c.out, n), 0);
    }

    INSTANTIATE_TEST_SUITE_P(
        Row, CookCrlf,
        ::testing::Values(Cook{"input_with_no_newline_is_copied_as_is", "abc", 16, 3, "abc"},
                          Cook{"every_newline_gains_a_carriage_return_before_it", "a\nb", 16, 3, "a\r\nb"},
                          Cook{"a_crlf_input_is_not_looked_back_on_and_becomes_cr_cr_lf", "\r\n", 16, 2, "\r\r\n"},
                          Cook{"a_newline_with_no_room_for_its_carriage_return_is_left_whole", "x\n", 2, 1, "x"},
                          Cook{"a_newline_left_whole_is_resumed_with_its_carriage_return", "\n", 2, 1, "\r\n"},
                          Cook{"no_output_room_consumes_no_input", "abc", 0, 0, ""}),
        [](::testing::TestParamInfo<Cook> const& p)
        {
            return std::string{p.param.name};
        });

    TEST(ModeApply, an_unknown_bit_is_refused_whole_and_stores_nothing)
    {
        kickos::Atomic<uint32_t, kickos::Order::RELAXED> mode{0};
        EXPECT_EQ(console::mode_apply(&mode, 0x80u, 0u), -KOS_EINVAL);
        EXPECT_EQ(mode, 0u);
        EXPECT_EQ(console::mode_apply(&mode, 0x80u | KOS_UART_F_NONBLOCK, 0u), -KOS_EINVAL);
        EXPECT_EQ(mode, 0u);
    }

    TEST(ModeApply, the_flag_is_stored_and_cleared_again)
    {
        kickos::Atomic<uint32_t, kickos::Order::RELAXED> mode{0};
        EXPECT_EQ(console::mode_apply(&mode, KOS_UART_F_NONBLOCK, 0u), 0);
        EXPECT_EQ(mode, static_cast<uint32_t>(KOS_UART_F_NONBLOCK));
        EXPECT_EQ(console::mode_apply(&mode, 0u, 0u), 0);
        EXPECT_EQ(mode, 0u);
    }

    TEST(ModeApply, a_required_bit_cannot_be_cleared_and_the_refusal_stores_nothing)
    {
        kickos::Atomic<uint32_t, kickos::Order::RELAXED> mode{KOS_UART_F_NONBLOCK};
        EXPECT_EQ(console::mode_apply(&mode, 0u, KOS_UART_F_NONBLOCK), -KOS_ENOTSUP);
        EXPECT_EQ(mode, static_cast<uint32_t>(KOS_UART_F_NONBLOCK));
        EXPECT_EQ(console::mode_apply(&mode, KOS_UART_F_NONBLOCK, KOS_UART_F_NONBLOCK), 0);
        EXPECT_EQ(mode, static_cast<uint32_t>(KOS_UART_F_NONBLOCK));
    }

    // A counter in each word, and which of them something measures.
    struct kos_uart_stats counted(uint32_t measured)
    {
        struct kos_uart_stats s = {};
        kos_counter_increment(&s.tx_bytes, 11u);
        kos_counter_increment(&s.rx_bytes, 12u);
        kos_counter_increment(&s.tx_dropped, 13u);
        kos_counter_increment(&s.rx_dropped, 14u);
        kos_counter_increment(&s.rx_framing, 15u);
        kos_counter_increment(&s.rx_parity, 16u);
        kos_counter_increment(&s.irq_wakes, 17u);
        kos_counter_increment(&s.irq_spurious, 18u);
        kos_counter_increment(&s.rx_noise, 19u);
        kos_uart_stats_measure(&s, measured);
        return s;
    }

    // The KOS_UART_STATS payload is ten 32-bit words in this order, whatever the struct is.
    TEST(StatsPack, each_counter_has_its_own_word_of_the_wire_image)
    {
        struct kos_uart_stats const live = counted(20u);
        uint32_t word[10] = {};
        console::stats_pack(reinterpret_cast<unsigned char*>(word), &live, KOS_RIGHT_READ);
        for (uint32_t i = 0; i < 10u; i++)
        {
            EXPECT_EQ(word[i], 11u + i) << "word " << i;
        }
    }

    TEST(StatsPack, receive_activity_is_shown_only_to_a_reader)
    {
        struct kos_uart_stats const live
            = counted(KOS_UART_STAT_TX_BYTES | KOS_UART_STAT_RX_BYTES | KOS_UART_STAT_IRQ_WAKES);
        unsigned char wire[sizeof(struct kos_uart_stats)];
        struct kos_uart_stats seen;
        console::stats_pack(wire, &live, KOS_RIGHT_WRITE);
        console::stats_unpack(&seen, wire);
        EXPECT_EQ(kos_counter_load(&seen.tx_bytes), 11u);
        EXPECT_EQ(kos_counter_load(&seen.rx_bytes), 0u) << "a writer saw the console's input";
        EXPECT_EQ(kos_counter_load(&seen.irq_wakes), 0u) << "a writer saw the console's input timing";
        EXPECT_EQ(kos_counter_load(&seen.measured), static_cast<uint32_t>(KOS_UART_STAT_TX_BYTES))
            << "a counter answered as 0 is stated as measured";
    }
}
