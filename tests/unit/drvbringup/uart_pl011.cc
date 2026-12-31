// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The PL011 backend (system/driver/pl011uart/uart_pl011.cc) over a model of the part per Arm
// PrimeCell UART (PL011) TRM, DDI 0183G (r1p5): 32-deep FIFOs around a shift register, a divisor
// latched by the LCR_H write, a transmit interrupt raised by the FIFO's descent through its level
// (not by the level), a receive timeout cleared by an empty FIFO or ICR, error latches only ICR
// clears, and characters carrying FE, PE and BE. A case can act between two register accesses.
// Time passes only in kos_sleep_for.
//
// Where the manual leaves a choice, the model takes the harsher one: an LCR_H write with FEN
// clear keeps the transmit FIFO (2.4.3 against 3.3.8).

#include <kickos/driver/uart.h>
#include <kickos/io/mmio.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <regs/pl011.h>

#include "window_fake.h"

#include <uart_contract.h>

#include <gtest/gtest.h>

#include <stdint.h>

#include <deque>
#include <functional>
#include <vector>

namespace engine = kickos::uart::engine;

namespace
{
    constexpr uintptr_t BASE = 0x7F000000u; // where the thread reaches the window
    constexpr uint32_t PLACE = 2u;          // the window's place in the task's window list
    constexpr uint32_t NO_PLACE = 0xFFFFFFFFu;
    using namespace kickos::pl011;
    constexpr uint32_t CR_LBE = 1u << 7; // Table 3-12
    constexpr uint32_t INT_RX_ALL = INT_RX | INT_RT | INT_OE;

    constexpr uint32_t DEPTH = 32u;
    constexpr uint32_t TX_LEVEL = DEPTH / 2u; // IFLS as the backend programs it
    constexpr uint32_t RX_LEVEL = DEPTH / 8u;

    struct Access
    {
        bool write;
        uintptr_t reg;
        uint32_t value;
    };

    struct Part
    {
        uint32_t ibrd = 0;
        uint32_t fbrd = 0;
        // IBRD and FBRD as the last LCR_H write found them.
        uint32_t run_ibrd = 0;
        uint32_t run_fbrd = 0;
        uint32_t lcr_h = 0;
        uint32_t cr = 0;
        uint32_t ifls = 0;
        uint32_t imsc = 0;
        uint32_t ris = 0;
        uint32_t dmacr = 0xFFu;
        uint32_t tx_held = 0;
        // BUSY over an empty FIFO: a byte still in the shifter.
        bool shifting = false;
        // A shifter that never ends its character.
        bool jammed = false;
        // Held in reset: no register answers.
        bool in_reset = false;
        bool moved_under_transmission = false;
        // The integer divisor in force as each byte left the FIFO.
        std::vector<uint32_t> left_at;
        // The log's length at each sleep.
        std::vector<size_t> slept_at;
        // A character was lost over a full receive FIFO: the next one carries OE.
        bool overrun = false;
        // A character the receiver is half way through.
        bool receiving = false;
        bool moved_under_reception = false;
        uint32_t sleeps = 0;
        uint32_t clock_asked_at = NO_PLACE;
        std::vector<uint8_t> wire;
        std::deque<uint32_t> rx; // each a DR read: the byte and its DR_FE, DR_PE, DR_BE
        std::vector<Access> log;
        // Runs after each access, with the model already moved by it.
        std::function<void(Access const&)> after;

        bool interrupt() const { return (ris & imsc) != 0u; }

        void divisor(uint32_t integer, uint32_t fraction)
        {
            ibrd = integer;
            fbrd = fraction;
            run_ibrd = integer;
            run_fbrd = fraction;
        }

        // A 10-bit character at the divisor in force; 0 with none.
        int64_t char_ns(uint32_t clock_hz) const
        {
            uint64_t const div64 = (static_cast<uint64_t>(run_ibrd) << 6) | run_fbrd;
            if (run_ibrd == 0u or clock_hz == 0u)
            {
                return 0;
            }
            return static_cast<int64_t>(10u * 16u * div64 * 1000000000ull / (64ull * clock_hz));
        }

        // One character time.
        void character_passes()
        {
            if (not jammed)
            {
                shifting = false;
            }
            receiving = false;
            if (tx_held != 0u and not shifting and sends())
            {
                transmit(1u);
                shifting = true;
            }
        }

        bool sends() const
        {
            return (cr & (CR_UARTEN | CR_TXE)) == (CR_UARTEN | CR_TXE) and run_ibrd != 0u;
        }

        void transmit(uint32_t bytes)
        {
            for (uint32_t i = 0; i < bytes and tx_held > 0u; i++)
            {
                tx_held--;
                left_at.push_back(run_ibrd);
                if (tx_held == TX_LEVEL)
                {
                    ris |= INT_TX;
                }
            }
        }

        void receive(uint32_t entry)
        {
            if (rx.size() == DEPTH)
            {
                ris |= INT_OE;
                overrun = true;
                return;
            }
            if (overrun)
            {
                entry |= DR_OE;
                overrun = false;
            }
            rx.push_back(entry);
            if (rx.size() >= RX_LEVEL)
            {
                ris |= INT_RX;
            }
            if ((entry & DR_FE) != 0u)
            {
                ris |= INT_FE;
            }
            if ((entry & DR_PE) != 0u)
            {
                ris |= INT_PE;
            }
            if ((entry & DR_BE) != 0u)
            {
                ris |= INT_BE;
            }
        }

        // 32 bit periods with the FIFO not empty.
        void line_goes_quiet()
        {
            if (not rx.empty())
            {
                ris |= INT_RT;
            }
        }

        uint32_t writes() const
        {
            uint32_t n = 0;
            for (Access const& a : log)
            {
                if (a.write)
                {
                    n++;
                }
            }
            return n;
        }

        // Index of the first such access to that register, or -1.
        int first(bool write, uintptr_t reg) const
        {
            for (size_t i = 0; i < log.size(); i++)
            {
                if (log[i].write == write and log[i].reg == reg)
                {
                    return static_cast<int>(i);
                }
            }
            return -1;
        }
    };

    Part g_part;
    // A second block one window above, held once a case gives kickos::test::g_second a size.
    constexpr uintptr_t SECOND_BASE = BASE + 0x1000u;
    constexpr uint32_t SECOND_PLACE = 3u;
    Part g_second_part;

    Part& part_at(uintptr_t addr)
    {
        if (addr >= SECOND_BASE)
        {
            return g_second_part;
        }
        return g_part;
    }

    uintptr_t reg_at(uintptr_t addr)
    {
        if (addr >= SECOND_BASE)
        {
            return addr - SECOND_BASE;
        }
        return addr - BASE;
    }
    uint32_t g_clock_hz = 0;
    int32_t g_enable_rc = 0;
    uint32_t g_enabled_at = NO_PLACE;

    void note(Part& part, bool write, uintptr_t reg, uint32_t value)
    {
        Access const a = {write, reg, value};
        part.log.push_back(a);
        if (part.after)
        {
            part.after(a);
        }
    }
}

void kos_sleep_for(kos_duration_t d)
{
    g_part.sleeps++;
    g_part.slept_at.push_back(g_part.log.size());
    int64_t const one = g_part.char_ns(g_clock_hz);
    if (one == 0)
    {
        return;
    }
    for (int64_t left = d.ns; left >= one; left -= one)
    {
        g_part.character_passes();
        g_second_part.character_passes();
    }
}

uint32_t kickos::pl011::clock_hz(uint32_t window)
{
    g_part.clock_asked_at = window;
    return g_clock_hz;
}

int32_t kickos::pl011::enable(uint32_t window)
{
    g_enabled_at = window;
    int32_t rc = g_enable_rc;
    if (rc == 0)
    {
        rc = kickos::test::uart::block_enable(window);
    }
    if (rc == 0)
    {
        g_part.in_reset = false;
    }
    return rc;
}

uint32_t mmio_read(uintptr_t addr, uint32_t width)
{
    kickos::test::uart::block_access();
    Part& part = part_at(addr);
    EXPECT_EQ(width, 4u);
    EXPECT_FALSE(part.in_reset) << "a register read of a block held in reset";
    uintptr_t const reg = reg_at(addr);
    uint32_t value = 0;
    if (reg == DR)
    {
        if (not part.rx.empty())
        {
            value = part.rx.front();
            part.rx.pop_front();
        }
        if (part.rx.size() < RX_LEVEL)
        {
            part.ris &= ~INT_RX;
        }
        if (part.rx.empty())
        {
            part.ris &= ~INT_RT;
        }
    }
    else if (reg == FR)
    {
        if (part.tx_held > 0u or part.shifting)
        {
            value |= FR_BUSY;
        }
        if (part.tx_held == DEPTH)
        {
            value |= FR_TXFF;
        }
        if (part.rx.empty())
        {
            value |= FR_RXFE;
        }
    }
    else if (reg == IBRD)
    {
        value = part.ibrd;
    }
    else if (reg == FBRD)
    {
        value = part.fbrd;
    }
    else if (reg == LCR_H)
    {
        value = part.lcr_h;
    }
    else if (reg == CR)
    {
        value = part.cr;
    }
    else if (reg == IMSC)
    {
        value = part.imsc;
    }
    else if (reg == RIS)
    {
        value = part.ris;
    }
    else
    {
        ADD_FAILURE() << "a read of register " << reg;
    }
    note(part, false, reg, value);
    return value;
}

void mmio_write(uintptr_t addr, uint32_t width, uint32_t value)
{
    kickos::test::uart::block_access();
    Part& part = part_at(addr);
    EXPECT_EQ(width, 4u);
    EXPECT_FALSE(part.in_reset) << "a register write of a block held in reset";
    uintptr_t const reg = reg_at(addr);
    if (reg == DR)
    {
        EXPECT_LT(part.tx_held, DEPTH) << "a byte written into a full FIFO is lost";
        part.tx_held++;
        part.wire.push_back(static_cast<uint8_t>(value));
        if (part.tx_held > TX_LEVEL)
        {
            part.ris &= ~INT_TX;
        }
    }
    else if (reg == IBRD)
    {
        part.ibrd = value;
    }
    else if (reg == FBRD)
    {
        part.fbrd = value;
    }
    else if (reg == LCR_H)
    {
        EXPECT_EQ(part.cr & 1u, 0u) << "LCR_H written with the UART enabled";
        if (part.receiving)
        {
            part.moved_under_reception = true;
        }
        if (part.shifting)
        {
            part.moved_under_transmission = true;
        }
        part.lcr_h = value;
        part.run_ibrd = part.ibrd;
        part.run_fbrd = part.fbrd;
    }
    else if (reg == CR)
    {
        part.cr = value;
    }
    else if (reg == IFLS)
    {
        part.ifls = value;
    }
    else if (reg == IMSC)
    {
        part.imsc = value;
    }
    else if (reg == ICR)
    {
        part.ris &= ~value;
    }
    else if (reg == DMACR)
    {
        part.dmacr = value;
    }
    else
    {
        ADD_FAILURE() << "a write of register " << reg;
    }
    note(part, true, reg, value);
}

namespace
{
    void part_reset()
    {
        kickos::test::g_window = {PLACE, BASE, 0x1000u, KOS_WINDOW_DEVICE, nullptr};
        kickos::test::g_second = {};
        g_part = Part{};
        g_second_part = Part{};
        g_clock_hz = 24000000u;
        g_enable_rc = 0;
        g_enabled_at = NO_PLACE;
    }

    struct Pl011Bench
    {
        static constexpr kickos::test::uart::Part PART = kickos::test::uart::Part::PL011;
        static constexpr uint32_t BAUD = 115200u;
        static constexpr kickos::test::uart::RateEdge EDGES[] = {
            {1511811u, 1500000, 1511812u}, {23u, 23, 22u}, {115000u, 114970, 0u}};

        void power_on() { part_reset(); }

        int32_t open(struct kos_uart* u, struct kos_uart_config const* cfg, char const* device = nullptr)
        {
            return engine::open_window(u, PLACE, device, cfg);
        }

        // A shifter that never ends its character: the last thing an open waits on.
        void refuse(struct kos_uart_config*)
        {
            g_part.divisor(13u, 1u);
            g_part.cr = CR_RUN;
            g_part.shifting = true;
            g_part.jammed = true;
        }

        uint32_t writes()
        {
            uint32_t n = g_part.writes();
            if (g_enabled_at != NO_PLACE)
            {
                n++;
            }
            return n;
        }
    };

    class Pl011 : public ::testing::Test
    {
      protected:
        void SetUp() override { part_reset(); }

        int32_t open_logged(uint32_t baud)
        {
            cfg_.stats = &stats_;
            cfg_.baud = baud;
            return engine::open_window(&uart_, PLACE, nullptr, &cfg_);
        }

        // An accepted open leaves the log empty for the case's own accesses.
        int32_t open(uint32_t baud)
        {
            int32_t const rc = open_logged(baud);
            if (rc > 0)
            {
                g_part.log.clear();
                g_part.sleeps = 0;
            }
            return rc;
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
        unsigned char src_[80] = {};
    };

    TEST_F(Pl011, an_open_programs_the_nearest_divisor_and_reports_its_rate)
    {
        EXPECT_EQ(open(115200u), 115246) << "96000000 / 833, rounded down";
        EXPECT_EQ(uart_.regs, BASE);
        EXPECT_EQ(g_part.clock_asked_at, PLACE) << "the clock is asked of the place, never of an address";
        EXPECT_EQ(g_part.run_ibrd, 13u);
        EXPECT_EQ(g_part.run_fbrd, 1u);
        EXPECT_EQ(open(9600u), 9600);
        EXPECT_EQ(g_part.run_ibrd, 156u);
        EXPECT_EQ(g_part.run_fbrd, 16u);
    }

    TEST_F(Pl011, an_open_stops_the_channel_before_it_moves_the_divisor_and_arms_last)
    {
        g_part.cr = CR_RUN | CR_CTSEN | CR_LBE;
        g_part.imsc = INT_TX;
        ASSERT_GT(open_logged(115200u), 0);
        std::vector<Access> writes;
        for (Access const& a : g_part.log)
        {
            if (a.write)
            {
                writes.push_back(a);
            }
        }
        ASSERT_GE(writes.size(), 9u);
        EXPECT_EQ(writes[0].reg, IMSC);
        EXPECT_EQ(writes[0].value, 0u);
        EXPECT_EQ(writes[1].reg, CR);
        EXPECT_EQ(writes[1].value, 0u);
        int const ibrd = g_part.first(true, IBRD);
        int const fbrd = g_part.first(true, FBRD);
        int const lcr_h = g_part.first(true, LCR_H);
        EXPECT_GT(ibrd, g_part.first(true, CR));
        EXPECT_LT(ibrd, lcr_h) << "the divisor latches on the LCR_H write";
        EXPECT_LT(fbrd, lcr_h);
        EXPECT_EQ(writes.back().reg, IMSC) << "no source is armed before the channel runs";
        EXPECT_EQ(g_part.imsc, INT_RX_ALL);
        EXPECT_EQ(g_part.cr, CR_RUN) << "CTSEN gates every byte, LBE loops the line back";
        EXPECT_EQ(g_part.ifls, 0x02u) << "receive at 1/8, transmit at 1/2";
        EXPECT_EQ(g_part.dmacr, 0u);
        EXPECT_EQ(g_part.lcr_h, 0x70u) << "8 bits, FIFOs on";
    }

    TEST_F(Pl011, a_frame_is_encoded_into_lcr_h)
    {
        struct Row
        {
            uint8_t data_bits;
            uint8_t stop_bits;
            uint8_t parity;
            uint32_t lcr_h;
        };
        Row const rows[] = {
            {5u, 1u, KOS_UART_PARITY_NONE, 0x00u}, {6u, 1u, KOS_UART_PARITY_NONE, 0x20u},
            {7u, 1u, KOS_UART_PARITY_NONE, 0x40u}, {8u, 1u, KOS_UART_PARITY_NONE, 0x60u},
            {8u, 2u, KOS_UART_PARITY_NONE, 0x68u}, {8u, 1u, KOS_UART_PARITY_ODD, 0x62u},
            {7u, 2u, KOS_UART_PARITY_EVEN, 0x4Eu}, {5u, 2u, KOS_UART_PARITY_EVEN, 0x0Eu},
            {8u, 1u, KOS_UART_PARITY_MARK, 0xE2u}, {8u, 1u, KOS_UART_PARITY_SPACE, 0xE6u},
        };
        for (Row const& row : rows)
        {
            cfg_.data_bits = row.data_bits;
            cfg_.stop_bits = row.stop_bits;
            cfg_.parity = row.parity;
            EXPECT_GT(open(115200u), 0);
            EXPECT_EQ(g_part.lcr_h, row.lcr_h | LCR_H_FEN)
                << static_cast<unsigned>(row.data_bits) << " bits, "
                << static_cast<unsigned>(row.stop_bits) << " stop, parity "
                << static_cast<unsigned>(row.parity);
        }
    }

    TEST_F(Pl011, a_frame_the_part_cannot_make_is_refused_and_nothing_is_written)
    {
        cfg_.data_bits = 9u;
        EXPECT_EQ(open(115200u), -KOS_ENOTSUP);
        cfg_.data_bits = 4u;
        EXPECT_EQ(open(115200u), -KOS_ENOTSUP);
        cfg_.data_bits = 8u;
        cfg_.stop_bits = 3u;
        EXPECT_EQ(open(115200u), -KOS_ENOTSUP);
        EXPECT_EQ(g_part.writes(), 0u);
    }

    TEST_F(Pl011, a_rate_at_an_end_of_the_divisor_programs_that_end)
    {
        EXPECT_EQ(open(1511811u), 1500000) << "the last request that rounds to IBRD 1";
        EXPECT_EQ(g_part.run_ibrd, 1u);
        EXPECT_EQ(g_part.run_fbrd, 0u);
        EXPECT_EQ(open(23u), 23);
        EXPECT_EQ(g_part.run_ibrd, 65217u);
        EXPECT_EQ(kos_counter_load(&stats_.measured),
                  KOS_UART_STAT_RX_BYTES | KOS_UART_STAT_RX_DROPPED | KOS_UART_STAT_RX_FRAMING
                      | KOS_UART_STAT_RX_PARITY)
            << "the part flags no noise";
    }

    TEST_F(Pl011, a_rate_past_the_divisor_s_reach_is_refused_before_the_enable)
    {
        EXPECT_EQ(open(3000000u), -KOS_ENOTSUP) << "IBRD would be 0";
        EXPECT_EQ(open(22u), -KOS_ENOTSUP) << "IBRD would pass 65535";
        EXPECT_EQ(g_enabled_at, NO_PLACE) << "a block enabled for a rate it cannot run";
        g_clock_hz = (1u << 30) + 16000u;
        EXPECT_EQ(open(1u), -KOS_ENOTSUP) << "2^32 + 64000 must not wrap into IBRD 1000";
        EXPECT_EQ(g_part.writes(), 0u);
    }

    TEST_F(Pl011, a_clock_the_chip_cannot_report_is_refused)
    {
        g_clock_hz = 0u;
        EXPECT_EQ(open(115200u), -KOS_ENOTSUP);
        EXPECT_EQ(g_part.writes(), 0u);
    }

    TEST_F(Pl011, baud_0_keeps_the_divisor_it_finds)
    {
        g_part.divisor(156u, 16u);
        EXPECT_EQ(open(0u), 9600);
        EXPECT_EQ(g_part.run_ibrd, 156u);
        EXPECT_EQ(g_part.run_fbrd, 16u);
    }

    TEST_F(Pl011, baud_0_over_a_divisor_the_part_does_not_run_is_refused)
    {
        EXPECT_EQ(open(0u), -KOS_ENOTSUP) << "IBRD 0";
        g_part.divisor(65535u, 1u);
        EXPECT_EQ(open(0u), -KOS_ENOTSUP) << "a fraction at IBRD 65535 aborts the character";
        g_part.divisor(65535u, 0u);
        g_clock_hz = 1000u;
        EXPECT_EQ(open(0u), -KOS_ENOTSUP) << "a rate that rounds down to 0 is not a rate";
        EXPECT_EQ(g_part.writes(), 0u);
    }

    TEST_F(Pl011, an_open_releases_the_block_before_its_first_register_access)
    {
        g_part.in_reset = true;
        EXPECT_GT(open(115200u), 0);
        EXPECT_EQ(g_enabled_at, PLACE) << "the block is named by its place, never by an address";
        EXPECT_FALSE(g_part.in_reset);
        g_part = Part{};
        g_part.in_reset = true;
        EXPECT_EQ(open(0u), -KOS_ENOTSUP) << "the divisor in place is read behind the release too";
    }

    TEST_F(Pl011, an_enable_the_kernel_refuses_refuses_the_open)
    {
        int32_t const enable[][2] = {{-KOS_EBUSY, -KOS_EBUSY}, {-KOS_EIO, -KOS_EIO}, {-KOS_ENOTSUP, -KOS_ENOTSUP}};
        for (auto const& pair : enable)
        {
            g_part.in_reset = true;
            g_enable_rc = pair[0];
            EXPECT_EQ(open(115200u), pair[1]) << "kos_periph_enable " << pair[0];
            EXPECT_TRUE(g_part.log.empty());
        }
    }

    TEST_F(Pl011, a_block_with_no_clock_is_not_enabled)
    {
        g_clock_hz = 0u;
        EXPECT_EQ(open(115200u), -KOS_ENOTSUP);
        EXPECT_EQ(g_enabled_at, NO_PLACE);
    }

    TEST_F(Pl011, an_open_waits_out_the_transmitter_it_finds)
    {
        g_part.divisor(13u, 1u);
        g_part.cr = CR_RUN;
        g_part.tx_held = 3u;
        g_part.shifting = true;
        EXPECT_GT(open_logged(9600u), 0);
        EXPECT_GE(g_part.sleeps, 4u) << "the bytes left on a wait that sleeps";
        EXPECT_EQ(g_part.tx_held, 0u);
        EXPECT_FALSE(g_part.shifting);
        EXPECT_FALSE(g_part.moved_under_transmission);
        EXPECT_EQ(g_part.left_at, std::vector<uint32_t>(3u, 13u)) << "at the divisor they were queued at";
        EXPECT_EQ(g_part.run_ibrd, 156u);
        int const first_write = g_part.first(true, IMSC);
        ASSERT_GE(first_write, 0);
        EXPECT_EQ(g_part.log[static_cast<size_t>(first_write)].value, 0u);
        for (int i = 0; i < first_write; i++)
        {
            EXPECT_FALSE(g_part.log[static_cast<size_t>(i)].write) << "a write ahead of the wait";
        }
    }

    TEST_F(Pl011, a_transmitter_that_never_drains_refuses_the_open_and_writes_nothing)
    {
        g_part.divisor(13u, 1u);
        g_part.cr = CR_RUN;
        g_part.shifting = true;
        g_part.jammed = true;
        EXPECT_EQ(open(9600u), -KOS_EBUSY);
        EXPECT_EQ(g_part.sleeps, DEPTH + 1u) << "bounded by the FIFO and the shifter";
        EXPECT_EQ(g_part.writes(), 0u);
    }

    TEST_F(Pl011, an_open_lets_the_character_under_reception_end_before_the_divisor_moves)
    {
        g_part.divisor(13u, 1u);
        g_part.cr = CR_RUN;
        g_part.receiving = true;
        ASSERT_GT(open_logged(9600u), 0);
        EXPECT_FALSE(g_part.moved_under_reception);
        int const stopped = g_part.first(true, CR);
        int const moved = g_part.first(true, IBRD);
        ASSERT_GE(stopped, 0);
        ASSERT_GT(moved, stopped);
        ASSERT_EQ(g_part.sleeps, 1u);
        EXPECT_GT(g_part.slept_at.front(), static_cast<size_t>(stopped))
            << "a character that starts between the wait and the stop is not waited for";
        EXPECT_LE(g_part.slept_at.front(), static_cast<size_t>(moved));
    }

    // A close stops the channel and the character under way still completes (Table 3-12): a reopen
    // inside it finds CR 0.
    TEST_F(Pl011, a_reopen_inside_the_last_character_of_a_close_lets_it_end)
    {
        g_part.divisor(13u, 1u);
        g_part.cr = 0u;
        g_part.receiving = true;
        ASSERT_GT(open_logged(9600u), 0);
        EXPECT_FALSE(g_part.moved_under_reception) << "the receiver has no flag to say it is busy";
        EXPECT_EQ(g_part.sleeps, 1u);

        g_part = Part{};
        g_part.divisor(13u, 1u);
        g_part.cr = 0u;
        g_part.shifting = true;
        ASSERT_GT(open_logged(9600u), 0);
        EXPECT_FALSE(g_part.moved_under_transmission);
        EXPECT_FALSE(g_part.shifting);
    }

    TEST_F(Pl011, an_open_over_a_part_with_no_divisor_does_not_wait)
    {
        ASSERT_GT(open_logged(9600u), 0);
        EXPECT_EQ(g_part.sleeps, 0u);
    }

    TEST_F(Pl011, an_open_drops_what_arrived_before_it_uncounted)
    {
        for (uint32_t i = 0; i < DEPTH; i++)
        {
            g_part.receive('x');
        }
        g_part.receive('y');
        g_part.rx.pop_front();
        g_part.receive('z' | DR_FE);
        ASSERT_NE(g_part.rx.back() & DR_OE, 0u);
        ASSERT_GT(open(115200u), 0);
        EXPECT_TRUE(g_part.rx.empty());
        EXPECT_FALSE(g_part.interrupt());
        unsigned char dst[4] = {};
        EXPECT_EQ(engine::read(&uart_, dst, sizeof(dst)), -KOS_EAGAIN);
        EXPECT_EQ(kos_counter_load(&stats_.rx_bytes), 0u);
        EXPECT_EQ(kos_counter_load(&stats_.rx_framing), 0u);
        EXPECT_EQ(kos_counter_load(&stats_.rx_dropped), 0u);
    }

    // The kernel's console never reads: its FIFO is full and overrun at the handover, and the
    // overrun state rides the first character received after the open (2.4.3).
    TEST_F(Pl011, an_overrun_pending_at_the_open_is_not_charged_to_the_new_holder)
    {
        for (uint32_t i = 0; i < DEPTH + 3u; i++)
        {
            g_part.receive('x');
        }
        ASSERT_TRUE(g_part.overrun);
        ASSERT_GT(open(115200u), 0);
        EXPECT_FALSE(g_part.interrupt());
        g_part.receive('t');
        ASSERT_NE(g_part.rx.back() & DR_OE, 0u);
        g_part.line_goes_quiet();
        unsigned char dst[4] = {};
        EXPECT_EQ(engine::read(&uart_, dst, sizeof(dst)), 1);
        EXPECT_EQ(dst[0], 't');
        EXPECT_EQ(kos_counter_load(&stats_.rx_dropped), 0u);
    }

    // The opening thread is held off between the clear and the end of its drain for longer than
    // a FIFO takes to fill.
    TEST_F(Pl011, an_overrun_latched_inside_the_open_is_cleared_uncounted)
    {
        g_part.receive('x');
        bool flooded = false;
        g_part.after = [&flooded](Access const& a) {
            if (a.write and a.reg == ICR and not flooded)
            {
                flooded = true;
                for (uint32_t i = 0; i < DEPTH + 1u; i++)
                {
                    g_part.receive('y');
                }
            }
        };
        ASSERT_GT(open(115200u), 0);
        g_part.after = nullptr;
        ASSERT_TRUE(flooded);
        EXPECT_EQ(g_part.ris & INT_OE, 0u);
        EXPECT_FALSE(g_part.interrupt());
        unsigned char dst[4] = {};
        EXPECT_EQ(engine::read(&uart_, dst, sizeof(dst)), -KOS_EAGAIN);
        EXPECT_EQ(kos_counter_load(&stats_.rx_dropped), 0u);
    }

    TEST_F(Pl011, a_write_the_fifo_holds_whole_leaves_the_transmit_source_disarmed)
    {
        ASSERT_GT(open(115200u), 0);
        EXPECT_EQ(engine::write(&uart_, src_, 10u), 10);
        EXPECT_EQ(g_part.imsc, INT_RX_ALL);
        EXPECT_EQ(engine::write(&uart_, src_, DEPTH - 10u), DEPTH - 10u) << "exactly full is whole too";
        EXPECT_EQ(g_part.imsc, INT_RX_ALL);
        for (Access const& a : g_part.log)
        {
            if (a.write and a.reg == IMSC)
            {
                EXPECT_EQ(a.value & INT_TX, 0u) << "armed over a FIFO that refused nothing";
            }
        }
    }

    TEST_F(Pl011, a_write_past_the_fifo_fills_it_and_arms_the_transmit_source)
    {
        ASSERT_GT(open(115200u), 0);
        EXPECT_EQ(engine::write(&uart_, src_, 80u), DEPTH);
        EXPECT_EQ(g_part.wire.size(), DEPTH);
        EXPECT_EQ(g_part.imsc, INT_RX_ALL | INT_TX);
        EXPECT_FALSE(g_part.interrupt()) << "a full FIFO is above its level";
        g_part.transmit(DEPTH - TX_LEVEL);
        EXPECT_TRUE(g_part.interrupt()) << "the descent through the level is the wake";
    }

    // The FIFO empties between the refused store and the arm: a thread that owns no interrupt
    // mask can be preempted there for longer than 32 bytes take.
    TEST_F(Pl011, a_fifo_that_drains_before_the_arm_is_refilled_under_it)
    {
        ASSERT_GT(open(115200u), 0);
        bool drained = false;
        g_part.after = [&drained](Access const& a) {
            if (a.write and a.reg == IMSC and (a.value & INT_TX) != 0u and not drained)
            {
                drained = true;
                g_part.transmit(DEPTH);
            }
        };
        uint32_t const took = engine::write(&uart_, src_, 80u);
        ASSERT_TRUE(drained);
        EXPECT_EQ(took, 2u * DEPTH);
        EXPECT_EQ(g_part.tx_held, DEPTH)
            << "the call ended on bytes left over a FIFO whose descent had already happened";
        EXPECT_EQ(g_part.imsc, INT_RX_ALL | INT_TX);
        g_part.transmit(DEPTH - TX_LEVEL);
        EXPECT_TRUE(g_part.interrupt());
    }

    TEST_F(Pl011, a_refill_that_takes_the_rest_disarms)
    {
        ASSERT_GT(open(115200u), 0);
        g_part.after = [](Access const& a) {
            if (a.write and a.reg == IMSC and (a.value & INT_TX) != 0u)
            {
                g_part.transmit(DEPTH);
            }
        };
        EXPECT_EQ(engine::write(&uart_, src_, DEPTH + 4u), DEPTH + 4u);
        EXPECT_EQ(g_part.imsc, INT_RX_ALL) << "left armed, an idle FIFO interrupts for good";
    }

    TEST_F(Pl011, an_empty_write_disarms_the_transmit_source)
    {
        ASSERT_GT(open(115200u), 0);
        ASSERT_EQ(engine::write(&uart_, src_, 80u), DEPTH);
        g_part.transmit(DEPTH);
        ASSERT_TRUE(g_part.interrupt());
        EXPECT_EQ(engine::write(&uart_, src_, 0u), 0);
        EXPECT_FALSE(g_part.interrupt());
        EXPECT_EQ(g_part.imsc, INT_RX_ALL);
    }

    TEST_F(Pl011, a_read_drains_the_fifo_and_counts_its_bytes)
    {
        ASSERT_GT(open(115200u), 0);
        for (unsigned char c : {'a', 'b', 'c', 'd', 'e'})
        {
            g_part.receive(c);
        }
        ASSERT_TRUE(g_part.interrupt());
        unsigned char dst[8] = {};
        EXPECT_EQ(engine::read(&uart_, dst, sizeof(dst)), 5);
        EXPECT_EQ(dst[0], 'a');
        EXPECT_EQ(dst[4], 'e');
        EXPECT_EQ(kos_counter_load(&stats_.rx_bytes), 5u);
        EXPECT_FALSE(g_part.interrupt());
    }

    TEST_F(Pl011, a_lone_byte_is_read_on_the_receive_timeout)
    {
        ASSERT_GT(open(115200u), 0);
        g_part.receive('z');
        EXPECT_FALSE(g_part.interrupt()) << "one byte is below the receive level";
        g_part.line_goes_quiet();
        ASSERT_TRUE(g_part.interrupt());
        unsigned char dst[8] = {};
        EXPECT_EQ(engine::read(&uart_, dst, sizeof(dst)), 1);
        EXPECT_EQ(dst[0], 'z');
        EXPECT_FALSE(g_part.interrupt());
    }

    // A byte lands after the drain saw the FIFO empty, and its timeout expires before the call
    // returns.
    TEST_F(Pl011, a_byte_that_times_out_behind_the_drain_keeps_its_interrupt)
    {
        ASSERT_GT(open(115200u), 0);
        g_part.receive('a');
        g_part.line_goes_quiet();
        bool landed = false;
        g_part.after = [&landed](Access const& a) {
            if (not a.write and a.reg == FR and (a.value & FR_RXFE) != 0u and not landed)
            {
                landed = true;
                g_part.receive('b');
                g_part.line_goes_quiet();
            }
        };
        unsigned char dst[8] = {};
        EXPECT_EQ(engine::read(&uart_, dst, sizeof(dst)), 1);
        ASSERT_TRUE(landed);
        EXPECT_TRUE(g_part.interrupt())
            << "the byte sits below the receive level with its timeout cleared: nothing wakes the "
               "driver until another byte comes";
        g_part.after = nullptr;
        EXPECT_EQ(engine::read(&uart_, dst, sizeof(dst)), 1);
        EXPECT_EQ(dst[0], 'b');
    }

    TEST_F(Pl011, the_latches_are_cleared_before_the_first_byte_is_taken)
    {
        ASSERT_GT(open(115200u), 0);
        g_part.receive('a');
        g_part.line_goes_quiet();
        unsigned char dst[8] = {};
        EXPECT_EQ(engine::read(&uart_, dst, sizeof(dst)), 1);
        int const cleared = g_part.first(true, ICR);
        ASSERT_GE(cleared, 0);
        EXPECT_LT(cleared, g_part.first(false, DR));
    }

    // An overrun latches between the RIS read and the clear that follows it.
    TEST_F(Pl011, a_latch_set_behind_the_clear_is_kept_and_counted)
    {
        ASSERT_GT(open(115200u), 0);
        g_part.ris |= INT_RT;
        bool again = false;
        g_part.after = [&again](Access const& a) {
            if (not a.write and a.reg == RIS and not again)
            {
                again = true;
                g_part.ris |= INT_OE;
            }
        };
        unsigned char dst[8] = {};
        EXPECT_EQ(engine::read(&uart_, dst, sizeof(dst)), -KOS_EAGAIN);
        ASSERT_TRUE(again);
        EXPECT_EQ(g_part.ris & INT_RT, 0u);
        EXPECT_EQ(kos_counter_load(&stats_.rx_dropped), 1u) << "a latch the driver never saw was cleared";
        EXPECT_FALSE(g_part.interrupt()) << "a latch left set holds the level line asserted";
    }

    TEST_F(Pl011, an_overrun_is_counted_at_its_latch_and_the_bytes_around_it_delivered)
    {
        ASSERT_GT(open(115200u), 0);
        for (uint32_t i = 0; i < DEPTH; i++)
        {
            g_part.receive('a');
        }
        g_part.receive('L');
        g_part.receive('L');
        ASSERT_NE(g_part.ris & INT_OE, 0u);
        unsigned char dst[DEPTH] = {};
        EXPECT_EQ(engine::read(&uart_, dst, DEPTH), DEPTH);
        EXPECT_EQ(g_part.ris & INT_OE, 0u) << "the latch left set holds the level line asserted";
        EXPECT_EQ(kos_counter_load(&stats_.rx_dropped), 1u)
            << "an overrun after which no character arrives is lost with its latch";
        EXPECT_FALSE(g_part.interrupt());
        g_part.receive('n');
        g_part.receive('o');
        ASSERT_NE(g_part.rx.front() & DR_OE, 0u);
        EXPECT_EQ(engine::read(&uart_, dst, DEPTH), 2);
        EXPECT_EQ(dst[0], 'n') << "the character that carries OE is itself whole";
        EXPECT_EQ(dst[1], 'o');
        EXPECT_EQ(kos_counter_load(&stats_.rx_dropped), 1u) << "the latch and the tag are one overrun";
        EXPECT_EQ(kos_counter_load(&stats_.rx_bytes), DEPTH + 2u);
        EXPECT_EQ(kos_counter_load(&stats_.rx_framing), 0u);
        EXPECT_EQ(kos_counter_load(&stats_.rx_parity), 0u);
    }

    // The FIFO overruns again while the read drains it, and nothing arrives afterwards.
    TEST_F(Pl011, an_overrun_latched_during_the_drain_is_counted_by_the_same_read)
    {
        ASSERT_GT(open(115200u), 0);
        g_part.receive('a');
        g_part.line_goes_quiet();
        bool lost = false;
        g_part.after = [&lost](Access const& a) {
            if (not a.write and a.reg == DR and not lost)
            {
                lost = true;
                g_part.ris |= INT_OE;
            }
        };
        unsigned char dst[8] = {};
        EXPECT_EQ(engine::read(&uart_, dst, sizeof(dst)), 1);
        ASSERT_TRUE(lost);
        EXPECT_EQ(kos_counter_load(&stats_.rx_dropped), 1u);
        EXPECT_FALSE(g_part.interrupt()) << "a wake that finds an empty FIFO";
    }

    TEST_F(Pl011, an_overrun_with_no_character_behind_it_wakes_the_driver)
    {
        ASSERT_GT(open(115200u), 0);
        g_part.ris |= INT_OE;
        EXPECT_TRUE(g_part.interrupt()) << "nothing else says the byte was lost";
    }

    TEST_F(Pl011, a_byte_with_a_framing_or_parity_error_is_dropped_and_counted)
    {
        ASSERT_GT(open(115200u), 0);
        g_part.receive('a');
        g_part.receive('b' | DR_FE);
        g_part.receive('c' | DR_PE);
        g_part.receive('d' | DR_FE | DR_PE);
        g_part.receive('e');
        unsigned char dst[8] = {};
        EXPECT_EQ(engine::read(&uart_, dst, sizeof(dst)), 2);
        EXPECT_EQ(dst[0], 'a');
        EXPECT_EQ(dst[1], 'e');
        EXPECT_EQ(kos_counter_load(&stats_.rx_bytes), 2u);
        EXPECT_EQ(kos_counter_load(&stats_.rx_framing), 2u);
        EXPECT_EQ(kos_counter_load(&stats_.rx_parity), 2u);
        EXPECT_EQ(kos_counter_load(&stats_.rx_dropped), 0u);
        EXPECT_NE(g_part.ris & (INT_FE | INT_PE), 0u);
        EXPECT_FALSE(g_part.interrupt()) << "an error latch armed for a character already read";
    }

    TEST_F(Pl011, a_break_is_dropped_as_one_framing_error)
    {
        ASSERT_GT(open(115200u), 0);
        g_part.receive(0x00u | DR_BE | DR_FE | DR_PE);
        g_part.receive(0x00u | DR_BE);
        g_part.receive('k');
        unsigned char dst[8] = {};
        EXPECT_EQ(engine::read(&uart_, dst, sizeof(dst)), 1);
        EXPECT_EQ(dst[0], 'k');
        EXPECT_EQ(kos_counter_load(&stats_.rx_framing), 2u);
        EXPECT_EQ(kos_counter_load(&stats_.rx_parity), 0u);
        EXPECT_FALSE(g_part.interrupt());
    }

    TEST_F(Pl011, a_read_examines_n_words_at_most_dropped_ones_included)
    {
        ASSERT_GT(open(115200u), 0);
        g_part.receive('a' | DR_FE);
        g_part.receive('b' | DR_PE);
        g_part.receive('c');
        g_part.receive('d');
        unsigned char dst[3] = {};
        EXPECT_EQ(engine::read(&uart_, dst, sizeof(dst)), 1);
        EXPECT_EQ(dst[0], 'c');
        EXPECT_EQ(g_part.rx.size(), 1u);
        unsigned char two[2] = {};
        g_part.rx.clear();
        g_part.receive('e' | DR_FE);
        g_part.receive('f' | DR_FE);
        g_part.receive('g');
        EXPECT_EQ(engine::read(&uart_, two, sizeof(two)), 0) << "n words all dropped return 0";
        EXPECT_EQ(g_part.rx.size(), 1u) << "with more behind them";
    }

    TEST_F(Pl011, a_drained_test_never_waits)
    {
        ASSERT_GT(open(115200u), 0);
        EXPECT_EQ(engine::drained(&uart_), 0);
        ASSERT_EQ(engine::write(&uart_, src_, 2u), 2);
        EXPECT_EQ(engine::drained(&uart_), -KOS_EBUSY);
        g_part.tx_held = 0u;
        g_part.shifting = true;
        EXPECT_EQ(engine::drained(&uart_), -KOS_EBUSY) << "an empty FIFO is not a sent byte";
        EXPECT_EQ(g_part.sleeps, 0u);
    }

    TEST_F(Pl011, a_flush_waits_for_the_last_stop_bit_asleep)
    {
        ASSERT_GT(open(115200u), 0);
        EXPECT_EQ(engine::flush(&uart_), 0);
        EXPECT_EQ(g_part.sleeps, 0u) << "a drained transmitter costs no sleep";
        ASSERT_EQ(engine::write(&uart_, src_, 5u), 5);
        EXPECT_EQ(engine::flush(&uart_), 0);
        EXPECT_GE(g_part.sleeps, 5u);
        EXPECT_FALSE(g_part.shifting);
        EXPECT_EQ(g_part.tx_held, 0u);
    }

    TEST_F(Pl011, a_flush_is_bounded_by_the_fifo_and_the_shifter)
    {
        ASSERT_GT(open(115200u), 0);
        ASSERT_EQ(engine::write(&uart_, src_, 80u), DEPTH);
        g_part.shifting = true;
        EXPECT_EQ(engine::flush(&uart_), 0) << "a full FIFO behind a busy shifter drains inside the bound";
        EXPECT_LE(g_part.sleeps, DEPTH + 1u);
        g_part.sleeps = 0;
        ASSERT_EQ(engine::write(&uart_, src_, 1u), 1);
        g_part.cr = 0u; // a stopped transmitter never drains
        EXPECT_EQ(engine::flush(&uart_), -KOS_EBUSY);
        EXPECT_EQ(g_part.sleeps, DEPTH + 1u);
    }

    TEST_F(Pl011, a_flush_with_no_divisor_in_place_refuses_at_once)
    {
        ASSERT_GT(open(115200u), 0);
        ASSERT_EQ(engine::write(&uart_, src_, 1u), 1);
        g_part.ibrd = 0u;
        EXPECT_EQ(engine::flush(&uart_), -KOS_EBUSY);
        EXPECT_EQ(g_part.sleeps, 0u) << "a sleep of no time yields and bounds nothing";
    }

    TEST_F(Pl011, a_close_stops_the_channel_and_a_reopen_arms_it_again)
    {
        ASSERT_GT(open(115200u), 0);
        EXPECT_EQ(engine::close(&uart_), 0);
        EXPECT_EQ(g_part.imsc, 0u);
        EXPECT_EQ(g_part.cr, 0u);
        EXPECT_EQ(open(115200u), 115246);
        EXPECT_EQ(uart_.regs, BASE);
        EXPECT_EQ(g_part.imsc, INT_RX_ALL);
        EXPECT_EQ(g_part.cr, CR_RUN);
    }
}

namespace kickos::test::uart
{
    // One task on two UARTs in one loop, as a GPS on one and a modem on the other.
    TEST_F(Pl011, two_uarts_held_by_one_task_each_reach_only_their_own_registers)
    {
        kickos::test::g_second = {SECOND_PLACE, SECOND_BASE, 0x1000u, KOS_WINDOW_DEVICE, nullptr};
        struct kos_uart_stats modem_stats = {};
        struct kos_uart modem = {};
        struct kos_uart_config modem_cfg = cfg_;
        modem_cfg.stats = &modem_stats;
        modem_cfg.baud = 9600u;
        ASSERT_GT(open(115200u), 0);
        uint32_t const gps_divisor = g_part.run_ibrd;
        ASSERT_GT(engine::open_window(&modem, SECOND_PLACE, nullptr, &modem_cfg), 0);
        EXPECT_EQ(uart_.regs, BASE) << "opening the second UART moved the first";
        EXPECT_EQ(modem.regs, SECOND_BASE);
        EXPECT_EQ(g_part.run_ibrd, gps_divisor) << "the second open reprogrammed the first's rate";
        ASSERT_NE(g_second_part.run_ibrd, gps_divisor);

        for (unsigned char round = 0u; round < 3u; round++)
        {
            unsigned char const to_gps = static_cast<unsigned char>('a' + round);
            unsigned char const to_modem = static_cast<unsigned char>('A' + round);
            EXPECT_EQ(engine::write(&uart_, &to_gps, 1u), 1);
            EXPECT_EQ(engine::write(&modem, &to_modem, 1u), 1);
            g_part.receive(static_cast<uint32_t>('0' + round));
            g_second_part.receive(static_cast<uint32_t>('5' + round));
            unsigned char got = 0u;
            ASSERT_EQ(engine::read(&modem, &got, 1u), 1);
            EXPECT_EQ(got, '5' + round) << "the second UART read the first's receive FIFO";
            ASSERT_EQ(engine::read(&uart_, &got, 1u), 1);
            EXPECT_EQ(got, '0' + round);
        }
        EXPECT_EQ(g_part.wire, (std::vector<uint8_t>{'a', 'b', 'c'}));
        EXPECT_EQ(g_second_part.wire, (std::vector<uint8_t>{'A', 'B', 'C'}));
        EXPECT_EQ(kos_counter_load(&stats_.rx_bytes), 3u);
        EXPECT_EQ(kos_counter_load(&modem_stats.rx_bytes), 3u);

        EXPECT_EQ(engine::close(&modem), 0);
        EXPECT_EQ(uart_.regs, BASE) << "closing one UART closed the other";
        EXPECT_NE(g_part.cr & CR_UARTEN, 0u) << "and stopped its controller";
    }

    INSTANTIATE_TYPED_TEST_SUITE_P(Pl011, UartContract, Pl011Bench);
}
