// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The ESP UART family's open and close over a word model of its window, built once per chip.
// On the ESP32-C6 a write of UART_REG_UPDATE reads back 0 once the crossing is done (ESP32-C6
// TRM section 27.5.2.2).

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

namespace
{
    namespace ru = kickos::espuart::reg::uart;

    constexpr uintptr_t BASE = 0x60000000u;
    // The place of the spawn list that holds the window.
    constexpr uint32_t PLACE = 2u;
    constexpr uint32_t CLOCK_HZ = 80000000u;
    constexpr uint32_t WORDS = 64u;

    struct Part
    {
        uint32_t word[WORDS] = {};
        uint32_t writes = 0;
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
    EXPECT_EQ(width, 4u);
    uintptr_t const off = addr - BASE;
    if (off / 4u >= WORDS)
    {
        ADD_FAILURE() << "a read at offset " << off;
        return 0u;
    }
    return reg(off);
}

void mmio_write(uintptr_t addr, uint32_t width, uint32_t value)
{
    EXPECT_EQ(width, 4u);
    uintptr_t const off = addr - BASE;
    g_part.writes++;
    if (off / 4u >= WORDS)
    {
        ADD_FAILURE() << "a write at offset " << off;
        return;
    }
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
    uint32_t kos_periph_clock_hz(uint32_t place)
    {
        EXPECT_EQ(place, PLACE) << "the rate is asked of the place, never of an address";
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
#if not KICKOS_TEST_ESP_C6
        reg(ru::OFF_CONF0) = ru::CONF0_8N1;
#endif
    }

    struct EspBench
    {
        static constexpr uint32_t BAUD = 0u;

        void power_on() { part_power_on(); }

        int32_t open(struct kos_uart* u, struct kos_uart_config const* cfg)
        {
            return kos_uart_open_window(u, PLACE, nullptr, cfg);
        }

        // No divisor in place: the last thing an open reads.
        void refuse(struct kos_uart_config*) { reg(ru::OFF_CLKDIV) = 0u; }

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
            return kos_uart_open_window(&uart_, PLACE, nullptr, &cfg_);
        }

        struct kos_uart_stats stats_ = {};
        struct kos_uart uart_ = {};
        struct kos_uart_config cfg_ = {.stats = nullptr,
                                       .baud = 0u,
                                       .data_bits = 8u,
                                       .parity = KOS_UART_PARITY_NONE,
                                       .stop_bits = 1u,
                                       .rsv = 0u,
                                       .line_index = 0u};
    };

    TEST_F(EspUartOpen, an_open_that_cannot_report_its_rate_leaves_no_source_armed)
    {
        reg(ru::OFF_CLKDIV) = 0u;
        EXPECT_EQ(open(0u), -KOS_ENOTSUP);
        EXPECT_EQ(reg(ru::OFF_INT_ENA), 0u);
    }

    TEST_F(EspUartOpen, an_open_arms_its_receive_sources_and_a_close_disarms_them)
    {
        ASSERT_GT(open(0u), 0);
        EXPECT_EQ(uart_.regs, BASE);
        EXPECT_NE(reg(ru::OFF_INT_ENA), 0u);
        EXPECT_EQ(kos_uart_close(&uart_), 0);
        EXPECT_EQ(reg(ru::OFF_INT_ENA), 0u);
    }

#if KICKOS_TEST_ESP_C6
    TEST_F(EspUartOpen, an_open_over_a_busy_transmitter_or_crossing_is_refused)
    {
        reg(ru::OFF_STATUS) = 1u << ru::TXFIFO_CNT_S;
        EXPECT_EQ(open(115200u), -KOS_EBUSY);
        EXPECT_EQ(g_part.writes, 0u) << "a write ahead of the drain wait";
        reg(ru::OFF_STATUS) = 0u;
        reg(ru::OFF_REG_UPDATE) = ru::REG_UPDATE_BIT;
        EXPECT_EQ(open(115200u), -KOS_EBUSY);
        EXPECT_EQ(g_part.writes, 0u) << "a write ahead of the crossing wait";
        reg(ru::OFF_REG_UPDATE) = 0u;
        g_part.update_sticks = true;
        EXPECT_EQ(open(115200u), -KOS_EBUSY) << "its own crossing never finishes";
    }

    TEST_F(EspUartOpen, an_open_with_no_clock_or_at_a_rate_past_the_divider_is_refused)
    {
        EXPECT_EQ(open(1u), -KOS_ENOTSUP);
        g_part.clock_hz = 0u;
        EXPECT_EQ(open(115200u), -KOS_ENOTSUP);
    }
#endif

    TEST_F(EspUartOpen, a_place_with_no_device_window_is_refused_before_any_register)
    {
        uint32_t const writes = g_part.writes;
        cfg_.stats = &stats_;
        EXPECT_EQ(kos_uart_open_window(&uart_, PLACE + 1u, nullptr, &cfg_), -KOS_EBADF);
        EXPECT_EQ(g_part.writes, writes);
    }
}

namespace kickos::test::uart
{
    INSTANTIATE_TYPED_TEST_SUITE_P(Esp, UartContract, EspBench);
}
