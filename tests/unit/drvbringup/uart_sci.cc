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

#include <gtest/gtest.h>

#include <stdint.h>

#include <vector>

namespace
{
    namespace rs = kickos::rx::reg::sci;

    constexpr uintptr_t BASE = 0x0008A000u;
    // The place of the spawn list that holds the window.
    constexpr uint32_t PLACE = 2u;
    constexpr uint32_t PCLKB_HZ = 60000000u;
    constexpr uintptr_t POISON = 0xDEAD0000u;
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
            return kos_uart_open_window(&uart_, PLACE, nullptr, &cfg_);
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
                                       .line_index = 0u};
        unsigned char dst_[4] = {};
    };

    TEST_F(UartSci, an_open_the_cfg_check_refuses_leaves_regs_0)
    {
        uart_.regs = POISON;
        cfg_.rsv = 1u;
        EXPECT_EQ(open(115200u), -KOS_EINVAL);
        EXPECT_EQ(uart_.regs, 0u);
        EXPECT_EQ(g_part.writes, 0u);
    }

    TEST_F(UartSci, an_open_over_a_busy_transmitter_leaves_regs_0)
    {
        g_part.ssr = static_cast<uint8_t>(g_part.ssr & ~rs::SSR_TEND);
        EXPECT_EQ(open(115200u), -KOS_EBUSY);
        EXPECT_EQ(uart_.regs, 0u);
        EXPECT_EQ(g_part.writes, 0u);
    }

    TEST_F(UartSci, an_open_with_no_clock_to_divide_leaves_regs_0)
    {
        g_part.clock_hz = 0u;
        EXPECT_EQ(open(115200u), -KOS_ENOTSUP);
        EXPECT_EQ(uart_.regs, 0u);
    }

    TEST_F(UartSci, an_open_at_a_rate_past_the_divider_leaves_regs_0)
    {
        EXPECT_EQ(open(1u), -KOS_ENOTSUP);
        EXPECT_EQ(uart_.regs, 0u);
    }

    TEST_F(UartSci, an_open_that_cannot_read_its_rate_closes_the_channel_and_leaves_regs_0)
    {
        g_part.semr = rs::SEMR_BRME;
        EXPECT_EQ(open(0u), -KOS_ENOTSUP) << "the modulation register is outside the window";
        EXPECT_EQ(uart_.regs, 0u);
        EXPECT_EQ(g_part.scr, 0u) << "a refused open left the channel enabled";
    }

    TEST_F(UartSci, a_close_zeroes_regs_and_a_second_one_touches_nothing)
    {
        ASSERT_GT(open(115200u), 0);
        EXPECT_EQ(kos_uart_close(&uart_), 0);
        EXPECT_EQ(g_part.scr, 0u);
        EXPECT_EQ(uart_.regs, 0u);
        uint32_t const writes = g_part.writes;
        EXPECT_EQ(kos_uart_close(&uart_), 0);
        EXPECT_EQ(g_part.writes, writes) << "a store through regs 0";
    }

    TEST_F(UartSci, an_overrun_is_counted_and_the_byte_rdr_kept_is_delivered)
    {
        ASSERT_GT(open(115200u), 0);
        receive(0x41u, rs::SSR_RDRF | rs::SSR_ORER);
        EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u), 1u) << "the byte received before the overrun";
        EXPECT_EQ(dst_[0], 0x41u);
        EXPECT_EQ(count(stats_.rx_dropped), 1u);
        EXPECT_EQ(count(stats_.rx_bytes), 1u);
        EXPECT_EQ(g_part.ssr & (rs::SSR_ERRORS | rs::SSR_RDRF), 0u);
    }

    TEST_F(UartSci, an_overrun_with_the_errors_of_the_lost_frame_still_delivers_the_kept_byte)
    {
        ASSERT_GT(open(115200u), 0);
        receive(0x41u, rs::SSR_RDRF | rs::SSR_ORER | rs::SSR_FER | rs::SSR_PER);
        EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u), 1u);
        EXPECT_EQ(dst_[0], 0x41u);
        EXPECT_EQ(count(stats_.rx_dropped), 1u);
        EXPECT_EQ(count(stats_.rx_framing), 1u);
        EXPECT_EQ(count(stats_.rx_parity), 1u);
    }

    TEST_F(UartSci, an_overrun_whose_kept_byte_was_already_read_delivers_nothing)
    {
        ASSERT_GT(open(115200u), 0);
        receive(0x41u, rs::SSR_ORER);
        EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u), 0u) << "RDR holds a byte already delivered";
        EXPECT_EQ(count(stats_.rx_dropped), 1u);
        EXPECT_EQ(count(stats_.rx_bytes), 0u);
    }

    TEST_F(UartSci, a_byte_with_a_framing_or_parity_error_is_dropped_and_counted)
    {
        ASSERT_GT(open(115200u), 0);
        receive(0x41u, rs::SSR_RDRF | rs::SSR_FER);
        EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u), 0u);
        receive(0x42u, rs::SSR_RDRF | rs::SSR_PER);
        EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u), 0u);
        receive(0x43u, rs::SSR_RDRF);
        EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u), 1u);
        EXPECT_EQ(dst_[0], 0x43u);
        EXPECT_EQ(count(stats_.rx_framing), 1u);
        EXPECT_EQ(count(stats_.rx_parity), 1u);
        EXPECT_EQ(count(stats_.rx_bytes), 1u);
    }

    TEST_F(UartSci, a_place_with_no_device_window_is_refused_before_any_register)
    {
        uint32_t const writes = g_part.writes;
        cfg_.stats = &stats_;
        EXPECT_EQ(kos_uart_open_window(&uart_, PLACE + 1u, nullptr, &cfg_), -KOS_EBADF);
        EXPECT_EQ(uart_.regs, 0u);
        EXPECT_EQ(g_part.writes, writes);
    }
}
