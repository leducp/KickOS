// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The XMC4800 USIC engines route their events onto the service request their config's line index
// names: the SSC engine (system/driver/xmc4800/spi_usic.cc) its receive events, the UART
// backend (system/driver/xmc4800/uart_usic.cc) the event of its transmit FIFO, onto the first one its
// task holds where the config names none. Each opens a host buffer
// as its window, prefilled with a sentinel, over window_fake.h and the fakes below, which hand the
// buffer out at one place and take that place in every peripheral call. The SSC engine's open is
// refused with the handle closed, whichever step refuses it. The UART backend's regs
// rules ride the same buffer: a refused open leaves regs 0, a close zeroes it, and a close the
// platform denies keeps it. Its writes run over a model of the FIFO that drains at any access, and
// leave either nothing behind or an interrupt to come.

#include <kickos/driver/held_line.h>
#include <kickos/driver/spi.h>
#include <kickos/driver/uart.h>
#include <kickos/io/mmio.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/uart.h>

#include <regs/usic.h>

#include "window_fake.h"

#include <uart_contract.h>
#include <usic_class.h>

#include <gtest/gtest.h>

#include <functional>
#include <random>
#include <stdint.h>
#include <string>
#include <string.h>

namespace ru = kickos::xmc::reg::usic;

namespace engine = kickos::uart::engine;

namespace
{
    constexpr uint32_t SENTINEL = 0xA5A5A5A5u;
    constexpr uint32_t PERIPH_HZ = 72000000u;

    // Both channels of a module; the window is g_channel's.
    alignas(1024) uint32_t g_module[0x400u / 4u];
    uint32_t* g_window = g_module;
    constexpr uint32_t WINDOW_BYTES = 0x200u;
    constexpr uint32_t FIFO_WORDS = 32u;
    constexpr uint32_t FIFO_LOW = 8u;

    // A transmit FIFO on the window where `on`. Before each access to it, `gone` says how many of its
    // words have left meanwhile.
    struct Fifo
    {
        bool on = false;
        uint32_t level = 0u;
        uint32_t events = 0u;
        std::string taken;
        std::function<uint32_t()> gone;

        void leave(uint32_t words)
        {
            for (; words != 0u and level != 0u; words--)
            {
                level--;
                if (level + 1u == FIFO_LOW and (g_window[ru::off::TBCTR / 4u] & ru::TBCTR_STBIEN) != 0u)
                {
                    events++;
                }
            }
        }
    };
    Fifo g_fifo;

    constexpr char DEVICE[] = "/raw/usic0/ch1";
    constexpr uint32_t PLACE = 4u;
    constexpr uint32_t NO_PLACE = 0xFFFFFFFFu;

    kickos::test::WindowFake& g_held = kickos::test::g_window;

    uint32_t g_reg_writes = 0;
    uint32_t g_reg_write_place = NO_PLACE;
    uint32_t g_clock_place = NO_PLACE;
    uint32_t g_enable_place = NO_PLACE;
    int g_enable_rc = 0;
    // What the channel's first register held when its module was enabled.
    uint32_t g_kscfg_at_enable = 0;

    uint32_t word(uintptr_t offset)
    {
        return g_window[offset / 4u];
    }

    void prefill()
    {
        for (uint32_t& w : g_module)
        {
            w = SENTINEL;
        }
        g_fifo = {};
        g_held = {PLACE, reinterpret_cast<uintptr_t>(g_window), WINDOW_BYTES, KOS_WINDOW_DEVICE,
                  DEVICE};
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

    // The first line the task holds, and the device it was asked for.
    uint16_t g_first_held = 0;
    char const* g_held_of = nullptr;
}

uint16_t kickos::driver::held_line(char const* device)
{
    g_held_of = device;
    return g_first_held;
}

uint32_t mmio_read(uintptr_t addr, uint32_t width)
{
    EXPECT_EQ(width, 4u);
    kickos::test::uart::block_access();
    if (g_fifo.on)
    {
        g_fifo.leave(g_fifo.gone());
        if (addr == reinterpret_cast<uintptr_t>(g_window) + ru::off::TRBSR)
        {
            return g_fifo.level << ru::TRBSR_TBFLVL_SHIFT;
        }
    }
    return *reinterpret_cast<volatile uint32_t*>(addr);
}

void mmio_write(uintptr_t addr, uint32_t width, uint32_t value)
{
    EXPECT_EQ(width, 4u);
    kickos::test::uart::block_access();
    if (g_fifo.on)
    {
        g_fifo.leave(g_fifo.gone());
        if (addr == reinterpret_cast<uintptr_t>(g_window) + ru::off::IN0)
        {
            ASSERT_LT(g_fifo.level, FIFO_WORDS) << "a store to a full FIFO";
            g_fifo.level++;
            g_fifo.taken += static_cast<char>(value);
            return;
        }
    }
    *reinterpret_cast<volatile uint32_t*>(addr) = value;
}

extern "C"
{
    int kos_notify_wait(kos_cap_t, uint32_t, kos_monotonic_t, uint32_t*)
    {
        return 0;
    }

    int64_t kickos_monotonic_now(void)
    {
        return 0;
    }

    uint32_t kos_periph_clock_hz(uint32_t window)
    {
        g_clock_place = window;
        return PERIPH_HZ;
    }

    int kos_periph_enable(uint32_t window)
    {
        g_enable_place = window;
        g_kscfg_at_enable = word(ru::off::KSCFG);
        if (g_enable_rc != 0)
        {
            return g_enable_rc;
        }
        return kickos::test::uart::block_enable(window);
    }

    int kos_periph_reg_write(uint32_t window, uint32_t offset, uint32_t value)
    {
        g_reg_writes++;
        g_reg_write_place = window;
        if (window != g_held.place)
        {
            return -KOS_EBADF;
        }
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
        memcpy(reinterpret_cast<unsigned char*>(g_window) + offset, &value, sizeof(value));
        return 0;
    }
}

bool kickos::xmc::driver::usic_tx_ready(uintptr_t)
{
    return true;
}

namespace
{
    constexpr struct kos_spi_bus_config SPI_CONFIG = {.event = {0x51, 1u}};

    int32_t spi_open_on(uint16_t index)
    {
        prefill();
        g_first_held = index;
        struct kos_spi_bus bus = {};
        int32_t const rc = kos_spi_bus_open_window(&bus, PLACE, DEVICE, &SPI_CONFIG);
        g_first_held = 0u;
        return rc;
    }

    class UsicSpiPlace : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            prefill();
            g_reg_write = RegWrite::STORED;
            g_stored_first = 0u;
            g_reg_writes = 0u;
            g_reg_write_place = NO_PLACE;
            g_clock_place = NO_PLACE;
            g_enable_place = NO_PLACE;
            g_enable_rc = 0;
            g_kscfg_at_enable = 0u;
            bus_.regs = 0x1234u;
        }

        // A handle an open refused: no device opens against it.
        void expect_closed()
        {
            EXPECT_EQ(bus_.regs, 0u);
            struct kos_spi_device_config dcfg = {};
            struct kos_spi_device d;
            EXPECT_EQ(kos_spi_device_open(&d, &bus_, &dcfg), -KOS_EBADF);
        }

        struct kos_spi_bus bus_ = {};
    };

    struct kos_uart_stats g_stats;

    // 32 words, told as the level leaves 8, its interrupt off.
    uint32_t fifo_setting(uint32_t line, uint32_t first = 0u)
    {
        return (first << ru::FIFO_DPTR_SHIFT) | (5u << ru::FIFO_SIZE_SHIFT) | (FIFO_LOW << ru::FIFO_LIMIT_SHIFT)
               | (line << ru::TBCTR_STBINP_SHIFT);
    }

    int32_t uart_open_on(uint16_t index, char const* device = nullptr)
    {
        prefill();
        g_window[ru::off::FDR / 4u] = ru::FDR_DM_FRACTIONAL | 0x100u;
        g_window[ru::off::BRG / 4u] = 0u;
        struct kos_uart_config cfg = {};
        cfg.stats = &g_stats;
        cfg.baud = 0u;
        cfg.data_bits = 8u;
        cfg.parity = KOS_UART_PARITY_NONE;
        cfg.stop_bits = 1u;
        cfg.line_index = index;
        struct kos_uart dev = {};
        return engine::open_window(&dev, PLACE, device, &cfg);
    }
}

TEST(UsicRoute, the_receive_events_go_to_the_first_line_the_task_holds)
{
    for (uint16_t index = 0; index <= ru::INPR_SR_LAST; index++)
    {
        g_held_of = nullptr;
        EXPECT_EQ(spi_open_on(index), 0) << index;
        EXPECT_STREQ(g_held_of, DEVICE);
        EXPECT_EQ(word(ru::off::INPR), (uint32_t{index} << ru::INPR_RINP_SHIFT) | (uint32_t{index} << ru::INPR_AINP_SHIFT))
            << index;
    }
}

TEST(UsicRoute, an_open_with_no_event_to_wait_for_is_refused_before_a_store)
{
    prefill();
    struct kos_spi_bus bus = {};
    struct kos_spi_bus_config const deaf = {};
    EXPECT_EQ(kos_spi_bus_open_window(&bus, PLACE, DEVICE, &deaf), -KOS_EACCES);
    EXPECT_EQ(word(ru::off::KSCFG), SENTINEL);
    EXPECT_EQ(word(ru::off::INPR), SENTINEL);
}

TEST(UsicRoute, the_uart_s_transmit_event_goes_to_the_service_request_the_line_index_names)
{
    for (uint16_t index = 0; index <= ru::INPR_SR_LAST; index++)
    {
        EXPECT_GT(uart_open_on(index), 0) << index;
        EXPECT_EQ(word(ru::off::TBCTR), fifo_setting(index)) << index;
        EXPECT_EQ(word(ru::off::CCR), ru::CCR_MODE_ASC) << "no interrupt of its own beside the FIFO's";
    }
}

TEST(UsicRoute, the_uart_s_transmit_event_goes_to_the_first_line_the_task_holds_where_none_is_named)
{
    struct Named
    {
        char const* device; // as the open names it
        char const* asked;  // the raw device whose lines it takes
    };
    for (Named const& named : {Named{"/dev/uart4", "/raw/sci12"}, Named{"/raw/usic1/ch0", "/raw/usic1/ch0"}})
    {
        g_first_held = 4u;
        g_held_of = nullptr;
        EXPECT_GT(uart_open_on(0u, named.device), 0);
        EXPECT_STREQ(g_held_of, named.asked);
        EXPECT_EQ(word(ru::off::TBCTR), fifo_setting(4u));
        EXPECT_GT(uart_open_on(2u, named.device), 0);
        EXPECT_EQ(word(ru::off::TBCTR), fifo_setting(2u));
        g_first_held = 0u;
    }
}

TEST(UsicRoute, a_uart_line_index_past_the_module_s_service_requests_is_refused_before_a_store)
{
    EXPECT_EQ(uart_open_on(static_cast<uint16_t>(ru::INPR_SR_LAST + 1u)), -KOS_EINVAL);
    EXPECT_EQ(word(ru::off::TBCTR), SENTINEL);
    EXPECT_EQ(word(ru::off::CCR), SENTINEL);
}

TEST(UsicRoute, the_two_channels_of_a_module_take_a_half_of_its_fifo_each)
{
    g_window = g_module + WINDOW_BYTES / 4u;
    EXPECT_GT(uart_open_on(1u), 0);
    EXPECT_EQ(word(ru::off::TBCTR), fifo_setting(1u, FIFO_WORDS));
    g_window = g_module;
    EXPECT_GT(uart_open_on(1u), 0);
    EXPECT_EQ(word(ru::off::TBCTR), fifo_setting(1u));
}

TEST_F(UsicSpiPlace, the_peripheral_calls_take_the_place_and_an_empty_one_is_ebadf)
{
    constexpr uint32_t OTHER_PLACE = 7u;
    EXPECT_EQ(kos_spi_bus_open_window(&bus_, OTHER_PLACE, DEVICE, &SPI_CONFIG), -KOS_EBADF);
    EXPECT_EQ(bus_.regs, 0u);
    EXPECT_EQ(word(ru::off::KSCFG), SENTINEL);
    EXPECT_EQ(g_reg_writes, 0u);

    g_held.place = OTHER_PLACE;
    ASSERT_EQ(kos_spi_bus_open_window(&bus_, OTHER_PLACE, DEVICE, &SPI_CONFIG), 0);
    EXPECT_EQ(bus_.regs, reinterpret_cast<uintptr_t>(g_window));
    EXPECT_EQ(bus_.window, OTHER_PLACE);
    EXPECT_EQ(word(ru::off::KSCFG), ru::KSCFG_MODEN | ru::KSCFG_BPMODEN);
    EXPECT_EQ(g_reg_writes, 4u) << "CCR off, FDR, BRG and CCR";
    EXPECT_EQ(g_reg_write_place, OTHER_PLACE);

    struct kos_spi_device_config dcfg = {};
    struct kos_spi_device d;
    EXPECT_EQ(kos_spi_device_open(&d, &bus_, &dcfg), 0);
    EXPECT_EQ(g_clock_place, OTHER_PLACE);

    g_reg_write_place = NO_PLACE;
    EXPECT_EQ(kos_spi_bus_close(&bus_), 0);
    EXPECT_EQ(g_reg_write_place, OTHER_PLACE) << "the CCR store of the close";
    EXPECT_EQ(bus_.regs, 0u);
}

TEST_F(UsicSpiPlace, the_module_leaves_reset_before_its_first_register_is_reached)
{
    ASSERT_EQ(kos_spi_bus_open_window(&bus_, PLACE, DEVICE, &SPI_CONFIG), 0);
    EXPECT_EQ(g_enable_place, PLACE);
    EXPECT_EQ(g_kscfg_at_enable, SENTINEL);

    prefill();
    g_enable_rc = -KOS_EBUSY;
    EXPECT_EQ(kos_spi_bus_open_window(&bus_, PLACE, DEVICE, &SPI_CONFIG), -KOS_EBUSY);
    EXPECT_EQ(word(ru::off::KSCFG), SENTINEL);
    expect_closed();
}

TEST_F(UsicSpiPlace, an_open_refused_at_any_store_leaves_the_handle_closed)
{
    for (RegWrite const how : {RegWrite::REFUSED, RegWrite::DISCARDED})
    {
        for (uint32_t stored = 0u; stored < 4u; stored++)
        {
            prefill();
            bus_.regs = 0x1234u;
            g_reg_write = how;
            g_stored_first = stored;
            EXPECT_EQ(kos_spi_bus_open_window(&bus_, PLACE, DEVICE, &SPI_CONFIG), -KOS_EPERM)
                << "after " << stored;
            expect_closed();
        }
    }
}

TEST_F(UsicSpiPlace, a_window_shorter_than_the_registers_the_engine_reaches_is_ebadf)
{
    g_held.size = static_cast<uint32_t>(ru::off::TBUF0);
    EXPECT_EQ(kos_spi_bus_open_window(&bus_, PLACE, DEVICE, &SPI_CONFIG), -KOS_EBADF);
    EXPECT_EQ(word(ru::off::KSCFG), SENTINEL);
    expect_closed();
}

namespace
{
    struct UsicBench
    {
        static constexpr kickos::test::uart::Part PART = kickos::test::uart::Part::USIC;
        static constexpr uint32_t BAUD = 0u;
        static constexpr kickos::test::uart::RateEdge EDGES[] = {
            {18035156u, 18000000, 18035157u}};

        void power_on()
        {
            prefill();
            g_window[ru::off::FDR / 4u] = ru::FDR_DM_FRACTIONAL | 0x100u;
            g_window[ru::off::BRG / 4u] = 0u;
            g_enable_rc = 0;
            g_reg_write = RegWrite::STORED;
            g_stored_first = 0u;
        }

        int32_t open(struct kos_uart* u, struct kos_uart_config const* cfg, char const* device = nullptr)
        {
            return engine::open_window(u, PLACE, device, cfg);
        }

        // A channel enable the bus discards: the last thing an open learns.
        void refuse(struct kos_uart_config*) { g_reg_write = RegWrite::DISCARDED; }

        uint32_t writes() { return g_reg_writes; }
    };

    class UsicUartRegs : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            UsicBench().power_on();
            cfg_.stats = &g_stats;
            cfg_.data_bits = 8u;
            cfg_.parity = KOS_UART_PARITY_NONE;
            cfg_.stop_bits = 1u;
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

TEST_F(UsicUartRegs, an_open_whose_channel_enable_the_platform_refuses_or_the_bus_discards_is_eperm)
{
    g_reg_write = RegWrite::REFUSED;
    EXPECT_EQ(engine::open_window(&uart_, PLACE, nullptr, &cfg_), -KOS_EPERM);
    g_reg_write = RegWrite::DISCARDED;
    EXPECT_EQ(engine::open_window(&uart_, PLACE, nullptr, &cfg_), -KOS_EPERM);
}

TEST_F(UsicUartRegs, a_request_that_rounds_to_the_running_setting_is_served_at_its_rate)
{
    cfg_.baud = 18035156u;
    EXPECT_EQ(engine::open_window(&uart_, PLACE, nullptr, &cfg_), 18000000)
        << "72 MHz x 256 / 1024, nearer than the 257 step's rate";
    cfg_.baud = 17964844u;
    EXPECT_EQ(engine::open_window(&uart_, PLACE, nullptr, &cfg_), 18000000)
        << "nearer than the 255 step's rate";
    EXPECT_EQ(kos_counter_load(&g_stats.measured), 0u) << "a channel that receives nothing";
}

TEST_F(UsicUartRegs, a_request_that_rounds_to_another_setting_is_refused_before_a_store)
{
    cfg_.baud = 18035157u;
    EXPECT_EQ(engine::open_window(&uart_, PLACE, nullptr, &cfg_), -KOS_ENOTSUP);
    cfg_.baud = 17964843u;
    EXPECT_EQ(engine::open_window(&uart_, PLACE, nullptr, &cfg_), -KOS_ENOTSUP);
    cfg_.baud = 0u;
    g_window[ru::off::FDR / 4u] = 0u;
    EXPECT_EQ(engine::open_window(&uart_, PLACE, nullptr, &cfg_), -KOS_ENOTSUP)
        << "a rate it cannot read back";
    EXPECT_EQ(word(ru::off::CCR), SENTINEL);
    EXPECT_EQ(word(ru::off::TBCTR), SENTINEL);
}

TEST_F(UsicUartRegs, a_close_the_platform_denies_keeps_regs_for_a_retry)
{
    ASSERT_GT(engine::open_window(&uart_, PLACE, nullptr, &cfg_), 0);
    uintptr_t const regs = uart_.regs;
    g_reg_write = RegWrite::REFUSED;
    EXPECT_EQ(engine::close(&uart_), -KOS_EPERM);
    EXPECT_EQ(uart_.regs, regs);
    g_reg_write = RegWrite::DISCARDED;
    EXPECT_EQ(engine::close(&uart_), -KOS_EPERM);
    EXPECT_EQ(uart_.regs, regs);
    g_reg_write = RegWrite::STORED;
    EXPECT_EQ(engine::close(&uart_), 0);
    EXPECT_EQ(word(ru::off::CCR), 0u);
}

TEST_F(UsicUartRegs, a_write_that_leaves_bytes_behind_leaves_an_interrupt_to_come)
{
    std::mt19937 rng(48u);
    for (uint32_t run = 0u; run < 20000u; run++)
    {
        UsicBench().power_on();
        ASSERT_GT(engine::open_window(&uart_, PLACE, nullptr, &cfg_), 0);
        g_fifo.on = true;
        g_fifo.level = rng() % (FIFO_WORDS + 1u);
        uint32_t const most = 1u + rng() % 12u;
        g_fifo.gone = [&]
        {
            if (rng() % 3u != 0u)
            {
                return 0u;
            }
            return static_cast<uint32_t>(rng() % most);
        };
        std::string bytes(rng() % 120u, '\0');
        for (char& c : bytes)
        {
            c = static_cast<char>('a' + rng() % 26u);
        }
        int32_t const took = engine::write(&uart_, reinterpret_cast<unsigned char const*>(bytes.data()),
                                           static_cast<uint32_t>(bytes.size()));
        ASSERT_GE(took, 0);
        EXPECT_EQ(g_fifo.taken, bytes.substr(0u, static_cast<size_t>(took))) << run;
        bool const armed = (word(ru::off::TBCTR) & ru::TBCTR_STBIEN) != 0u;
        EXPECT_EQ(armed, static_cast<size_t>(took) != bytes.size()) << run;
        g_fifo.leave(FIFO_WORDS);
        if (armed)
        {
            ASSERT_GE(g_fifo.events, 1u) << run << ": bytes wait and nothing will say that there is room";
        }
        g_fifo.on = false;
    }
}

namespace kickos::test::uart
{
    INSTANTIATE_TYPED_TEST_SUITE_P(Usic, UartContract, UsicBench);
}
