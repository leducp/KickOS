// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The STM32F411 USART backend of <kickos/driver/uart.h> (system/driver/stm32f411/uart_stm32f4.cc)
// over a model of the part's status register as RM0383 Rev 4 sec.19.6.1 states it: ORE, NF, FE
// and PE clear on a read of SR followed by a read of DR, PE on a write of DR as well, and RXNE
// on a read of DR.

#include <kickos/driver/uart.h>
#include <kickos/io/mmio.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <regs/usart.h>

#include "window_fake.h"

#include <uart_contract.h>

#include <gtest/gtest.h>

#include <stdint.h>

#include <vector>

namespace
{
    namespace ru = kickos::stm32f411::reg::usart;

    constexpr uintptr_t BASE = 0x40004400u;
    // The place of the spawn list that holds the window.
    constexpr uint32_t PLACE = 2u;
    constexpr uint32_t PCLK1_HZ = 16000000u;

    struct Part
    {
        uint32_t sr = ru::SR_TXE | ru::SR_TC;
        // The error flags the last SR read showed: the next DR access clears them.
        uint32_t seen = 0;
        uint8_t rdr = 0;
        uint32_t brr = 0;
        uint32_t cr1 = 0;
        uint32_t cr2 = 0;
        uint32_t cr3 = 0;
        uint32_t gtpr = 0;
        // Bytes DR takes before TXE reads 0.
        uint32_t tx_room = 1;
        std::vector<uint8_t> wire;
        uint32_t writes = 0;
        uint32_t clock_hz = PCLK1_HZ;
    };

    Part g_part;
}

uint32_t mmio_read(uintptr_t addr, uint32_t width)
{
    EXPECT_EQ(width, 4u);
    uintptr_t const reg = addr - BASE;
    if (reg == ru::SR_OFFSET)
    {
        g_part.seen = g_part.sr & ru::SR_RX_ERRORS;
        return g_part.sr;
    }
    if (reg == ru::DR_OFFSET)
    {
        g_part.sr &= ~(ru::SR_RXNE | g_part.seen);
        g_part.seen = 0;
        return g_part.rdr;
    }
    if (reg == ru::BRR_OFFSET)
    {
        return g_part.brr;
    }
    if (reg == ru::CR1_OFFSET)
    {
        return g_part.cr1;
    }
    ADD_FAILURE() << "a read at offset " << reg;
    return 0u;
}

void mmio_write(uintptr_t addr, uint32_t width, uint32_t value)
{
    EXPECT_EQ(width, 4u);
    uintptr_t const reg = addr - BASE;
    g_part.writes++;
    if (reg == ru::DR_OFFSET)
    {
        g_part.sr &= ~(g_part.seen & ru::SR_PE);
        g_part.seen &= ~ru::SR_PE;
        EXPECT_NE(g_part.sr & ru::SR_TXE, 0u) << "a byte written over one not yet shifted";
        g_part.wire.push_back(static_cast<uint8_t>(value));
        g_part.tx_room--;
        if (g_part.tx_room == 0u)
        {
            g_part.sr &= ~(ru::SR_TXE | ru::SR_TC);
        }
    }
    else if (reg == ru::BRR_OFFSET)
    {
        g_part.brr = value;
    }
    else if (reg == ru::CR1_OFFSET)
    {
        g_part.cr1 = value;
    }
    else if (reg == ru::CR2_OFFSET)
    {
        g_part.cr2 = value;
    }
    else if (reg == ru::CR3_OFFSET)
    {
        g_part.cr3 = value;
    }
    else if (reg == ru::GTPR_OFFSET)
    {
        g_part.gtpr = value;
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
    class UartStm32f4 : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            kickos::test::g_window = {PLACE, BASE, 0x100u, KOS_WINDOW_DEVICE, nullptr};
            g_part = Part{};
            g_part.brr = PCLK1_HZ / 115200u;
        }

        int32_t open(uint32_t baud)
        {
            cfg_.stats = &stats_;
            cfg_.baud = baud;
            return kos_uart_open_window(&uart_, PLACE, nullptr, &cfg_);
        }

        // 8 data bits and even parity, with a byte in DR the receiver tagged.
        void open_with_parity()
        {
            cfg_.parity = KOS_UART_PARITY_EVEN;
            ASSERT_GT(open(115200u), 0);
            g_part.tx_room = 4u;
        }

        void receive(uint8_t byte, uint32_t flags)
        {
            g_part.rdr = byte;
            g_part.sr |= flags;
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
        unsigned char src_[4] = {'a', 'b', 'c', 'd'};
        unsigned char dst_[4] = {};
    };

    struct Stm32f4Bench
    {
        static constexpr kickos::test::uart::Part PART = kickos::test::uart::Part::STM32F4;
        static constexpr uint32_t BAUD = 115200u;
        static constexpr kickos::test::uart::RateEdge EDGES[] = {
            {2133333u, 2000000, 2133334u}, {245u, 245, 244u}, {115200u, 115107, 0u}};

        void receive_noisy(unsigned char byte)
        {
            g_part.rdr = byte;
            g_part.sr |= ru::SR_RXNE | ru::SR_NF;
        }

        void power_on()
        {
            kickos::test::g_window = {PLACE, BASE, 0x100u, KOS_WINDOW_DEVICE, nullptr};
            g_part = Part{};
        }

        int32_t open(struct kos_uart* u, struct kos_uart_config const* cfg)
        {
            return kos_uart_open_window(u, PLACE, nullptr, cfg);
        }

        // No divisor to adopt: refused with the channel already enabled.
        void refuse(struct kos_uart_config* cfg) { cfg->baud = 0u; }

        uint32_t writes() { return g_part.writes; }
    };

    TEST_F(UartStm32f4, an_open_over_a_busy_transmitter_is_refused_with_nothing_written)
    {
        g_part.sr &= ~ru::SR_TC;
        EXPECT_EQ(open(115200u), -KOS_EBUSY);
        EXPECT_EQ(g_part.writes, 0u);
    }

    TEST_F(UartStm32f4, a_rate_at_an_end_of_the_divisor_programs_that_end)
    {
        EXPECT_EQ(open(2133333u), 2000000) << "8 clocks per bit, the fewest";
        EXPECT_EQ(g_part.brr, 0x10u);
        EXPECT_NE(g_part.cr1 & ru::CR1_OVER8, 0u);
        EXPECT_EQ(open(245u), 245);
        EXPECT_EQ(g_part.brr, 65306u);
        EXPECT_EQ(g_part.cr1 & ru::CR1_OVER8, 0u);
        EXPECT_EQ(count(stats_.measured),
                  KOS_UART_STAT_RX_BYTES | KOS_UART_STAT_RX_DROPPED | KOS_UART_STAT_RX_FRAMING
                      | KOS_UART_STAT_RX_PARITY | KOS_UART_STAT_RX_NOISE);
    }

    TEST_F(UartStm32f4, a_rate_past_the_divisor_s_reach_or_with_no_clock_is_refused_unwritten)
    {
        EXPECT_EQ(open(4000000u), -KOS_ENOTSUP) << "4 clocks per bit";
        EXPECT_EQ(open(100u), -KOS_ENOTSUP) << "BRR is 16 bits";
        g_part.clock_hz = 0u;
        EXPECT_EQ(open(115200u), -KOS_ENOTSUP);
        EXPECT_EQ(g_part.writes, 0u);
    }

    // RM0383 Rev 4 sec.19.3.4: at OVER8=1 the fraction is BRR[2:0] and BRR[3] stays clear.
    TEST_F(UartStm32f4, eight_samples_per_bit_are_taken_only_above_a_sixteenth_of_the_clock)
    {
        EXPECT_EQ(open(1032258u), 1000000) << "the last request that rounds to 16 clocks per bit";
        EXPECT_EQ(g_part.brr, 16u);
        EXPECT_EQ(g_part.cr1 & ru::CR1_OVER8, 0u);
        EXPECT_EQ(open(1032259u), 1066666) << "15 clocks per bit: USARTDIV 1 + 7/8";
        EXPECT_EQ(g_part.brr, 0x17u);
        EXPECT_NE(g_part.cr1 & ru::CR1_OVER8, 0u);
        EXPECT_EQ(open(1333333u), 1333333) << "12 clocks per bit: USARTDIV 1 + 4/8";
        EXPECT_EQ(g_part.brr, 0x14u);
        EXPECT_NE(g_part.cr1 & ru::CR1_OVER8, 0u);
        EXPECT_EQ(open(1000000u), 1000000);
        EXPECT_EQ(g_part.brr, 16u);
        EXPECT_EQ(g_part.cr1 & ru::CR1_OVER8, 0u) << "left set by the open before";
    }

    // RM0383 Rev 4 sec.19.3.5 Tables 83 and 84, OVER8 = 1 and ONEBIT = 0: 1.82 % for a 9-bit
    // frame on a fractional divisor, 2 % for an 8-bit one, 2.27 % on USARTDIV 1.

    TEST_F(UartStm32f4, an_adopted_divisor_is_read_with_the_oversampling_it_was_written_for)
    {
        g_part.brr = 0x1B6u;
        EXPECT_EQ(open(0u), 36529) << "16 MHz / 438";
        EXPECT_EQ(g_part.cr1 & ru::CR1_OVER8, 0u);
        g_part.cr1 = ru::CR1_OVER8;
        EXPECT_EQ(open(0u), 72072) << "16 MHz / (27 x 8 + 6)";
        EXPECT_NE(g_part.cr1 & ru::CR1_OVER8, 0u) << "the adopted divisor re-timed";
        EXPECT_EQ(g_part.brr, 0x1B6u);
        g_part.brr = 0x1BEu;
        EXPECT_EQ(open(0u), 72072) << "BRR[3] is not considered";
        g_part.brr = 0x0Fu;
        EXPECT_EQ(open(0u), -KOS_ENOTSUP) << "USARTDIV below 1";
    }

    TEST_F(UartStm32f4, a_noisy_byte_is_delivered_and_counted)
    {
        ASSERT_GT(open(115200u), 0);
        receive(0x41u, ru::SR_RXNE | ru::SR_NF);
        EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u), 1u);
        EXPECT_EQ(dst_[0], 0x41u);
        EXPECT_EQ(count(stats_.rx_noise), 1u);
        EXPECT_EQ(count(stats_.rx_bytes), 1u);
        EXPECT_EQ(g_part.sr & ru::SR_NF, 0u);
        receive(0x42u, ru::SR_RXNE | ru::SR_NF | ru::SR_FE);
        EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u), 0u) << "the framing error still drops it";
        EXPECT_EQ(count(stats_.rx_noise), 2u);
    }

    TEST_F(UartStm32f4, an_open_that_finds_no_divisor_closes_the_channel)
    {
        g_part.brr = 0u;
        EXPECT_EQ(open(0u), -KOS_ENOTSUP);
        EXPECT_EQ(g_part.cr1, 0u) << "a refused open left the channel enabled";
    }

    TEST_F(UartStm32f4, a_write_counts_and_drops_the_byte_whose_parity_error_its_status_read_meets)
    {
        open_with_parity();
        receive(0x41u, ru::SR_RXNE | ru::SR_PE);
        EXPECT_EQ(kos_uart_write(&uart_, src_, 1u), 1u);
        EXPECT_EQ(count(stats_.rx_parity), 1u) << "cleared by the DR write, counted nowhere";
        EXPECT_EQ(g_part.sr & (ru::SR_PE | ru::SR_RXNE), 0u);
        EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u), 0u) << "the byte was delivered as good";
        EXPECT_EQ(count(stats_.rx_bytes), 0u);
        ASSERT_EQ(g_part.wire.size(), 1u);
        EXPECT_EQ(g_part.wire[0], 'a');
    }

    TEST_F(UartStm32f4, a_write_leaves_a_parity_error_whose_byte_has_not_landed)
    {
        open_with_parity();
        g_part.sr |= ru::SR_PE;
        EXPECT_EQ(kos_uart_write(&uart_, src_, 1u), 0u);
        EXPECT_NE(g_part.sr & ru::SR_PE, 0u) << "cleared ahead of RXNE";
        EXPECT_TRUE(g_part.wire.empty());
        EXPECT_NE(g_part.cr1 & ru::CR1_TXEIE, 0u) << "a refused byte arms the source";
        receive(0x41u, ru::SR_RXNE);
        EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u), 0u) << "the byte was delivered as good";
        EXPECT_EQ(count(stats_.rx_parity), 1u);
        EXPECT_EQ(kos_uart_write(&uart_, src_, 1u), 1u);
    }

    TEST_F(UartStm32f4, a_read_leaves_a_parity_error_whose_byte_has_not_landed)
    {
        open_with_parity();
        g_part.sr |= ru::SR_PE;
        EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u), 0u);
        EXPECT_NE(g_part.sr & ru::SR_PE, 0u) << "cleared ahead of RXNE";
        EXPECT_EQ(count(stats_.rx_parity), 0u);
        receive(0x41u, ru::SR_RXNE);
        EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u), 0u) << "the byte was delivered as good";
        EXPECT_EQ(count(stats_.rx_parity), 1u);
        EXPECT_EQ(g_part.sr & (ru::SR_PE | ru::SR_RXNE), 0u);
    }

    TEST_F(UartStm32f4, a_write_leaves_the_other_receive_latches_to_the_read)
    {
        ASSERT_GT(open(115200u), 0);
        g_part.tx_room = 4u;
        receive(0x41u, ru::SR_RXNE | ru::SR_ORE);
        EXPECT_EQ(kos_uart_write(&uart_, src_, 2u), 2u);
        EXPECT_EQ(count(stats_.rx_dropped), 0u);
        EXPECT_NE(g_part.sr & ru::SR_ORE, 0u);
        EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u), 1u) << "DR keeps its byte at an overrun";
        EXPECT_EQ(dst_[0], 0x41u);
        EXPECT_EQ(count(stats_.rx_dropped), 1u);
        EXPECT_EQ(count(stats_.rx_bytes), 1u);
    }

    TEST_F(UartStm32f4, a_read_drops_and_counts_a_byte_with_a_framing_or_parity_error)
    {
        open_with_parity();
        receive(0x41u, ru::SR_RXNE | ru::SR_FE);
        EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u), 0u);
        receive(0x42u, ru::SR_RXNE | ru::SR_PE);
        EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u), 0u);
        receive(0x43u, ru::SR_RXNE);
        EXPECT_EQ(kos_uart_read(&uart_, dst_, 4u), 1u);
        EXPECT_EQ(dst_[0], 0x43u);
        EXPECT_EQ(count(stats_.rx_framing), 1u);
        EXPECT_EQ(count(stats_.rx_parity), 1u);
        EXPECT_EQ(count(stats_.rx_bytes), 1u);
    }

    TEST_F(UartStm32f4, a_place_with_no_device_window_is_refused_before_any_register)
    {
        uint32_t const writes = g_part.writes;
        cfg_.stats = &stats_;
        EXPECT_EQ(kos_uart_open_window(&uart_, PLACE + 1u, nullptr, &cfg_), -KOS_EBADF);
        EXPECT_EQ(g_part.writes, writes);
    }
}

namespace kickos::test::uart
{
    INSTANTIATE_TYPED_TEST_SUITE_P(Stm32f4, UartContract, Stm32f4Bench);
}
