// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The ESP UART family's open and close over a word model of its window, built once per chip.
// On the ESP32-C6 a write of UART_REG_UPDATE reads back 0 once the crossing is done (ESP32-C6
// TRM v1.2 section 27.5.1). A read of UART_FIFO_REG takes one byte off the RX FIFO count.

#include <kickos/driver/uart.h>
#include <kickos/io/mmio.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <regs/uart.h>

#include "window_fake.h"

#include <uart_contract.h>

#include <gtest/gtest.h>

#include <stdint.h>
#include <string.h>

namespace engine = kickos::uart::engine;

namespace
{
    namespace ru = kickos::espuart::reg::uart;

    constexpr uintptr_t BASE = 0x60000000u;
    // The place of the window list that holds the window.
    constexpr uint32_t PLACE = 2u;
    constexpr uint32_t CLOCK_HZ = 80000000u;
    constexpr uint32_t WORDS = 64u;

    struct Part
    {
        uint32_t word[WORDS] = {};
        uint32_t writes = 0;
        uint32_t written[WORDS] = {};
        uint32_t fifo_reads = 0;
        // The transmitter takes the one queued byte right after the next register read.
        bool shifts_after_a_read = false;
        uint32_t clock_hz = CLOCK_HZ;
        // A register crossing that never finishes.
        bool update_sticks = false;
    };

    Part g_part;

    uint32_t& reg(uintptr_t off)
    {
        return g_part.word[off / 4u];
    }
}

uint32_t mmio_read(uintptr_t addr, uint32_t width)
{
    kickos::test::uart::block_access();
    EXPECT_EQ(width, 4u);
    uintptr_t const off = addr - BASE;
    if (off / 4u >= WORDS)
    {
        ADD_FAILURE() << "a read at offset " << off;
        return 0u;
    }
    uint32_t const value = reg(off);
    if (off == ru::OFF_FIFO)
    {
        g_part.fifo_reads++;
        if (((reg(ru::OFF_STATUS) >> ru::RXFIFO_CNT_S) & ru::RXFIFO_CNT_MASK) != 0u)
        {
            reg(ru::OFF_STATUS) -= 1u << ru::RXFIFO_CNT_S;
        }
    }
    if (g_part.shifts_after_a_read)
    {
        g_part.shifts_after_a_read = false;
        reg(ru::OFF_STATUS) &= ~(ru::TXFIFO_CNT_MASK << ru::TXFIFO_CNT_S);
        reg(ru::OFF_TX_FSM) |= 1u << ru::ST_UTX_OUT_S;
    }
    return value;
}

void mmio_write(uintptr_t addr, uint32_t width, uint32_t value)
{
    kickos::test::uart::block_access();
    EXPECT_EQ(width, 4u);
    uintptr_t const off = addr - BASE;
    g_part.writes++;
    if (off / 4u >= WORDS)
    {
        ADD_FAILURE() << "a write at offset " << off;
        return;
    }
    g_part.written[off / 4u]++;
    if (off == ru::OFF_INT_CLR)
    {
        return;
    }
#if KICKOS_TEST_ESP_C6
    if (off == ru::OFF_REG_UPDATE and not g_part.update_sticks)
    {
        return;
    }
#endif
    reg(off) = value;
}

extern "C"
{
    int kos_periph_enable(uint32_t place)
    {
        return kickos::test::uart::block_enable(place);
    }

    uint32_t kos_periph_clock_hz(uint32_t place)
    {
        EXPECT_EQ(place, PLACE) << "the rate is asked of the place, never of an address";
#if KICKOS_TEST_ESP_C6
        // The function clock's gate is part of what the enable opens.
        if (not kickos::test::uart::g_block.on)
        {
            return 0u;
        }
#endif
        return g_part.clock_hz;
    }
}

namespace
{
    void part_power_on()
    {
        kickos::test::g_window = {PLACE, BASE, 0x100u, KOS_WINDOW_DEVICE, nullptr};
        g_part = Part{};
        reg(ru::OFF_CLKDIV) = CLOCK_HZ / 115200u;
        reg(ru::OFF_CONF0) = ru::CONF0_8N1;
    }

    uint32_t written(uintptr_t off)
    {
        return g_part.written[off / 4u];
    }

    void receive(uint32_t bytes)
    {
        reg(ru::OFF_STATUS) |= bytes << ru::RXFIFO_CNT_S;
    }

    void transmitter_busy()
    {
        reg(ru::OFF_STATUS) |= 1u << ru::TXFIFO_CNT_S;
        reg(ru::OFF_TX_FSM) |= 1u << ru::ST_UTX_OUT_S;
    }

    struct EspBench
    {
#if KICKOS_TEST_ESP_C6
        static constexpr kickos::test::uart::Part PART = kickos::test::uart::Part::ESP32C6;
#else
        static constexpr kickos::test::uart::Part PART = kickos::test::uart::Part::ESP32;
#endif
        static constexpr uint32_t BAUD = 115200u;
        static constexpr kickos::test::uart::RateEdge EDGES[] = {
#if KICKOS_TEST_ESP_C6
            {5009784u, 5000000, 5009785u}, {19532u, 19532, 19531u}, {300000u, 299976, 0u}
#else
            {82580645u, 80000000, 82580646u}, {77u, 76, 76u}, {300000u, 299976, 0u}
#endif
        };

        void power_on() { part_power_on(); }

        int32_t open(struct kos_uart* u, struct kos_uart_config const* cfg, char const* device = nullptr)
        {
            return engine::open_window(u, PLACE, device, cfg);
        }

        // The last refusal an open has, on a request that moves the frame: its own crossing on
        // the C6, the drain wait on the LX6.
        void refuse(struct kos_uart_config* cfg)
        {
            cfg->data_bits = 7u;
#if KICKOS_TEST_ESP_C6
            g_part.update_sticks = true;
#else
            reg(ru::OFF_TX_FSM) = 1u << ru::ST_UTX_OUT_S;
#endif
        }

        uint32_t writes() { return g_part.writes; }
    };

    class EspUartOpen : public ::testing::Test
    {
      protected:
        void SetUp() override { part_power_on(); }

        int32_t open(uint32_t baud)
        {
            cfg_.stats = &stats_;
            cfg_.baud = baud;
            return engine::open_window(&uart_, PLACE, nullptr, &cfg_);
        }

        struct kos_uart_stats stats_ = {};
        struct kos_uart uart_ = {};
        struct kos_uart_config cfg_ = {.stats = nullptr,
                                       .baud = 0u,
                                       .data_bits = 8u,
                                       .parity = KOS_UART_PARITY_NONE,
                                       .stop_bits = 1u,
                                       .rsv = 0u,
                                       .line_index = 0u,
                                       .event = {}};
    };

    TEST_F(EspUartOpen, an_open_that_cannot_read_the_rate_it_adopts_is_refused_unwritten)
    {
        reg(ru::OFF_INT_ENA) = ru::TXFIFO_EMPTY_INT;
        reg(ru::OFF_CLKDIV) = 0u;
        EXPECT_EQ(open(0u), -KOS_ENOTSUP);
        reg(ru::OFF_CLKDIV) = CLOCK_HZ / 115200u;
        g_part.clock_hz = 0u;
        EXPECT_EQ(open(0u), -KOS_ENOTSUP);
        EXPECT_EQ(g_part.writes, 0u);
        EXPECT_EQ(reg(ru::OFF_INT_ENA), ru::TXFIFO_EMPTY_INT);
    }

    TEST_F(EspUartOpen, an_open_arms_its_receive_sources_and_a_close_disarms_them)
    {
        ASSERT_GT(open(0u), 0);
        EXPECT_EQ(kos_counter_load(&stats_.measured),
                  KOS_UART_STAT_RX_BYTES | KOS_UART_STAT_RX_DROPPED | KOS_UART_STAT_RX_FRAMING
                      | KOS_UART_STAT_RX_PARITY)
            << "the part flags no noise";
        EXPECT_EQ(uart_.regs, BASE);
        EXPECT_NE(reg(ru::OFF_INT_ENA), 0u);
        EXPECT_EQ(engine::close(&uart_), 0);
        EXPECT_EQ(reg(ru::OFF_INT_ENA), 0u);
    }

    TEST_F(EspUartOpen, an_open_that_moves_the_rate_or_the_frame_is_refused_over_a_busy_transmitter)
    {
        reg(ru::OFF_STATUS) = 1u << ru::TXFIFO_CNT_S;
        EXPECT_EQ(open(57600u), -KOS_EBUSY);
        reg(ru::OFF_STATUS) = 0u;
        reg(ru::OFF_TX_FSM) = 1u << ru::ST_UTX_OUT_S;
        EXPECT_EQ(open(57600u), -KOS_EBUSY) << "the FIFO is empty and a frame still shifts";
        cfg_.data_bits = 7u;
        EXPECT_EQ(open(0u), -KOS_EBUSY) << "the frame moves and the rate does not";
        EXPECT_EQ(g_part.writes, 0u) << "a write ahead of the drain wait";
    }

    TEST_F(EspUartOpen, an_open_that_moves_nothing_neither_waits_nor_writes_the_rate_or_the_frame)
    {
        transmitter_busy();
        receive(3u);
        ASSERT_EQ(open(0u), 115273) << "refused over a busy transmitter it does not disturb";
        ASSERT_EQ(open(115273u), 115273) << "the rate of the divisor in place";
        EXPECT_EQ(written(ru::OFF_CONF0), 0u);
        EXPECT_EQ(written(ru::OFF_CLKDIV), 0u);
#if KICKOS_TEST_ESP_C6
        EXPECT_EQ(written(ru::OFF_REG_UPDATE), 0u);
#endif
        EXPECT_EQ(g_part.fifo_reads, 0u) << "bytes received at this rate and frame are the open's";
        EXPECT_EQ(written(ru::OFF_CONF1), 2u);
        EXPECT_EQ(reg(ru::OFF_INT_ENA), ru::RXFIFO_FULL_INT | ru::RXFIFO_OVF_INT
                                            | ru::FRM_ERR_INT | ru::PARITY_ERR_INT);
        EXPECT_EQ(kos_counter_load(&stats_.measured),
                  KOS_UART_STAT_RX_BYTES | KOS_UART_STAT_RX_DROPPED | KOS_UART_STAT_RX_FRAMING
                      | KOS_UART_STAT_RX_PARITY);
    }

    TEST_F(EspUartOpen, bytes_received_under_another_rate_or_frame_are_read_out_and_not_delivered)
    {
        receive(3u);
        ASSERT_GT(open(57600u), 0);
        EXPECT_EQ(g_part.fifo_reads, 3u);
        receive(2u);
        cfg_.data_bits = 7u;
        ASSERT_GT(open(0u), 0) << "the frame moves and the rate does not";
        EXPECT_EQ(g_part.fifo_reads, 5u);
        unsigned char got[4] = {};
        EXPECT_EQ(engine::read(&uart_, got, sizeof(got)), -KOS_EAGAIN);
        EXPECT_EQ(kos_counter_load(&stats_.rx_bytes), 0u);
    }

    // A byte written to an idle transmitter is in the FIFO with the state machine still idle.
    TEST_F(EspUartOpen, a_byte_the_transmitter_takes_between_two_reads_is_not_drained)
    {
        struct kos_uart u = {};
        u.regs = BASE;
        u.stats = &stats_;
        reg(ru::OFF_STATUS) = 1u << ru::TXFIFO_CNT_S;
        g_part.shifts_after_a_read = true;
        EXPECT_EQ(engine::drained(&u), -KOS_EBUSY);
        EXPECT_EQ(engine::drained(&u), -KOS_EBUSY) << "the frame is on the pin";
        EXPECT_EQ(engine::flush(&u), -KOS_EBUSY);
        reg(ru::OFF_TX_FSM) &= ~(ru::ST_UTX_OUT_MASK << ru::ST_UTX_OUT_S);
        EXPECT_EQ(engine::drained(&u), 0);
        EXPECT_EQ(engine::flush(&u), 0);
    }

#if KICKOS_TEST_ESP_C6
    // ESP32-C6 TRM v1.2 section 27.5.1: UART_REG_UPDATE clears once the core has the values.
    TEST_F(EspUartOpen, a_crossing_that_never_finishes_is_refused_with_every_register_as_found)
    {
        reg(ru::OFF_INT_ENA) = ru::TXFIFO_EMPTY_INT;
        reg(ru::OFF_CONF1) = 0x6060u;
        uint32_t const clkdiv = reg(ru::OFF_CLKDIV);
        uint32_t const conf0 = reg(ru::OFF_CONF0);
        reg(ru::OFF_REG_UPDATE) = ru::REG_UPDATE_BIT;
        EXPECT_EQ(open(57600u), -KOS_EIO) << "a crossing in flight when the open arrives";
        EXPECT_EQ(g_part.writes, 0u) << "a write ahead of the crossing wait";
        reg(ru::OFF_REG_UPDATE) = 0u;
        g_part.update_sticks = true;
        cfg_.data_bits = 7u;
        EXPECT_EQ(open(57600u), -KOS_EIO) << "its own crossing never finishes";
        EXPECT_EQ(reg(ru::OFF_CLKDIV), clkdiv);
        EXPECT_EQ(reg(ru::OFF_CONF0), conf0);
        EXPECT_EQ(reg(ru::OFF_CONF1), 0x6060u);
        EXPECT_EQ(reg(ru::OFF_INT_ENA), ru::TXFIFO_EMPTY_INT);
        EXPECT_EQ(g_part.fifo_reads, 0u);
    }

    // A 12-bit integer and a 4-bit fraction (ESP32-C6 TRM v1.2 Register 27.7).
    constexpr uint32_t RATE_LOWEST = 19532u;
    constexpr int32_t RATE_LOWEST_RUNS_AT = 19532;
    constexpr uint32_t CLKDIV_LOWEST = 0xFFFu | (13u << ru::CLKDIV_FRAG_S);
    // 5 Mbaud, the part's top rate (ESP32-C6 TRM v1.2 section 27.4.3.1): 16 clocks of 80 MHz.
    constexpr uint32_t RATE_HIGHEST = 5009784u;
    constexpr int32_t RATE_HIGHEST_RUNS_AT = 5000000;
    constexpr uint32_t CLKDIV_BOTTOM = 16u;
#else
    // A 20-bit integer and a 4-bit fraction (ESP32 TRM v5.8 Register 19.6).
    constexpr uint32_t RATE_LOWEST = 77u;
    constexpr int32_t RATE_LOWEST_RUNS_AT = 76;
    constexpr uint32_t CLKDIV_LOWEST = 1038961u | (1u << ru::CLKDIV_FRAG_S);
    // ESP32 TRM v5.8 and the module datasheet v3.6 state no top rate: the field's own end.
    constexpr uint32_t RATE_HIGHEST = 82580645u;
    constexpr int32_t RATE_HIGHEST_RUNS_AT = 80000000;
    constexpr uint32_t CLKDIV_BOTTOM = 1u;

    TEST_F(EspUartOpen, a_programmed_rate_selects_the_clock_its_divisor_was_computed_against)
    {
        reg(ru::OFF_CONF0) = ru::CONF0_8N1 & ~ru::CONF0_TICK_REF_ALWAYS_ON;
        EXPECT_EQ(open(0u), -KOS_ENOTSUP) << "a divisor in place counts a clock nothing reports";
        EXPECT_EQ(g_part.writes, 0u);
        EXPECT_EQ(open(115273u), 115273) << "the divisor in place, on the other clock";
        EXPECT_NE(reg(ru::OFF_CONF0) & ru::CONF0_TICK_REF_ALWAYS_ON, 0u);
        EXPECT_EQ(written(ru::OFF_CLKDIV), 0u);
    }
#endif

    TEST_F(EspUartOpen, a_rate_programs_the_nearest_divisor_to_the_ends_of_its_field)
    {
        EXPECT_EQ(open(RATE_HIGHEST), RATE_HIGHEST_RUNS_AT) << "the last request its bottom takes";
        EXPECT_EQ(reg(ru::OFF_CLKDIV), CLKDIV_BOTTOM);
        EXPECT_EQ(open(RATE_LOWEST), RATE_LOWEST_RUNS_AT);
        EXPECT_EQ(reg(ru::OFF_CLKDIV), CLKDIV_LOWEST);
        EXPECT_EQ(open(300000u), 299976) << "266 + 11/16, the nearest and not the one below";
        EXPECT_EQ(reg(ru::OFF_CLKDIV), 266u | (11u << ru::CLKDIV_FRAG_S));
    }

    TEST_F(EspUartOpen, a_rate_past_the_divisor_s_reach_or_with_no_clock_is_refused_unwritten)
    {
        EXPECT_EQ(open(RATE_HIGHEST + 1u), -KOS_ENOTSUP) << "past the bottom divisor";
        EXPECT_EQ(open(RATE_LOWEST - 1u), -KOS_ENOTSUP) << "past the top divisor";
        g_part.clock_hz = 0u;
        EXPECT_EQ(open(115200u), -KOS_ENOTSUP);
        EXPECT_EQ(g_part.writes, 0u);
    }

    TEST_F(EspUartOpen, a_frame_the_controller_has_is_written_and_the_rest_of_the_word_kept)
    {
        constexpr uint32_t FRAME = ru::CONF0_PARITY | ru::CONF0_PARITY_EN
                                   | (ru::CONF0_BIT_NUM_MASK << ru::CONF0_BIT_NUM_S)
                                   | (ru::CONF0_STOP_BIT_NUM_MASK << ru::CONF0_STOP_BIT_NUM_S);
        // A bit outside the framing fields, not the open's to move.
        constexpr uint32_t KEPT = 1u << 20;
        reg(ru::OFF_CONF0) |= KEPT;
        cfg_.data_bits = 5u;
        cfg_.parity = KOS_UART_PARITY_ODD;
        cfg_.stop_bits = 2u;
        ASSERT_GT(open(115200u), 0);
        EXPECT_EQ(reg(ru::OFF_CONF0) & FRAME,
                  ru::CONF0_PARITY_EN | ru::CONF0_PARITY | (0u << ru::CONF0_BIT_NUM_S)
                      | (3u << ru::CONF0_STOP_BIT_NUM_S));
        EXPECT_NE(reg(ru::OFF_CONF0) & KEPT, 0u);
        cfg_.data_bits = 7u;
        cfg_.parity = KOS_UART_PARITY_EVEN;
        cfg_.stop_bits = 1u;
        ASSERT_GT(open(0u), 0) << "a rate adopted still takes its frame";
        EXPECT_EQ(reg(ru::OFF_CONF0) & FRAME,
                  ru::CONF0_PARITY_EN | (2u << ru::CONF0_BIT_NUM_S)
                      | (1u << ru::CONF0_STOP_BIT_NUM_S));
        cfg_.data_bits = 8u;
        cfg_.parity = KOS_UART_PARITY_NONE;
        ASSERT_GT(open(115200u), 0);
        EXPECT_EQ(reg(ru::OFF_CONF0) & FRAME,
                  (3u << ru::CONF0_BIT_NUM_S) | (1u << ru::CONF0_STOP_BIT_NUM_S));
    }

    TEST_F(EspUartOpen, a_frame_the_controller_has_not_is_refused_unwritten)
    {
        cfg_.data_bits = 4u;
        EXPECT_EQ(open(115200u), -KOS_ENOTSUP);
        cfg_.data_bits = 9u;
        EXPECT_EQ(open(115200u), -KOS_ENOTSUP);
        cfg_.data_bits = 8u;
        cfg_.stop_bits = 3u;
        EXPECT_EQ(open(115200u), -KOS_ENOTSUP);
        cfg_.stop_bits = 0u;
        EXPECT_EQ(open(115200u), -KOS_ENOTSUP);
        EXPECT_EQ(g_part.writes, 0u);
    }
}

namespace kickos::test::uart
{
    INSTANTIATE_TYPED_TEST_SUITE_P(Esp, UartContract, EspBench);
}
