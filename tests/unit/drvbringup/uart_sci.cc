// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The RX72M SCI backend of <kickos/driver/uart.h> (system/driver/rx72m/uart_sci.cc) over a model
// of the channel's status register as the RX72M hardware manual R01UH0804EJ0120 sec.42.2.11
// states it: ORER, FER and PER clear on a 0 written after a read that showed them, RDRF on a
// read of RDR, and RDR keeps the byte received before an overrun (Table 42.33).

#include <kickos/driver/uart.h>
#include <kickos/io/mmio.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <regs/sci.h>

#include "window_fake.h"

#include <uart_contract.h>

#include <gtest/gtest.h>

#include <stdint.h>

#include <vector>

namespace engine = kickos::uart::engine;

namespace
{
    namespace rs = kickos::rx::reg::sci;

    constexpr uintptr_t BASE = 0x0008A000u;
    // The place of the window list that holds the window.
    constexpr uint32_t PLACE = 2u;
    constexpr uint32_t PCLKB_HZ = 60000000u;
    constexpr uint8_t SSR_IDLE = rs::SSR_TDRE | rs::SSR_TEND;

    struct Part
    {
        uint8_t smr = 0;
        uint8_t brr = 0xFFu;
        uint8_t scr = 0;
        uint8_t ssr = SSR_IDLE;
        // The error flags the last SSR read showed: a 0 written to one clears it.
        uint8_t seen = 0;
        uint8_t rdr = 0;
        uint8_t scmr = 0;
        uint8_t semr = 0;
        std::vector<uint8_t> wire;
        uint32_t writes = 0;
        uint32_t clock_hz = PCLKB_HZ;
    };

    Part g_part;
}

uint32_t mmio_read(uintptr_t addr, uint32_t width)
{
    kickos::test::uart::block_access();
    EXPECT_EQ(width, 1u) << "the register file is byte-mapped";
    uintptr_t const reg = addr - BASE;
    if (reg == rs::SSR_OFFSET)
    {
        g_part.seen = static_cast<uint8_t>(g_part.ssr & rs::SSR_ERRORS);
        return g_part.ssr;
    }
    if (reg == rs::RDR_OFFSET)
    {
        g_part.ssr = static_cast<uint8_t>(g_part.ssr & ~rs::SSR_RDRF);
        return g_part.rdr;
    }
    if (reg == rs::SMR_OFFSET)
    {
        return g_part.smr;
    }
    if (reg == rs::BRR_OFFSET)
    {
        return g_part.brr;
    }
    if (reg == rs::SCR_OFFSET)
    {
        return g_part.scr;
    }
    if (reg == rs::SEMR_OFFSET)
    {
        return g_part.semr;
    }
    ADD_FAILURE() << "a read at offset " << reg;
    return 0u;
}

void mmio_write(uintptr_t addr, uint32_t width, uint32_t value)
{
    kickos::test::uart::block_access();
    EXPECT_EQ(width, 1u) << "the register file is byte-mapped";
    uintptr_t const reg = addr - BASE;
    uint8_t const v = static_cast<uint8_t>(value);
    g_part.writes++;
    if (reg == rs::SSR_OFFSET)
    {
        EXPECT_EQ(v & (rs::SSR_TDRE | rs::SSR_RDRF), rs::SSR_TDRE | rs::SSR_RDRF)
            << "TDRE and RDRF are written as 1";
        uint8_t const cleared = static_cast<uint8_t>(g_part.seen & ~v & rs::SSR_ERRORS);
        g_part.ssr = static_cast<uint8_t>(g_part.ssr & ~cleared);
        g_part.seen = 0;
    }
    else if (reg == rs::TDR_OFFSET)
    {
        g_part.wire.push_back(v);
    }
    else if (reg == rs::SMR_OFFSET)
    {
        g_part.smr = v;
    }
    else if (reg == rs::BRR_OFFSET)
    {
        g_part.brr = v;
    }
    else if (reg == rs::SCR_OFFSET)
    {
        g_part.scr = v;
    }
    else if (reg == rs::SCMR_OFFSET)
    {
        g_part.scmr = v;
    }
    else if (reg == rs::SEMR_OFFSET)
    {
        g_part.semr = v;
    }
    else
    {
        ADD_FAILURE() << "a write at offset " << reg;
    }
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
        return g_part.clock_hz;
    }
}

namespace
{
    class UartSci : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            g_part = Part{};
            kickos::test::g_window = {PLACE, BASE, 0x100u, KOS_WINDOW_DEVICE, nullptr};
        }

        int32_t open(uint32_t baud)
        {
            cfg_.stats = &stats_;
            cfg_.baud = baud;
            return engine::open_window(&uart_, PLACE, device_, &cfg_);
        }

        void receive(uint8_t byte, uint8_t flags)
        {
            g_part.rdr = byte;
            g_part.ssr = static_cast<uint8_t>(g_part.ssr | flags);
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
                                       .line_index = 0u,
                                       .event = {}};
        unsigned char dst_[4] = {};
        char const* device_ = "/raw/sci6";
    };

    struct SciBench
    {
        static constexpr kickos::test::uart::Part PART = kickos::test::uart::Part::SCI;
        static constexpr uint32_t BAUD = 115200u;
        static constexpr kickos::test::uart::RateEdge EDGES[] = {
            {15000000u, 7500000, 15000001u}, {115u, 115, 114u}, {1000000u, 937500, 0u}};

        void power_on()
        {
            g_part = Part{};
            kickos::test::g_window = {PLACE, BASE, 0x100u, KOS_WINDOW_DEVICE, nullptr};
        }

        int32_t open(struct kos_uart* u, struct kos_uart_config const* cfg, char const* device = nullptr)
        {
            return engine::open_window(u, PLACE, device, cfg);
        }

        // A modulated divisor in place: refused with the channel already enabled.
        void refuse(struct kos_uart_config* cfg)
        {
            g_part.semr = rs::SEMR_BRME;
            cfg->baud = 0u;
        }

        uint32_t writes() { return g_part.writes; }
    };

    TEST_F(UartSci, an_open_over_a_busy_transmitter_is_refused_with_nothing_written)
    {
        g_part.ssr = static_cast<uint8_t>(g_part.ssr & ~rs::SSR_TEND);
        EXPECT_EQ(open(115200u), -KOS_EBUSY);
        EXPECT_EQ(g_part.writes, 0u);
    }

    TEST_F(UartSci, a_rate_at_an_end_of_the_dividers_programs_that_end)
    {
        EXPECT_EQ(open(20000000u), 10000000) << "60 MHz / 6, the smallest divider";
        EXPECT_EQ(g_part.brr, 0u);
        EXPECT_EQ(g_part.semr, rs::SEMR_RXDESEL | rs::SEMR_ABCSE);
        EXPECT_EQ(open(20000001u), -KOS_ENOTSUP) << "past the smallest divider";
        EXPECT_EQ(open(115u), 115) << "60 MHz / (2048 x 254), in the largest divider";
        EXPECT_EQ(g_part.brr, 253u);
        EXPECT_EQ(count(stats_.measured),
                  KOS_UART_STAT_RX_BYTES | KOS_UART_STAT_RX_DROPPED | KOS_UART_STAT_RX_FRAMING
                      | KOS_UART_STAT_RX_PARITY)
            << "the part flags no noise";
    }

    TEST_F(UartSci, a_rate_with_no_clock_is_refused_unwritten)
    {
        g_part.clock_hz = 0u;
        EXPECT_EQ(open(115200u), -KOS_ENOTSUP);
        EXPECT_EQ(g_part.writes, 0u);
    }

    TEST_F(UartSci, six_base_clocks_per_bit_are_taken_where_they_are_the_nearest)
    {
        EXPECT_EQ(open(10000000u), 10000000);
        EXPECT_EQ(g_part.semr, rs::SEMR_RXDESEL | rs::SEMR_ABCSE);
        EXPECT_EQ(g_part.smr & rs::SMR_CKS_MASK, 0u);
        EXPECT_EQ(g_part.brr, 0u);
        EXPECT_EQ(open(2000000u), 2000000) << "60 MHz / (6 x 5); 1875000 with 8 or 16";
        EXPECT_EQ(g_part.semr, rs::SEMR_RXDESEL | rs::SEMR_ABCSE);
        EXPECT_EQ(g_part.brr, 4u);
        EXPECT_EQ(open(1250000u), 1250000) << "60 MHz / (16 x 3) and / (6 x 8)";
        EXPECT_EQ(g_part.semr, rs::SEMR_RXDESEL | rs::SEMR_BGDM) << "a tie goes to 16 base clocks per bit";
        EXPECT_EQ(g_part.brr, 2u);
    }

    TEST_F(UartSci, a_channel_opened_by_its_board_name_has_its_sci_s_divider)
{
    // SCI1 and SCI12, whose SEMR has no ABCSE.
    device_ = "/dev/uart3";
    EXPECT_EQ(open(10000000u), 10000000);
    g_part = Part{};
    device_ = "/dev/uart4";
    EXPECT_EQ(open(10000000u), 7500000);
}

TEST_F(UartSci, a_channel_without_six_base_clocks_per_bit_stops_at_eight)
    {
        // SCI12 reserves the bit, and a channel no board entry names is not known to have it.
        for (char const* device : {"/raw/sci12", static_cast<char const*>(nullptr)})
        {
            device_ = device;
            EXPECT_EQ(open(15000001u), -KOS_ENOTSUP) << "past 60 MHz / 8";
            EXPECT_EQ(g_part.writes, 0u);
            EXPECT_EQ(open(10000000u), 7500000);
            EXPECT_EQ(g_part.semr, rs::SEMR_BGDM | rs::SEMR_ABCS);
            g_part = Part{};
        }
        device_ = "/raw/sci1";
        EXPECT_EQ(open(10000000u), 10000000) << "not a prefix match on sci12";
    }

    TEST_F(UartSci, a_frame_starts_on_a_falling_edge_where_the_channel_can)
    {
        g_part.semr = rs::SEMR_BGDM;
        EXPECT_GT(open(0u), 0);
        EXPECT_EQ(g_part.semr, rs::SEMR_RXDESEL | rs::SEMR_BGDM) << "the adopted divisor is kept";
        EXPECT_GT(open(115200u), 0);
        EXPECT_NE(g_part.semr & rs::SEMR_RXDESEL, 0u);
        // SCI12 reserves the bit.
        device_ = "/raw/sci12";
        g_part = Part{};
        EXPECT_GT(open(115200u), 0);
        EXPECT_EQ(g_part.semr & rs::SEMR_RXDESEL, 0u);
        g_part = Part{};
        EXPECT_GT(open(0u), 0);
        EXPECT_EQ(g_part.semr & rs::SEMR_RXDESEL, 0u);
    }

    TEST_F(UartSci, an_adopted_divisor_of_six_base_clocks_per_bit_is_read_back)
    {
        g_part.semr = rs::SEMR_ABCSE | rs::SEMR_BGDM;
        g_part.smr = 1u;
        g_part.brr = 4u;
        EXPECT_EQ(open(0u), 500000) << "60 MHz / (24 x 5)";
    }

    TEST_F(UartSci, an_open_that_cannot_read_its_rate_closes_the_channel)
    {
        g_part.semr = rs::SEMR_BRME;
        EXPECT_EQ(open(0u), -KOS_ENOTSUP) << "the modulation register is outside the window";
        EXPECT_EQ(g_part.scr, 0u) << "a refused open left the channel enabled";
    }

    TEST_F(UartSci, an_overrun_is_counted_and_the_byte_rdr_kept_is_delivered)
    {
        ASSERT_GT(open(115200u), 0);
        receive(0x41u, rs::SSR_RDRF | rs::SSR_ORER);
        EXPECT_EQ(engine::read(&uart_, dst_, 4u), 1) << "the byte received before the overrun";
        EXPECT_EQ(dst_[0], 0x41u);
        EXPECT_EQ(count(stats_.rx_dropped), 1u);
        EXPECT_EQ(count(stats_.rx_bytes), 1u);
        EXPECT_EQ(g_part.ssr & (rs::SSR_ERRORS | rs::SSR_RDRF), 0u);
    }

    TEST_F(UartSci, an_overrun_with_the_errors_of_the_lost_frame_still_delivers_the_kept_byte)
    {
        ASSERT_GT(open(115200u), 0);
        receive(0x41u, rs::SSR_RDRF | rs::SSR_ORER | rs::SSR_FER | rs::SSR_PER);
        EXPECT_EQ(engine::read(&uart_, dst_, 4u), 1);
        EXPECT_EQ(dst_[0], 0x41u);
        EXPECT_EQ(count(stats_.rx_dropped), 1u);
        EXPECT_EQ(count(stats_.rx_framing), 1u);
        EXPECT_EQ(count(stats_.rx_parity), 1u);
    }

    TEST_F(UartSci, an_overrun_whose_kept_byte_was_already_read_delivers_nothing)
    {
        ASSERT_GT(open(115200u), 0);
        receive(0x41u, rs::SSR_ORER);
        EXPECT_EQ(engine::read(&uart_, dst_, 4u), -KOS_EAGAIN) << "RDR holds a byte already delivered";
        EXPECT_EQ(count(stats_.rx_dropped), 1u);
        EXPECT_EQ(count(stats_.rx_bytes), 0u);
    }

    TEST_F(UartSci, a_byte_with_a_framing_or_parity_error_is_dropped_and_counted)
    {
        ASSERT_GT(open(115200u), 0);
        receive(0x41u, rs::SSR_RDRF | rs::SSR_FER);
        EXPECT_EQ(engine::read(&uart_, dst_, 4u), -KOS_EAGAIN);
        receive(0x42u, rs::SSR_RDRF | rs::SSR_PER);
        EXPECT_EQ(engine::read(&uart_, dst_, 4u), -KOS_EAGAIN);
        receive(0x43u, rs::SSR_RDRF);
        EXPECT_EQ(engine::read(&uart_, dst_, 4u), 1);
        EXPECT_EQ(dst_[0], 0x43u);
        EXPECT_EQ(count(stats_.rx_framing), 1u);
        EXPECT_EQ(count(stats_.rx_parity), 1u);
        EXPECT_EQ(count(stats_.rx_bytes), 1u);
        // One word looked at and dropped is not an empty receiver: 0 says to read again.
        receive(0x44u, rs::SSR_RDRF | rs::SSR_FER);
        EXPECT_EQ(engine::read(&uart_, dst_, 1u), 0);
        EXPECT_EQ(engine::read(&uart_, dst_, 1u), -KOS_EAGAIN);
    }
}

namespace kickos::test::uart
{
    INSTANTIATE_TYPED_TEST_SUITE_P(Sci, UartContract, SciBench);
}
