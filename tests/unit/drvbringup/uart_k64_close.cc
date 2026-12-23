// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The K64F UART backend's close, open and receive errors (system/driver/mk64f/uart_k64.cc) over a
// host buffer for its window. Close: the channel and its error interrupt are stopped before the
// slot is re-protected, regs is cleared, a second close touches neither the channel nor the
// seam, and a close the platform denies keeps regs. Open: every refusal leaves the slot as it
// found it, shut, whether it comes before the enable or after it, and an accepted open arms the
// overrun interrupt. The open reaches its registers where window_fake.h answers for its place,
// names the place to the peripheral calls, and refuses a place that holds no window. Read: an
// overrun is cleared, counted, and costs no byte the hardware kept.
// S1's receive flags clear only on a read of S1 followed by a read of D (K64 RM 52.3.5).

#include <kickos/driver/uart.h>
#include <kickos/io/mmio.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include "window_fake.h"

#include <gtest/gtest.h>

#include <stdint.h>
#include <string.h>

namespace
{
    constexpr uintptr_t C2 = 0x03u;
    constexpr uint8_t C2_RUNNING = 0x2Cu; // TE | RE | RIE
    constexpr uintptr_t C3 = 0x06u;
    constexpr uint8_t C3_ORIE = 0x08u;
    constexpr uintptr_t D = 0x07u;
    constexpr uintptr_t CFIFO = 0x11u;
    constexpr uint8_t CFIFO_RXFLUSH = 0x40u;

    alignas(32) uint8_t g_window[0x20u];

    constexpr uintptr_t S1 = 0x04u;
    constexpr uint8_t S1_IDLE = 0xC0u; // TDRE | TC
    constexpr uint8_t S1_RDRF = 0x20u;
    constexpr uint8_t S1_OR = 0x08u;
    constexpr uint8_t S1_FE = 0x02u;
    constexpr uint8_t S1_RX_FLAGS = 0x2Fu; // RDRF | OR | NF | FE | PF

    // The S1 flags a read of D clears: those set at the last S1 read.
    uint8_t g_s1_seen = 0;

    constexpr uint32_t PLACE = 3u;
    constexpr uint32_t EMPTY_PLACE = 4u;
    constexpr uint32_t NO_PLACE = 0xFFFFFFFFu;

    uint32_t g_enables = 0;
    uint32_t g_enabled_place = NO_PLACE;
    int g_disable_rc = 0;
    uint32_t g_clock_hz = 0;
    uint32_t g_clock_place = NO_PLACE;
    uint32_t g_disables = 0;
    uint32_t g_disabled_place = NO_PLACE;
    uint8_t g_c2_at_disable = 0;
    uint8_t g_c3_at_disable = 0;
    // Register accesses outside the window, which the model answers without performing.
    uint32_t g_strays = 0;
    uint32_t g_accesses = 0;

    uintptr_t window()
    {
        return reinterpret_cast<uintptr_t>(g_window);
    }

    bool in_window(uintptr_t addr)
    {
        return addr >= window() and addr < window() + sizeof(g_window);
    }

    class UartK64Close : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            memset(g_window, 0, sizeof(g_window));
            g_s1_seen = 0;
            g_window[C2] = C2_RUNNING;
            g_window[C3] = C3_ORIE;
            g_disables = 0;
            g_disabled_place = NO_PLACE;
            g_enabled_place = NO_PLACE;
            g_clock_place = NO_PLACE;
            g_strays = 0;
            g_accesses = 0;
            g_c2_at_disable = 0xFFu;
            g_c3_at_disable = 0xFFu;
            g_enables = 0;
            g_disable_rc = 0;
            g_clock_hz = 60000000u;
            kickos::test::g_window = {PLACE, window(), sizeof(g_window), KOS_WINDOW_DEVICE, nullptr};
            memset(&uart_, 0, sizeof(uart_));
            uart_.regs = window();
            uart_.window = PLACE;
        }

        struct kos_uart uart_;
    };
}

namespace kickos::testfix::mmio8
{
    uint8_t read(uintptr_t addr)
    {
        g_accesses++;
        if (not in_window(addr))
        {
            g_strays++;
            return 0u;
        }
        uint8_t const v = *reinterpret_cast<volatile uint8_t*>(addr);
        if (addr == window() + S1)
        {
            g_s1_seen = static_cast<uint8_t>(v & S1_RX_FLAGS);
        }
        if (addr == window() + D)
        {
            g_window[S1] = static_cast<uint8_t>(g_window[S1] & ~g_s1_seen);
            g_s1_seen = 0;
        }
        return v;
    }

    void write(uintptr_t addr, uint8_t value)
    {
        g_accesses++;
        if (not in_window(addr))
        {
            g_strays++;
            return;
        }
        *reinterpret_cast<volatile uint8_t*>(addr) = value;
    }
}

extern "C"
{
    int kos_periph_enable(uint32_t place)
    {
        g_enables++;
        g_enabled_place = place;
        return 0;
    }

    int kos_periph_disable(uint32_t place)
    {
        g_disables++;
        g_disabled_place = place;
        g_c2_at_disable = g_window[C2];
        g_c3_at_disable = g_window[C3];
        return g_disable_rc;
    }

    uint32_t kos_periph_clock_hz(uint32_t place)
    {
        g_clock_place = place;
        return g_clock_hz;
    }
}

TEST_F(UartK64Close, the_channel_stops_before_the_slot_shuts)
{
    EXPECT_EQ(kos_uart_close(&uart_), 0);
    EXPECT_EQ(g_disables, 1u);
    EXPECT_EQ(g_disabled_place, PLACE) << "the disable names the place, never an address";
    EXPECT_EQ(g_c2_at_disable, 0u) << "transmit and receive were off when the slot shut";
    EXPECT_EQ(g_c3_at_disable & C3_ORIE, 0u) << "the overrun interrupt was off when the slot shut";
    EXPECT_EQ(uart_.regs, 0u) << "the closed channel keeps no regs";
}

TEST_F(UartK64Close, a_close_the_platform_denies_keeps_regs_for_a_retry)
{
    g_disable_rc = -KOS_EPERM;
    EXPECT_EQ(kos_uart_close(&uart_), -KOS_EPERM);
    EXPECT_EQ(uart_.regs, window()) << "regs 0 turns the retry into a no-op, the slot left open";
    g_disable_rc = 0;
    EXPECT_EQ(kos_uart_close(&uart_), 0);
    EXPECT_EQ(g_disables, 2u);
    EXPECT_EQ(uart_.regs, 0u);
}

TEST_F(UartK64Close, a_second_close_touches_nothing)
{
    ASSERT_EQ(kos_uart_close(&uart_), 0);
    g_window[C2] = C2_RUNNING;
    EXPECT_EQ(kos_uart_close(&uart_), 0);
    EXPECT_EQ(g_disables, 1u) << "no second disable";
    EXPECT_EQ(g_window[C2], C2_RUNNING) << "and no store into a slot that now faults";
}

namespace
{
    class UartK64Open : public UartK64Close
    {
      protected:
        int32_t open(uint32_t baud)
        {
            return open_at(PLACE, baud);
        }

        int32_t open_at(uint32_t place, uint32_t baud)
        {
            struct kos_uart_config cfg = {};
            cfg.stats = &stats_;
            cfg.baud = baud;
            cfg.data_bits = 8u;
            cfg.parity = KOS_UART_PARITY_NONE;
            cfg.stop_bits = 1u;
            memset(&uart_, 0, sizeof(uart_));
            return kos_uart_open_window(&uart_, place, nullptr, &cfg);
        }

        // The slot is shut exactly when every enable it took was undone.
        void expect_slot_shut()
        {
            EXPECT_EQ(g_disables, g_enables) << "a refused open left the slot open";
            EXPECT_EQ(uart_.regs, 0u) << "a refused open keeps no regs";
        }

        static uint32_t clk_over_16_plus_one()
        {
            return g_clock_hz / 16u + 1u;
        }

        struct kos_uart_stats stats_ = {};
    };
}

TEST_F(UartK64Open, a_channel_that_never_drains_is_refused_with_its_slot_shut)
{
    g_window[S1] = 0u;
    EXPECT_EQ(open(115200u), -KOS_EBUSY);
    expect_slot_shut();
    EXPECT_EQ(g_window[C2], C2_RUNNING) << "the channel is left as it was found";
}

TEST_F(UartK64Open, an_unknown_clock_is_refused_with_its_slot_shut)
{
    g_window[S1] = S1_IDLE;
    g_clock_hz = 0u;
    EXPECT_EQ(open(115200u), -KOS_ENOTSUP);
    expect_slot_shut();
}

TEST_F(UartK64Open, a_rate_the_divisor_cannot_reach_is_refused_with_its_slot_shut)
{
    g_window[S1] = S1_IDLE;
    EXPECT_EQ(open(1u), -KOS_ENOTSUP) << "60 MHz / (16 x 1) is past SBR's 13 bits";
    expect_slot_shut();
}

TEST_F(UartK64Open, a_rate_whose_divisor_wraps_to_zero_is_refused_with_its_slot_shut)
{
    g_window[S1] = S1_IDLE;
    EXPECT_EQ(open(0x10000000u), -KOS_ENOTSUP) << "16 x 2^28 is 0 in 32 bits";
    expect_slot_shut();
    EXPECT_EQ(open(clk_over_16_plus_one()), -KOS_ENOTSUP) << "past clk / 16 SBR is 0";
    expect_slot_shut();
}

TEST_F(UartK64Open, an_accepted_open_keeps_its_slot_open)
{
    g_window[S1] = S1_IDLE;
    EXPECT_GT(open(115200u), 0);
    EXPECT_EQ(g_enables, 1u);
    EXPECT_EQ(g_disables, 0u);
    EXPECT_EQ(uart_.regs, window());
    EXPECT_NE(g_window[C3] & C3_ORIE, 0u)
        << "an overrun left with RDRF clear raises nothing but the error vector";
}

TEST_F(UartK64Open, an_open_the_cfg_check_refuses_leaves_regs_0_and_the_slot_untouched)
{
    struct kos_uart_config cfg = {};
    cfg.stats = &stats_;
    cfg.rsv = 1u;
    ASSERT_NE(uart_.regs, 0u);
    EXPECT_EQ(kos_uart_open_window(&uart_, PLACE, nullptr, &cfg), -KOS_EINVAL);
    EXPECT_EQ(uart_.regs, 0u);
    EXPECT_EQ(g_enables, 0u);
}

TEST_F(UartK64Open, a_refused_open_whose_close_the_platform_denies_still_leaves_regs_0)
{
    g_window[S1] = S1_IDLE;
    g_disable_rc = -KOS_EPERM;
    EXPECT_EQ(open(0u), -KOS_ENOTSUP) << "the window holds no divisor";
    EXPECT_EQ(uart_.regs, 0u);
}

TEST_F(UartK64Open, the_peripheral_calls_take_the_place_and_an_empty_one_is_ebadf)
{
    g_window[S1] = S1_IDLE;
    g_window[C2] = 0u;
    EXPECT_EQ(open_at(EMPTY_PLACE, 115200u), -KOS_EBADF);
    EXPECT_EQ(uart_.regs, 0u);
    EXPECT_EQ(g_enables, 0u) << "no block is enabled for a place that holds none";
    EXPECT_EQ(g_clock_place, NO_PLACE);
    EXPECT_EQ(g_accesses, 0u) << "a register access with no window to reach it through";

    ASSERT_GT(open(115200u), 0);
    EXPECT_EQ(uart_.regs, window());
    EXPECT_EQ(uart_.window, PLACE);
    EXPECT_EQ(g_strays, 0u) << "a register access outside the window the place holds";
    EXPECT_EQ(g_window[C2], C2_RUNNING) << "the channel went live through that address";
    EXPECT_EQ(g_enabled_place, PLACE);
    EXPECT_EQ(g_clock_place, PLACE);

    g_clock_place = NO_PLACE;
    ASSERT_GT(open(0u), 0) << "the divisor in place is adopted";
    EXPECT_EQ(g_clock_place, PLACE) << "an open that programs no rate still reads one back";
    EXPECT_EQ(kos_uart_close(&uart_), 0);
    EXPECT_EQ(g_disabled_place, PLACE);
}

namespace
{
    class UartK64Read : public UartK64Close
    {
      protected:
        void SetUp() override
        {
            UartK64Close::SetUp();
            uart_.stats = &stats_;
        }

        struct kos_uart_stats stats_ = {};
    };
}

TEST_F(UartK64Read, an_overrun_with_the_buffer_empty_is_cleared_and_counted)
{
    g_window[S1] = S1_OR;
    unsigned char b = 0u;
    EXPECT_EQ(kos_uart_read(&uart_, &b, 1u), 0u);
    EXPECT_EQ(kos_counter_load(&stats_.rx_dropped), 1u);
    EXPECT_EQ(g_window[CFIFO], CFIFO_RXFLUSH) << "the empty D read misaligns the FIFO pointers";
    EXPECT_EQ(g_window[S1] & S1_OR, 0u) << "OR left set stops reception for good";
}

TEST_F(UartK64Read, an_overrun_keeps_the_byte_already_received)
{
    g_window[S1] = static_cast<uint8_t>(S1_OR | S1_RDRF);
    g_window[D] = 'k';
    unsigned char b = 0u;
    EXPECT_EQ(kos_uart_read(&uart_, &b, 1u), 1u) << "OR loses the overflowing word, not D";
    EXPECT_EQ(b, 'k');
    EXPECT_EQ(kos_counter_load(&stats_.rx_dropped), 1u);
    EXPECT_EQ(kos_counter_load(&stats_.rx_bytes), 1u);
    EXPECT_EQ(g_window[CFIFO], 0u) << "a read of a full D misaligns nothing";
    EXPECT_EQ(g_window[S1] & (S1_OR | S1_RDRF), 0u);
}

TEST_F(UartK64Read, a_framing_error_drops_its_byte)
{
    g_window[S1] = static_cast<uint8_t>(S1_FE | S1_RDRF);
    g_window[D] = 'k';
    unsigned char b = 0u;
    EXPECT_EQ(kos_uart_read(&uart_, &b, 1u), 0u);
    EXPECT_EQ(kos_counter_load(&stats_.rx_framing), 1u);
    EXPECT_EQ(kos_counter_load(&stats_.rx_bytes), 0u);
    EXPECT_EQ(g_window[S1] & S1_FE, 0u) << "FE left set inhibits reception";
}
