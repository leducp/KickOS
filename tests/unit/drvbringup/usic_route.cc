// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The XMC4800 USIC engines route their events onto the service request their config's line index
// names: the SSC engine (system/driver/xmc4800/xmcssc/spi_usic.cc) its receive events, the UART
// backend (system/driver/xmc4800/uart_usic.cc) its transmit-buffer event. Each opens a host buffer
// as its window, prefilled with a sentinel, over the fakes below. The UART backend's base rules
// ride the same buffer: a refused open leaves base 0, a close zeroes it, and a close the
// platform denies keeps it.

#include <kickos/driver/spi.h>
#include <kickos/driver/uart.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/uart.h>

#include <regs/usic.h>
#include <usic_class.h>

#include <gtest/gtest.h>

#include <stdint.h>
#include <string.h>

namespace ru = kickos::xmc::reg::usic;

namespace
{
    constexpr uint32_t SENTINEL = 0xA5A5A5A5u;
    constexpr uint32_t PERIPH_HZ = 72000000u;

    alignas(512) uint32_t g_window[0x200u / 4u];

    uint32_t word(uintptr_t offset)
    {
        return g_window[offset / 4u];
    }

    void prefill()
    {
        for (uint32_t& w : g_window)
        {
            w = SENTINEL;
        }
    }

    // What the platform does with a privileged register write.
    enum class RegWrite
    {
        STORED,
        REFUSED,
        DISCARDED,
    };

    RegWrite g_reg_write = RegWrite::STORED;
    // Writes stored before g_reg_write applies.
    uint32_t g_stored_first = 0;
}

extern "C"
{
    int kos_notify_bind(kos_cap_t)
    {
        return 0;
    }

    int kos_notify_wait(uint32_t, kos_monotonic_t, uint32_t*)
    {
        return 0;
    }

    int64_t kickos_monotonic_now(void)
    {
        return 0;
    }

    int kos_irq_ack(kos_cap_t)
    {
        return 0;
    }

    uint32_t kos_periph_clock_hz(uintptr_t)
    {
        return PERIPH_HZ;
    }

    int kos_periph_reg_write(uintptr_t base, uintptr_t offset, uint32_t value)
    {
        if (g_stored_first != 0u)
        {
            g_stored_first--;
        }
        else if (g_reg_write == RegWrite::REFUSED)
        {
            return -KOS_EPERM;
        }
        else if (g_reg_write == RegWrite::DISCARDED)
        {
            return 0;
        }
        memcpy(reinterpret_cast<void*>(base + offset), &value, sizeof(value));
        return 0;
    }
}

bool kickos::xmc::driver::usic_tx_ready(uintptr_t)
{
    return true;
}

namespace
{
    int32_t spi_open_on(uint32_t index)
    {
        prefill();
        struct kos_spi_bus_config cfg = {};
        cfg.base = reinterpret_cast<uintptr_t>(g_window);
        cfg.ep = KOS_CAP_NONE;
        cfg.irq = 3;
        cfg.notify = 4;
        cfg.notify_bit = 0u;
        cfg.irq_index = index;
        struct kos_spi_bus bus = {};
        return kos_spi_bus_open(&bus, &cfg);
    }

    struct kos_uart_stats g_stats;

    int32_t uart_open_on(uint16_t index)
    {
        prefill();
        g_window[ru::off::FDR / 4u] = ru::FDR_DM_FRACTIONAL | 0x100u;
        g_window[ru::off::BRG / 4u] = 0u;
        struct kos_uart_config cfg = {};
        cfg.base = reinterpret_cast<uintptr_t>(g_window);
        cfg.stats = &g_stats;
        cfg.baud = 0u;
        cfg.data_bits = 8u;
        cfg.parity = KOS_UART_PARITY_NONE;
        cfg.stop_bits = 1u;
        cfg.line_index = index;
        struct kos_uart dev = {};
        return kos_uart_open(&dev, &cfg);
    }
}

TEST(UsicRoute, the_receive_events_go_to_the_service_request_the_line_index_names)
{
    for (uint32_t index = 0; index <= ru::INPR_SR_LAST; index++)
    {
        EXPECT_EQ(spi_open_on(index), 0) << index;
        EXPECT_EQ(word(ru::off::INPR), (index << ru::INPR_RINP_SHIFT) | (index << ru::INPR_AINP_SHIFT))
            << index;
    }
}

TEST(UsicRoute, a_line_index_past_the_module_s_service_requests_is_refused_before_a_store)
{
    EXPECT_EQ(spi_open_on(ru::INPR_SR_LAST + 1u), -KOS_EINVAL);
    EXPECT_EQ(word(ru::off::KSCFG), SENTINEL);
    EXPECT_EQ(word(ru::off::INPR), SENTINEL);
}

TEST(UsicRoute, the_uart_s_transmit_event_goes_to_the_service_request_the_line_index_names)
{
    for (uint16_t index = 0; index <= ru::INPR_SR_LAST; index++)
    {
        EXPECT_GT(uart_open_on(index), 0) << index;
        EXPECT_EQ(word(ru::off::INPR),
                  (SENTINEL & ~ru::INPR_TBINP_MASK) | (static_cast<uint32_t>(index) << ru::INPR_TBINP_SHIFT))
            << index;
    }
}

TEST(UsicRoute, a_uart_line_index_past_the_module_s_service_requests_is_refused_before_a_store)
{
    EXPECT_EQ(uart_open_on(static_cast<uint16_t>(ru::INPR_SR_LAST + 1u)), -KOS_EINVAL);
    EXPECT_EQ(word(ru::off::INPR), SENTINEL);
    EXPECT_EQ(word(ru::off::CCR), SENTINEL);
}

namespace
{
    constexpr uintptr_t POISON = 0xDEAD0000u;

    class UsicUartBase : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            prefill();
            g_window[ru::off::FDR / 4u] = ru::FDR_DM_FRACTIONAL | 0x100u;
            g_window[ru::off::BRG / 4u] = 0u;
            g_reg_write = RegWrite::STORED;
            cfg_.base = reinterpret_cast<uintptr_t>(g_window);
            cfg_.stats = &g_stats;
            cfg_.data_bits = 8u;
            cfg_.parity = KOS_UART_PARITY_NONE;
            cfg_.stop_bits = 1u;
            uart_.base = POISON;
        }

        void TearDown() override
        {
            g_reg_write = RegWrite::STORED;
            g_stored_first = 0u;
        }

        struct kos_uart_config cfg_ = {};
        struct kos_uart uart_ = {};
    };
}

TEST_F(UsicUartBase, an_open_the_cfg_check_refuses_leaves_base_0)
{
    cfg_.rsv = 1u;
    EXPECT_EQ(kos_uart_open(&uart_, &cfg_), -KOS_EINVAL);
    EXPECT_EQ(uart_.base, 0u);
}

TEST_F(UsicUartBase, an_open_whose_channel_enable_the_platform_refuses_leaves_base_0)
{
    g_reg_write = RegWrite::REFUSED;
    EXPECT_EQ(kos_uart_open(&uart_, &cfg_), -KOS_EPERM);
    EXPECT_EQ(uart_.base, 0u);
}

TEST_F(UsicUartBase, an_open_whose_channel_enable_the_bus_discards_leaves_base_0)
{
    g_reg_write = RegWrite::DISCARDED;
    EXPECT_EQ(kos_uart_open(&uart_, &cfg_), -KOS_EPERM);
    EXPECT_EQ(uart_.base, 0u);
}

TEST_F(UsicUartBase, an_open_that_cannot_report_its_rate_closes_the_channel_and_leaves_base_0)
{
    g_window[ru::off::FDR / 4u] = 0u;
    EXPECT_EQ(kos_uart_open(&uart_, &cfg_), -KOS_ENOTSUP);
    EXPECT_EQ(uart_.base, 0u);
    EXPECT_EQ(word(ru::off::CCR), 0u) << "a refused open left the channel enabled";
}

TEST_F(UsicUartBase, a_refused_open_whose_close_the_platform_denies_still_leaves_base_0)
{
    g_window[ru::off::FDR / 4u] = 0u;
    g_stored_first = 1u;
    g_reg_write = RegWrite::REFUSED;
    EXPECT_EQ(kos_uart_open(&uart_, &cfg_), -KOS_ENOTSUP);
    EXPECT_EQ(uart_.base, 0u);
}

TEST_F(UsicUartBase, a_close_zeroes_the_base_and_a_second_one_touches_nothing)
{
    ASSERT_GT(kos_uart_open(&uart_, &cfg_), 0);
    EXPECT_EQ(kos_uart_close(&uart_), 0);
    EXPECT_EQ(word(ru::off::CCR), 0u);
    EXPECT_EQ(uart_.base, 0u);
    g_window[ru::off::CCR / 4u] = SENTINEL;
    EXPECT_EQ(kos_uart_close(&uart_), 0);
    EXPECT_EQ(word(ru::off::CCR), SENTINEL) << "a store through base 0";
}

TEST_F(UsicUartBase, a_close_the_platform_denies_keeps_the_base_for_a_retry)
{
    ASSERT_GT(kos_uart_open(&uart_, &cfg_), 0);
    uintptr_t const base = uart_.base;
    g_reg_write = RegWrite::REFUSED;
    EXPECT_EQ(kos_uart_close(&uart_), -KOS_EPERM);
    EXPECT_EQ(uart_.base, base);
    g_reg_write = RegWrite::DISCARDED;
    EXPECT_EQ(kos_uart_close(&uart_), -KOS_EPERM);
    EXPECT_EQ(uart_.base, base);
    g_reg_write = RegWrite::STORED;
    EXPECT_EQ(kos_uart_close(&uart_), 0);
    EXPECT_EQ(uart_.base, 0u);
    EXPECT_EQ(word(ru::off::CCR), 0u);
}
