// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The NS16550 backend of <kickos/driver/uart.h> (system/driver/ns16550/uart_ns16550.cc) over a
// model of the part at byte spacing, as the PC16550D data sheet SNLS378C states it: DLL and DLM
// behind LCR.DLAB, a 16-byte transmit FIFO ahead of a shift register, a receive FIFO whose
// characters carry their PE, FE and BI, and an LSR whose read clears OE and the tags it shows.
// Time passes in kos_sleep_for alone.

#include <kickos/driver/uart.h>
#include <kickos/io/mmio.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <regs/ns16550.h>

#include "window_fake.h"

#include <uart_contract.h>

#include <gtest/gtest.h>

#include <stdint.h>

#include <deque>
#include <vector>

namespace
{
    constexpr uintptr_t BASE = 0x10000000u;
    // The place of the spawn list that holds the window.
    constexpr uint32_t PLACE = 2u;
    using namespace kickos::ns16550;

    struct Rx
    {
        uint8_t byte;
        uint8_t tags; // PE, FE and BI, shown by LSR while the character heads the FIFO
    };

    struct Part
    {
        uint8_t ier = 0;
        uint8_t fcr = 0;
        uint8_t lcr = 0;
        uint8_t mcr = 0;
        uint8_t dll = 0;
        uint8_t dlm = 0;
        bool overrun = false;
        // THRE reads set with the FIFO empty; TEMT with the shift register empty as well.
        uint32_t tx_fifo = 0;
        bool tx_shifting = false;
        std::vector<uint8_t> wire;
        std::deque<Rx> rx;
        uint32_t writes = 0;
        uint32_t sleeps = 0;
        // A character received over a full FIFO just before the next FCR write.
        bool overrun_at_fcr = false;
        // A character received with these tags just after the next FCR write.
        uint8_t tagged_after_fcr = 0;

        // A 10-bit character at the divisor in place; 0 with the baud generator stopped.
        int64_t char_ns() const
        {
            uint64_t const divisor = (static_cast<uint64_t>(dlm) << 8) | dll;
            return static_cast<int64_t>(10u * 16u * divisor * 1000000000ull / CLOCK_HZ);
        }

        void shift_one()
        {
            tx_shifting = false;
            if (tx_fifo != 0u)
            {
                tx_fifo--;
                tx_shifting = true;
            }
        }
    };

    Part g_part;
}

void kos_sleep_for(kos_duration_t d)
{
    g_part.sleeps++;
    int64_t const one = g_part.char_ns();
    if (one == 0)
    {
        return;
    }
    for (int64_t left = d.ns; left >= one; left -= one)
    {
        g_part.shift_one();
    }
}

uint32_t mmio_read(uintptr_t addr, uint32_t width)
{
    EXPECT_EQ(width, 1u) << "the chip states byte accesses";
    uintptr_t const reg = addr - BASE;
    bool const dlab = (g_part.lcr & LCR_DLAB) != 0u;
    if (reg == REG_THR and dlab)
    {
        return g_part.dll;
    }
    if (reg == REG_THR)
    {
        if (g_part.rx.empty())
        {
            return 0u;
        }
        uint8_t const b = g_part.rx.front().byte;
        g_part.rx.pop_front();
        return b;
    }
    if (reg == REG_IER and dlab)
    {
        return g_part.dlm;
    }
    if (reg == REG_IER)
    {
        return g_part.ier;
    }
    if (reg == REG_LCR)
    {
        return g_part.lcr;
    }
    if (reg == REG_MCR)
    {
        return g_part.mcr;
    }
    if (reg == REG_LSR)
    {
        uint8_t lsr = 0;
        if (g_part.overrun)
        {
            lsr |= LSR_OE;
            g_part.overrun = false;
        }
        if (not g_part.rx.empty())
        {
            lsr |= LSR_DR | g_part.rx.front().tags;
            g_part.rx.front().tags = 0;
        }
        if (g_part.tx_fifo == 0u)
        {
            lsr |= LSR_THRE;
            if (not g_part.tx_shifting)
            {
                lsr |= LSR_TEMT;
            }
        }
        return lsr;
    }
    ADD_FAILURE() << "a read of register " << reg;
    return 0u;
}

void mmio_write(uintptr_t addr, uint32_t width, uint32_t value)
{
    EXPECT_EQ(width, 1u) << "the chip states byte accesses";
    uintptr_t const reg = addr - BASE;
    uint8_t const v = static_cast<uint8_t>(value);
    bool const dlab = (g_part.lcr & LCR_DLAB) != 0u;
    g_part.writes++;
    if (reg == REG_THR and dlab)
    {
        g_part.dll = v;
    }
    else if (reg == REG_THR)
    {
        EXPECT_LT(g_part.tx_fifo, TX_FIFO_DEPTH) << "a byte written into a full FIFO is lost";
        g_part.tx_fifo++;
        g_part.wire.push_back(v);
    }
    else if (reg == REG_IER and dlab)
    {
        g_part.dlm = v;
    }
    else if (reg == REG_IER)
    {
        g_part.ier = v;
    }
    else if (reg == REG_FCR)
    {
        if (g_part.overrun_at_fcr)
        {
            g_part.overrun = true;
            g_part.overrun_at_fcr = false;
        }
        g_part.fcr = v;
        if ((v & 0x02u) != 0u)
        {
            g_part.rx.clear();
        }
        if ((v & 0x04u) != 0u)
        {
            g_part.tx_fifo = 0u;
        }
        if (g_part.tagged_after_fcr != 0u)
        {
            g_part.rx.push_back({0x55u, g_part.tagged_after_fcr});
            g_part.tagged_after_fcr = 0u;
        }
    }
    else if (reg == REG_LCR)
    {
        g_part.lcr = v;
    }
    else if (reg == REG_MCR)
    {
        g_part.mcr = v;
    }
    else
    {
        ADD_FAILURE() << "a write of register " << reg;
    }
}

namespace
{
    void part_reset()
    {
        kickos::test::g_window = {PLACE, BASE, 0x100u, KOS_WINDOW_DEVICE, nullptr};
        g_part = Part{};
        g_part.dll = 2u; // 115200 from the chip's 3686400 Hz
        g_part.lcr = LCR_WLS_8;
    }

    struct Ns16550Bench
    {
        static constexpr kickos::test::uart::Part PART = kickos::test::uart::Part::NS16550;
        static constexpr uint32_t BAUD = 115200u;
        static constexpr kickos::test::uart::RateEdge EDGES[] = {
            {153600u, 115200, 153601u}, {4u, 4, 3u}, {90000u, 76800, 0u}};

        void power_on() { part_reset(); }

        int32_t open(struct kos_uart* u, struct kos_uart_config const* cfg)
        {
            return kos_uart_open_window(u, PLACE, nullptr, cfg);
        }

        // A queued byte over a stopped baud generator: the last thing an open waits on.
        void refuse(struct kos_uart_config*)
        {
            g_part.dll = 0u;
            g_part.tx_fifo = 1u;
        }

        uint32_t writes() { return g_part.writes; }
    };

    class Ns16550 : public ::testing::Test
    {
      protected:
        void SetUp() override { part_reset(); }

        int32_t open(uint32_t baud)
        {
            cfg_.stats = &stats_;
            cfg_.baud = baud;
            return kos_uart_open_window(&uart_, PLACE, nullptr, &cfg_);
        }

        uint32_t count(kos_counter_t const& c) const { return kos_counter_load(&c); }

        struct kos_uart_stats stats_ = {};
        struct kos_uart uart_ = {};
        struct kos_uart_config cfg_ = {.stats = nullptr,
                                       .baud = 0u,
                                       .data_bits = 8u,
                                       .parity = KOS_UART_PARITY_NONE,
                                       .stop_bits = 1u,
                                       .rsv = 0u,
                                       .line_index = 0u};
        unsigned char src_[40] = {};
    };

    TEST_F(Ns16550, an_open_arms_receive_and_line_status_alone)
    {
        EXPECT_EQ(open(115200u), 115200);
        EXPECT_EQ(count(stats_.measured), KOS_UART_STAT_RX_BYTES | KOS_UART_STAT_RX_DROPPED
                                              | KOS_UART_STAT_RX_FRAMING | KOS_UART_STAT_RX_PARITY)
            << "the part flags no noise";
        EXPECT_EQ(uart_.regs, BASE);
        EXPECT_EQ(g_part.ier, IER_ERBFI | IER_ELSI);
        EXPECT_EQ(g_part.fcr, (FCR_ENABLE | FCR_RX_RESET | FCR_TX_RESET));
        EXPECT_EQ(g_part.mcr, (MCR_DTR | MCR_RTS));
        EXPECT_EQ(g_part.lcr, LCR_WLS_8) << "DLAB left set turns THR into the divisor";
        EXPECT_EQ(g_part.dll, 2u);
        EXPECT_EQ(g_part.dlm, 0u);
    }

    TEST_F(Ns16550, an_open_takes_the_nearest_divisor_and_reports_its_rate)
    {
        EXPECT_EQ(open(100000u), 115200) << "3686400 / (16 x 100000) rounds to 2";
        EXPECT_EQ(g_part.dll, 2u);
        EXPECT_EQ(open(9600u), 9600);
        EXPECT_EQ(g_part.dll, 24u);
        EXPECT_EQ(open(50u), 50);
        EXPECT_EQ(g_part.dll, 0x00u);
        EXPECT_EQ(g_part.dlm, 0x12u) << "4608";
    }

    TEST_F(Ns16550, baud_0_keeps_the_divisor_it_finds)
    {
        g_part.dll = 24u;
        EXPECT_EQ(open(0u), 9600);
        EXPECT_EQ(g_part.dll, 24u);
        EXPECT_EQ(g_part.lcr, LCR_WLS_8);
    }

    TEST_F(Ns16550, baud_0_over_a_divisor_the_part_does_not_take_is_refused)
    {
        uart_.regs = 0xDEAD0000u;
        g_part.dll = 0u;
        EXPECT_EQ(open(0u), -KOS_ENOTSUP);
        g_part.dll = 1u;
        EXPECT_EQ(open(0u), -KOS_ENOTSUP) << "the part divides by 2 at least";
        g_part.dll = 0u;
        g_part.tx_fifo = 1u;
        EXPECT_EQ(open(0u), -KOS_ENOTSUP) << "a stopped generator drains nothing: no retry helps";
        EXPECT_EQ(g_part.sleeps, 0u);
        EXPECT_EQ(g_part.lcr, LCR_WLS_8);
        EXPECT_EQ(g_part.ier, 0u);
    }

    TEST_F(Ns16550, a_rate_past_the_divisor_s_reach_is_refused_unwritten)
    {
        EXPECT_EQ(open(1000000u), -KOS_ENOTSUP) << "the divisor would be 0";
        EXPECT_EQ(open(230400u), -KOS_ENOTSUP) << "a divisor of 1";
        EXPECT_EQ(open(1u), -KOS_ENOTSUP) << "230400 is past 16 bits";
        EXPECT_EQ(g_part.dll, 2u);
        EXPECT_EQ(g_part.writes, 0u);
    }

    TEST_F(Ns16550, a_frame_the_part_cannot_make_is_refused)
    {
        cfg_.data_bits = 9u;
        EXPECT_EQ(open(115200u), -KOS_ENOTSUP);
        cfg_.data_bits = 8u;
        cfg_.stop_bits = 3u;
        EXPECT_EQ(open(115200u), -KOS_ENOTSUP);
        cfg_.data_bits = 5u;
        cfg_.stop_bits = 2u;
        EXPECT_EQ(open(115200u), -KOS_ENOTSUP) << "the part frames 1.5 stop bits there";
        EXPECT_EQ(g_part.writes, 0u);
    }

    TEST_F(Ns16550, a_frame_is_encoded_into_lcr)
    {
        cfg_.data_bits = 7u;
        cfg_.stop_bits = 2u;
        cfg_.parity = KOS_UART_PARITY_EVEN;
        EXPECT_GT(open(115200u), 0);
        EXPECT_EQ(g_part.lcr, 0x1Eu) << "7 bits, 2 stops, parity enabled and even";
        cfg_.parity = KOS_UART_PARITY_ODD;
        EXPECT_GT(open(115200u), 0);
        EXPECT_EQ(g_part.lcr, 0x0Eu);
        cfg_.data_bits = 8u;
        cfg_.stop_bits = 1u;
        cfg_.parity = KOS_UART_PARITY_MARK;
        EXPECT_GT(open(115200u), 0);
        EXPECT_EQ(g_part.lcr, 0x2Bu) << "stick parity, the parity bit 1";
        cfg_.parity = KOS_UART_PARITY_SPACE;
        EXPECT_GT(open(115200u), 0);
        EXPECT_EQ(g_part.lcr, 0x3Bu) << "stick parity, the parity bit 0";
        cfg_.data_bits = 5u;
        cfg_.parity = KOS_UART_PARITY_NONE;
        EXPECT_GT(open(115200u), 0);
        EXPECT_EQ(g_part.lcr, 0x00u);
    }

    TEST_F(Ns16550, an_open_waits_out_the_transmitter_it_finds)
    {
        g_part.tx_fifo = TX_FIFO_DEPTH;
        g_part.tx_shifting = true;
        EXPECT_EQ(open(9600u), 9600);
        EXPECT_EQ(g_part.sleeps, TX_FIFO_DEPTH + 1u)
            << "a character for each FIFO place and the shifter";
        EXPECT_EQ(g_part.dll, 24u);
    }

    TEST_F(Ns16550, a_transmitter_that_never_drains_refuses_the_open_and_writes_nothing)
    {
        g_part.dll = 0u; // the baud generator is stopped
        g_part.tx_fifo = 1u;
        g_part.ier = IER_ETBEI;
        g_part.overrun = true;
        EXPECT_EQ(open(9600u), -KOS_EBUSY);
        EXPECT_EQ(g_part.sleeps, TX_FIFO_DEPTH + 1u);
        EXPECT_EQ(g_part.ier, IER_ETBEI);
        EXPECT_EQ(g_part.fcr, 0u);
        EXPECT_EQ(g_part.lcr, LCR_WLS_8);
        EXPECT_EQ(g_part.dll, 0u);
        EXPECT_EQ(count(stats_.rx_dropped), 0u) << "what ran before is not this channel's";
    }

    TEST_F(Ns16550, a_write_past_the_fifo_fills_it_and_arms_transmit_empty)
    {
        ASSERT_GT(open(115200u), 0);
        EXPECT_EQ(kos_uart_write(&uart_, src_, 40u), TX_FIFO_DEPTH);
        EXPECT_EQ(g_part.wire.size(), TX_FIFO_DEPTH);
        EXPECT_EQ(g_part.ier, IER_ERBFI | IER_ELSI | IER_ETBEI);
    }

    TEST_F(Ns16550, a_write_the_fifo_holds_whole_leaves_transmit_empty_disarmed)
    {
        ASSERT_GT(open(115200u), 0);
        EXPECT_EQ(kos_uart_write(&uart_, src_, 10u), 10u);
        EXPECT_EQ(g_part.ier, IER_ERBFI | IER_ELSI);
        g_part.tx_fifo = 0u;
        EXPECT_EQ(kos_uart_write(&uart_, src_, TX_FIFO_DEPTH), TX_FIFO_DEPTH)
            << "exactly the depth is whole too";
        EXPECT_EQ(g_part.ier, IER_ERBFI | IER_ELSI);
    }

    TEST_F(Ns16550, an_empty_write_disarms_transmit_empty)
    {
        ASSERT_GT(open(115200u), 0);
        ASSERT_EQ(kos_uart_write(&uart_, src_, 40u), TX_FIFO_DEPTH);
        g_part.tx_fifo = 0u;
        EXPECT_EQ(kos_uart_write(&uart_, src_, 0u), 0u);
        EXPECT_EQ(g_part.ier, IER_ERBFI | IER_ELSI)
            << "left armed, an idle FIFO interrupts for good";
    }

    TEST_F(Ns16550, a_write_into_a_fifo_not_empty_moves_nothing_and_arms)
    {
        ASSERT_GT(open(115200u), 0);
        g_part.tx_fifo = 1u;
        EXPECT_EQ(kos_uart_write(&uart_, src_, 4u), 0u) << "the part reports empty, not room";
        EXPECT_TRUE(g_part.wire.empty());
        EXPECT_EQ(g_part.ier, IER_ERBFI | IER_ELSI | IER_ETBEI);
    }

    TEST_F(Ns16550, a_write_takes_the_fifo_with_the_shifter_still_busy)
    {
        ASSERT_GT(open(115200u), 0);
        g_part.tx_shifting = true;
        EXPECT_EQ(kos_uart_write(&uart_, src_, 4u), 4u) << "THRE is the FIFO alone";
    }

    TEST_F(Ns16550, a_read_drains_the_queue_and_counts_its_bytes)
    {
        ASSERT_GT(open(115200u), 0);
        g_part.rx = {{'a', 0u}, {'b', 0u}, {'c', 0u}};
        unsigned char dst[8] = {};
        EXPECT_EQ(kos_uart_read(&uart_, dst, sizeof(dst)), 3u);
        EXPECT_EQ(dst[0], 'a');
        EXPECT_EQ(dst[2], 'c');
        EXPECT_EQ(count(stats_.rx_bytes), 3u);
        EXPECT_EQ(kos_uart_read(&uart_, dst, sizeof(dst)), 0u);
        EXPECT_EQ(count(stats_.rx_bytes), 3u);
    }

    TEST_F(Ns16550, a_read_stops_at_its_buffer)
    {
        ASSERT_GT(open(115200u), 0);
        g_part.rx = {{'a', 0u}, {'b', 0u}, {'c', 0u}};
        unsigned char dst[2] = {};
        EXPECT_EQ(kos_uart_read(&uart_, dst, sizeof(dst)), 2u);
        EXPECT_EQ(g_part.rx.size(), 1u);
    }

    TEST_F(Ns16550, a_byte_with_a_framing_or_parity_error_is_dropped_and_counted)
    {
        ASSERT_GT(open(115200u), 0);
        g_part.rx = {{'a', 0u}, {'b', LSR_FE}, {'c', LSR_PE}, {'d', 0u}};
        unsigned char dst[8] = {};
        EXPECT_EQ(kos_uart_read(&uart_, dst, sizeof(dst)), 2u);
        EXPECT_EQ(dst[0], 'a');
        EXPECT_EQ(dst[1], 'd');
        EXPECT_EQ(count(stats_.rx_bytes), 2u);
        EXPECT_EQ(count(stats_.rx_framing), 1u);
        EXPECT_EQ(count(stats_.rx_parity), 1u);
        EXPECT_EQ(count(stats_.rx_dropped), 0u);
        EXPECT_TRUE(g_part.rx.empty());
    }

    TEST_F(Ns16550, a_break_is_dropped_as_one_framing_error)
    {
        ASSERT_GT(open(115200u), 0);
        g_part.rx = {{0u, LSR_BI | LSR_FE | LSR_PE}, {'a', 0u}};
        unsigned char dst[8] = {};
        EXPECT_EQ(kos_uart_read(&uart_, dst, sizeof(dst)), 1u);
        EXPECT_EQ(dst[0], 'a');
        EXPECT_EQ(count(stats_.rx_framing), 1u);
        EXPECT_EQ(count(stats_.rx_parity), 0u);
    }

    TEST_F(Ns16550, an_overrun_is_counted_dropped_and_the_bytes_around_it_delivered)
    {
        ASSERT_GT(open(115200u), 0);
        g_part.overrun = true;
        g_part.rx = {{'a', 0u}, {'b', 0u}};
        unsigned char dst[8] = {};
        EXPECT_EQ(kos_uart_read(&uart_, dst, sizeof(dst)), 2u);
        EXPECT_EQ(count(stats_.rx_dropped), 1u);
        EXPECT_EQ(count(stats_.rx_bytes), 2u);
        EXPECT_EQ(count(stats_.rx_framing), 0u);
        EXPECT_EQ(count(stats_.rx_parity), 0u);
    }

    TEST_F(Ns16550, a_read_examines_n_words_at_most_dropped_ones_included)
    {
        ASSERT_GT(open(115200u), 0);
        g_part.rx = {{'a', LSR_FE}, {'b', 0u}, {'c', 0u}};
        unsigned char dst[8] = {};
        EXPECT_EQ(kos_uart_read(&uart_, dst, 2u), 1u);
        EXPECT_EQ(dst[0], 'b');
        EXPECT_EQ(g_part.rx.size(), 1u) << "a third word left the FIFO";
    }

    TEST_F(Ns16550, a_write_counts_what_its_lsr_read_clears)
    {
        ASSERT_GT(open(115200u), 0);
        g_part.overrun = true;
        g_part.rx = {{'a', LSR_PE}, {'b', 0u}};
        EXPECT_EQ(kos_uart_write(&uart_, src_, 1u), 1u);
        EXPECT_EQ(count(stats_.rx_dropped), 1u);
        EXPECT_EQ(count(stats_.rx_parity), 1u);
        unsigned char dst[8] = {};
        EXPECT_EQ(kos_uart_read(&uart_, dst, sizeof(dst)), 1u) << "a byte the write untagged";
        EXPECT_EQ(dst[0], 'b');
        EXPECT_EQ(count(stats_.rx_parity), 1u);
    }

    TEST_F(Ns16550, a_drained_test_counts_what_its_lsr_read_clears)
    {
        ASSERT_GT(open(115200u), 0);
        g_part.overrun = true;
        g_part.rx = {{'a', LSR_FE}};
        EXPECT_EQ(kos_uart_drained(&uart_), 0);
        EXPECT_EQ(count(stats_.rx_dropped), 1u);
        EXPECT_EQ(count(stats_.rx_framing), 1u);
        EXPECT_TRUE(g_part.rx.empty());
    }

    TEST_F(Ns16550, an_open_drops_an_overrun_latched_under_it_uncounted)
    {
        g_part.overrun_at_fcr = true;
        ASSERT_GT(open(115200u), 0);
        unsigned char dst[1] = {};
        EXPECT_EQ(kos_uart_read(&uart_, dst, 1u), 0u);
        EXPECT_EQ(count(stats_.rx_dropped), 0u);
    }

    TEST_F(Ns16550, an_open_drops_a_character_tagged_under_it)
    {
        for (uint8_t tag : {LSR_FE, LSR_PE, LSR_BI})
        {
            g_part.tagged_after_fcr = tag;
            ASSERT_GT(open(115200u), 0);
            unsigned char dst[1] = {};
            EXPECT_EQ(kos_uart_read(&uart_, dst, 1u), 0u) << "delivered as good, tag " << +tag;
            EXPECT_TRUE(g_part.rx.empty());
            EXPECT_EQ(count(stats_.rx_bytes), 0u);
            EXPECT_EQ(count(stats_.rx_framing), 0u);
            EXPECT_EQ(count(stats_.rx_parity), 0u);
        }
    }

    TEST_F(Ns16550, a_flush_waits_for_the_shifter_asleep)
    {
        ASSERT_GT(open(115200u), 0);
        EXPECT_EQ(kos_uart_flush(&uart_), 0);
        EXPECT_EQ(g_part.sleeps, 0u);
        g_part.tx_shifting = true;
        EXPECT_EQ(kos_uart_drained(&uart_), -KOS_EBUSY) << "THRE is set and TEMT is not";
        EXPECT_EQ(kos_uart_flush(&uart_), 0);
        EXPECT_EQ(g_part.sleeps, 1u);
        EXPECT_FALSE(g_part.tx_shifting) << "the last stop bit is still on the pin";
    }

    TEST_F(Ns16550, a_flush_is_bounded_by_the_fifo_and_the_shifter)
    {
        ASSERT_GT(open(115200u), 0);
        g_part.tx_fifo = TX_FIFO_DEPTH;
        g_part.tx_shifting = true;
        EXPECT_EQ(kos_uart_flush(&uart_), 0);
        EXPECT_EQ(g_part.sleeps, TX_FIFO_DEPTH + 1u);
        g_part.tx_fifo = 1u;
        g_part.dll = 0u; // the baud generator is stopped
        g_part.sleeps = 0u;
        EXPECT_EQ(kos_uart_flush(&uart_), -KOS_EBUSY);
        EXPECT_EQ(g_part.sleeps, TX_FIFO_DEPTH + 1u);
    }

    TEST_F(Ns16550, a_close_silences_the_part_and_a_reopen_arms_it_again)
    {
        ASSERT_GT(open(115200u), 0);
        ASSERT_EQ(kos_uart_write(&uart_, src_, 40u), TX_FIFO_DEPTH);
        EXPECT_EQ(kos_uart_close(&uart_), 0);
        EXPECT_EQ(g_part.ier, 0u);
        EXPECT_EQ(open(115200u), 115200);
        EXPECT_EQ(g_part.ier, IER_ERBFI | IER_ELSI);
    }

    TEST_F(Ns16550, a_place_with_no_device_window_is_refused_before_any_register)
    {
        uint32_t const writes = g_part.writes;
        cfg_.stats = &stats_;
        EXPECT_EQ(kos_uart_open_window(&uart_, PLACE + 1u, nullptr, &cfg_), -KOS_EBADF);
        EXPECT_EQ(g_part.writes, writes);
    }
}

namespace kickos::test::uart
{
    INSTANTIATE_TYPED_TEST_SUITE_P(Ns16550, UartContract, Ns16550Bench);
}
