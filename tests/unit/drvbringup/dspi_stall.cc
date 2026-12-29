// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The K64F DSPI engine (system/driver/mk64f/k64dspi/spi_dspi.cc) over host buffers for DSPI0's
// window and the GPIO ports. The RX fill level is this file's dspi_rx_count, so a case decides
// on which read a received frame arrives: never, and the transfer must end -KOS_EIO with the
// module halted, its FIFOs flushed and the chip select released, and must not spin; or only past
// KICKOS_POLL_SPIN_MAX reads at a slow divider pair, and the transfer must still complete. Close
// must re-protect the block after its last register store, and a refused open leaves no regs. The
// engine reaches its window through the place window_fake.h answers for, and hands that place
// to every peripheral call.
//
// What this cannot witness: the bound's margin over a real frame on silicon (frdmk64f's bench).

#include <kickos/driver/spi.h>
#include <kickos/poll_bound.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <dspi_class.h>

#include "window_fake.h"

#include <gtest/gtest.h>

#include <chrono>
#include <future>
#include <thread>
#include <vector>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace mmap_k64 = kickos::mk64f::mmap;

namespace
{
    constexpr uintptr_t MCR = 0x00u;
    constexpr uintptr_t PSOR = 0x04u;
    constexpr uintptr_t PCOR = 0x08u;
    constexpr uintptr_t PDDR = 0x14u;
    constexpr uint32_t CS_BIT = 1u << 4; // PTC4

    constexpr uint32_t MCR_MSTR = 1u << 31;
    constexpr uint32_t MCR_CLR_TXF = 1u << 11;
    constexpr uint32_t MCR_CLR_RXF = 1u << 10;
    constexpr uint32_t MCR_HALT = 1u << 0;
    constexpr uint32_t MCR_HALTED = MCR_MSTR | MCR_CLR_TXF | MCR_CLR_RXF | MCR_HALT;

    // 60 MHz / (2 * 32768), the fastest pair at or below 1 kHz: 524288 bus clocks a frame.
    constexpr uint32_t SLOW_HZ = 1000u;
    constexpr int32_t SLOW_RATE = 915;

    constexpr char BUS[] = "/dev/spi0";
    constexpr char DEVICE[] = "/raw/dspi0";
    constexpr uint32_t PLACE = 2u;
    constexpr uint32_t NO_PLACE = 0xFFFFFFFFu;
    constexpr kos_pin_t NO_PIN = 0xFFFFu;

    // Where a case moves the window to.
    alignas(64) uint32_t g_other_window[0x100u / 4u];

    kickos::test::WindowFake& g_held = kickos::test::g_window;

    uint32_t g_enables = 0;
    uint32_t g_enabled_place = NO_PLACE;
    int g_enable_rc = 0;
    uint32_t g_disables = 0;
    uint32_t g_disabled_place = NO_PLACE;
    uint32_t g_clock_place = NO_PLACE;
    int g_disable_rc = 0;
    uint32_t g_mcr_at_disable = 0;
    uint32_t g_psor_at_disable = 0;

    // The read on which one received frame shows; 0 never.
    uint32_t g_rx_reads = 0;
    uint32_t g_rx_on_read = 0;
    // The register block the last fill-level read named.
    uintptr_t g_rx_regs = 0;
    uint32_t g_clock_hz = 60000000u;
    int64_t g_now = 0;
    int64_t g_clock_step = 0;

    // A pin muxed, and what the chip selects' port and the block had been given by then.
    struct Muxed
    {
        kos_pin_t pin;
        uint32_t word;
        uint32_t outputs;
        uint32_t enables;
    };
    std::vector<Muxed> g_muxed;
    kos_pin_t g_refused_pin = NO_PIN;
    uint32_t g_outputs_at_enable = 0;

    uintptr_t gpioc()
    {
        return mmap_k64::GPIOA_BASE + 2u * mmap_k64::GPIO_STRIDE;
    }

    volatile uint32_t& reg(uintptr_t addr)
    {
        return *reinterpret_cast<volatile uint32_t*>(addr);
    }

    // The pre-fix pump never returns here, so the arm ends the process rather than hang ctest.
    int32_t transfer_or_die(struct kos_spi_device* d, unsigned char* buf, uint32_t len,
                            int64_t ms = KOS_SPI_DEADLINE_MAX_MS)
    {
        struct kos_bus_seg seg = {static_cast<uint16_t>(len), 0u, 0u};
        std::packaged_task<int32_t()> job([d, &seg, buf, len, ms]() {
            return kos_spi_transfer(d, &seg, 1u, buf, len, kos_after(kos_monotonic_now(), kos_ms(ms)));
        });
        std::future<int32_t> done = job.get_future();
        std::thread runner(std::move(job));
        if (done.wait_for(std::chrono::seconds(60)) != std::future_status::ready)
        {
            fprintf(stderr, "kos_spi_transfer never returned\n");
            fflush(stderr);
            _Exit(1);
        }
        runner.join();
        return done.get();
    }

    struct kos_spi_bus_config bus_config()
    {
        struct kos_spi_bus_config cfg = {};
        cfg.irq = KOS_CAP_NONE;
        cfg.notify = KOS_CAP_NONE;
        return cfg;
    }

    int32_t open_device(struct kos_spi_device* d, struct kos_spi_bus* b, uint32_t hz)
    {
        struct kos_spi_device_config dcfg = {};
        dcfg.hz = hz;
        dcfg.word_bits = 8u;
        dcfg.cs = 0u;
        return kos_spi_device_open(d, b, &dcfg);
    }

    class DspiStall : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            memset(mmap_k64::g_dspi0_window, 0, sizeof(mmap_k64::g_dspi0_window));
            memset(mmap_k64::g_gpio_ports, 0, sizeof(mmap_k64::g_gpio_ports));
            memset(g_other_window, 0, sizeof(g_other_window));
            g_held = {PLACE, mmap_k64::DSPI0_BASE, sizeof(mmap_k64::g_dspi0_window),
                      KOS_WINDOW_DEVICE, DEVICE};
            kickos::test::g_second = {};
            kickos::test::g_added = {{0u, mmap_k64::GPIOA_BASE + mmap_k64::GPIO_STRIDE, mmap_k64::GPIO_STRIDE},
                                     {1u, gpioc(), mmap_k64::GPIO_STRIDE}};
            g_enables = 0;
            g_enabled_place = NO_PLACE;
            g_enable_rc = 0;
            g_disables = 0;
            g_disabled_place = NO_PLACE;
            g_clock_place = NO_PLACE;
            g_disable_rc = 0;
            g_mcr_at_disable = 0;
            g_psor_at_disable = 0;
            g_rx_reads = 0;
            g_rx_on_read = 0;
            g_rx_regs = 0;
            g_clock_hz = 60000000u;
            g_now = 1000000;
            g_clock_step = 0;
            g_muxed.clear();
            g_refused_pin = NO_PIN;
            g_outputs_at_enable = 0;

            struct kos_spi_bus_config const cfg = bus_config();
            ASSERT_EQ(kos_spi_bus_open(&bus_, BUS, &cfg), 0);
            ASSERT_GT(open_device(&dev_, &bus_, 1000000u), 0);
        }

        struct kos_spi_bus bus_;
        struct kos_spi_device dev_;
    };
}

uint32_t kickos::mk64f::driver::dspi_rx_count(uintptr_t regs)
{
    g_rx_regs = regs;
    g_rx_reads++;
    if (g_rx_on_read != 0u and g_rx_reads == g_rx_on_read)
    {
        return 1u;
    }
    return 0u;
}

extern "C"
{
    int kos_periph_enable(uint32_t window)
    {
        g_enables++;
        g_enabled_place = window;
        g_outputs_at_enable = reg(gpioc() + PDDR);
        return g_enable_rc;
    }

    int kos_periph_disable(uint32_t window)
    {
        g_disables++;
        g_disabled_place = window;
        g_mcr_at_disable = reg(g_held.base + MCR);
        g_psor_at_disable = reg(gpioc() + PSOR);
        return g_disable_rc;
    }

    // Moves by g_clock_step at each read, so that a poll takes no time unless a case says so.
    int64_t kickos_monotonic_now(void)
    {
        g_now += g_clock_step;
        return g_now;
    }

    uint32_t kos_periph_clock_hz(uint32_t window)
    {
        g_clock_place = window;
        return g_clock_hz;
    }

    // No chip select has an interrupt line.
    int kos_pin_trigger_set(kos_pin_t, uint32_t)
    {
        return -KOS_ENXIO;
    }

    int kos_watch(enum kos_watch_kind, uint32_t, uintptr_t, kos_cap_t, kos_cap_t*)
    {
        ADD_FAILURE() << "a chip select is not watched";
        return -KOS_EINVAL;
    }

    int kos_irq_ack(kos_cap_t)
    {
        ADD_FAILURE() << "a chip select is not watched";
        return -KOS_EINVAL;
    }

    int kos_pinmux_set(kos_pin_t pin, uint32_t word)
    {
        g_muxed.push_back({pin, word, reg(gpioc() + PDDR), g_enables});
        if (pin == g_refused_pin)
        {
            return -KOS_EACCES;
        }
        return 0;
    }
}

TEST_F(DspiStall, a_frame_that_never_completes_ends_the_transfer_with_eio)
{
    reg(gpioc() + PSOR) = 0u;
    unsigned char buf[7] = {1u, 2u, 3u, 4u, 5u, 6u, 7u};

    EXPECT_EQ(transfer_or_die(&dev_, buf, sizeof(buf)), -KOS_EIO);

    EXPECT_EQ(reg(mmap_k64::DSPI0_BASE + MCR), MCR_HALTED)
        << "the module is left halted with both FIFOs flushed";
    EXPECT_EQ(reg(gpioc() + PCOR), CS_BIT) << "the chip select was asserted";
    EXPECT_EQ(reg(gpioc() + PSOR), CS_BIT) << "and is released before the error returns";
}

// Each read of the clock moves it by 1 ms, and no frame ever completes.
TEST_F(DspiStall, a_deadline_inside_a_transfer_halts_the_module_and_releases_the_chip_select)
{
    g_clock_step = 1000000;
    reg(gpioc() + PSOR) = 0u;
    unsigned char buf[7] = {1u, 2u, 3u, 4u, 5u, 6u, 7u};
    EXPECT_EQ(transfer_or_die(&dev_, buf, sizeof(buf), 10), -KOS_ETIMEDOUT);
    EXPECT_LT(g_rx_reads, 5000u) << "long before the stall bound";
    EXPECT_EQ(reg(mmap_k64::DSPI0_BASE + MCR), MCR_HALTED);
    EXPECT_EQ(reg(gpioc() + PSOR), CS_BIT);
}

TEST_F(DspiStall, a_transaction_holds_the_chip_select_across_transfers)
{
    unsigned char buf[1] = {0x5Au};
    reg(gpioc() + PSOR) = 0u;
    reg(gpioc() + PCOR) = 0u;
    ASSERT_EQ(kos_spi_begin(&dev_, kos_after(kos_monotonic_now(), kos_ms(100))), 0);
    EXPECT_EQ(reg(gpioc() + PCOR), CS_BIT) << "asserted by the begin";
    for (int round = 0; round < 2; round++)
    {
        reg(gpioc() + PCOR) = 0u;
        reg(mmap_k64::DSPI0_BASE + MCR) = 0u;
        g_rx_reads = 0u;
        g_rx_on_read = 2u;
        ASSERT_EQ(transfer_or_die(&dev_, buf, sizeof(buf)), 1);
        EXPECT_EQ(reg(gpioc() + PCOR), 0u);
        EXPECT_EQ(reg(gpioc() + PSOR), 0u) << "a transfer inside moves no chip select, round " << round;
        EXPECT_EQ(reg(mmap_k64::DSPI0_BASE + MCR), 0u) << "and leaves the setting alone";
    }
    EXPECT_EQ(kos_spi_end(&dev_), 0);
    EXPECT_EQ(reg(gpioc() + PSOR), CS_BIT);
}

// One frame at this pair is more bus clocks than KICKOS_POLL_SPIN_MAX, and a poll costs at least
// one, so a frame arriving past that many idle polls is a healthy frame.
TEST_F(DspiStall, a_slow_frame_past_the_poll_bound_still_completes)
{
    struct kos_spi_device slow;
    ASSERT_EQ(open_device(&slow, &bus_, SLOW_HZ), SLOW_RATE);
    g_rx_on_read = KICKOS_POLL_SPIN_MAX + 1000u;
    unsigned char buf[1] = {0x5Au};

    EXPECT_EQ(transfer_or_die(&slow, buf, sizeof(buf)), 1);
    EXPECT_EQ(g_rx_reads, g_rx_on_read);
}

// The CTAR delays at their longest, 7 x 65536 bus clocks each, outweigh KICKOS_POLL_SPIN_MAX
// together at the fastest rate, so the bound must count them. The engine programs none of its
// own, so the device's folded CTAR word, prog[0], is set here.
TEST_F(DspiStall, a_frame_at_the_longest_delays_past_the_poll_bound_still_completes)
{
    constexpr uint32_t ALL_DELAYS_LONGEST = (3u << 22) | (3u << 20) | (3u << 18) | (0xFu << 12)
                                            | (0xFu << 8) | (0xFu << 4);
    dev_.prog[0] |= ALL_DELAYS_LONGEST;
    g_rx_on_read = KICKOS_POLL_SPIN_MAX + 100000u;
    unsigned char buf[1] = {0xA5u};

    EXPECT_EQ(transfer_or_die(&dev_, buf, sizeof(buf)), 1);
    EXPECT_EQ(g_rx_reads, g_rx_on_read);
}

TEST_F(DspiStall, close_disables_the_block_after_its_last_access)
{
    reg(gpioc() + PSOR) = 0u;
    EXPECT_EQ(kos_spi_bus_close(&bus_), 0);
    EXPECT_EQ(g_disables, 1u);
    EXPECT_EQ(g_disabled_place, PLACE);
    EXPECT_EQ(g_mcr_at_disable, MCR_HALTED) << "the module was halted before the slot shut";
    EXPECT_EQ(g_psor_at_disable, CS_BIT) << "and the chip select released";

    EXPECT_EQ(kos_spi_bus_close(&bus_), 0) << "a second close is a no-op";
    EXPECT_EQ(g_disables, 1u);
}

TEST_F(DspiStall, a_close_whose_disable_is_refused_leaves_the_bus_open_for_a_retry)
{
    g_disable_rc = -KOS_EBADF;
    EXPECT_EQ(kos_spi_bus_close(&bus_), -KOS_EBADF);
    g_disable_rc = 0;
    EXPECT_EQ(kos_spi_bus_close(&bus_), 0);
    EXPECT_EQ(g_disables, 2u);
}

TEST_F(DspiStall, a_refused_enable_leaves_no_open_bus)
{
    struct kos_spi_bus refused;
    refused.regs = 0x1234u;
    g_enable_rc = -KOS_EBUSY;
    reg(gpioc() + PSOR) = 0u;
    struct kos_spi_bus_config const cfg = bus_config();

    EXPECT_EQ(kos_spi_bus_open(&refused, BUS, &cfg), -KOS_EBUSY);
    EXPECT_EQ(refused.regs, 0u) << "nothing may transfer through a bus whose enable was refused";
    EXPECT_EQ(reg(gpioc() + PSOR), CS_BIT) << "the chip selects idle all the same";
    EXPECT_EQ(kos_spi_bus_close(&refused), 0);
    EXPECT_EQ(g_disables, 0u) << "and closing it disables nothing";
}

// PTD1, PTD2 and PTD3 at alternative 2, PTC4 as GPIO with its row's pull-up, in MUX[10:8] and
// PE and PS (RM 11.5.1).
TEST_F(DspiStall, the_open_idles_the_chip_selects_then_muxes_the_bus_then_clocks_the_block)
{
    struct Pin
    {
        kos_pin_t pin;
        uint32_t word;
    };
    constexpr Pin EXPECTED[] = {{68u, 0x103u}, {97u, 0x200u}, {98u, 0x200u}, {99u, 0x200u}};
    ASSERT_EQ(g_muxed.size(), 4u);
    for (uint32_t i = 0; i < 4u; i++)
    {
        SCOPED_TRACE(i);
        EXPECT_EQ(g_muxed[i].pin, EXPECTED[i].pin);
        EXPECT_EQ(g_muxed[i].word, EXPECTED[i].word);
        uint32_t outputs = CS_BIT;
        if (i == 0u)
        {
            outputs = 0u;
        }
        EXPECT_EQ(g_muxed[i].outputs, outputs) << "the bus's pins move once the chip select drives high";
        EXPECT_EQ(g_muxed[i].enables, 0u) << "ahead of the clock";
    }
    EXPECT_EQ(g_outputs_at_enable, CS_BIT) << "the chip select drives high before the clock";
    EXPECT_EQ(g_enables, 1u);
}

TEST_F(DspiStall, an_open_whose_pin_is_refused_drives_nothing_and_enables_nothing)
{
    reg(gpioc() + PSOR) = 0u;
    reg(gpioc() + PDDR) = 0u;
    g_refused_pin = 68u;
    struct kos_spi_bus refused;
    refused.regs = 0x1234u;
    struct kos_spi_bus_config const cfg = bus_config();

    EXPECT_EQ(kos_spi_bus_open(&refused, BUS, &cfg), -KOS_EACCES);
    EXPECT_EQ(refused.regs, 0u);
    EXPECT_EQ(reg(gpioc() + PSOR), 0u);
    EXPECT_EQ(reg(gpioc() + PDDR), 0u);
    EXPECT_EQ(g_enables, 1u) << "the fixture's own open alone";
}

TEST_F(DspiStall, a_chip_select_stays_driven_through_a_close_and_an_open)
{
    ASSERT_EQ(kos_spi_bus_close(&bus_), 0);
    EXPECT_EQ(reg(gpioc() + PDDR), CS_BIT);
    g_muxed.clear();
    struct kos_spi_bus_config const cfg = bus_config();
    ASSERT_EQ(kos_spi_bus_open(&bus_, BUS, &cfg), 0);
    for (Muxed const& m : g_muxed)
    {
        EXPECT_EQ(m.outputs, CS_BIT);
    }
    EXPECT_EQ(reg(gpioc() + PDDR), CS_BIT);
}

TEST_F(DspiStall, an_open_without_the_window_of_its_chip_select_s_port_is_eacces)
{
    kickos::test::g_added.pop_back();
    reg(gpioc() + PSOR) = 0u;
    g_muxed.clear();
    struct kos_spi_bus refused;
    struct kos_spi_bus_config const cfg = bus_config();

    EXPECT_EQ(kos_spi_bus_open(&refused, BUS, &cfg), -KOS_EACCES);
    EXPECT_EQ(refused.regs, 0u);
    EXPECT_EQ(reg(gpioc() + PSOR), 0u);
    EXPECT_TRUE(g_muxed.empty());
    EXPECT_EQ(g_enables, 1u) << "the fixture's own open alone";
}

TEST_F(DspiStall, a_device_opened_at_rate_zero_is_refused_after_another_transferred)
{
    g_rx_on_read = 1u;
    unsigned char buf[1] = {0x3Cu};
    ASSERT_EQ(transfer_or_die(&dev_, buf, sizeof(buf)), 1);

    struct kos_spi_device other;
    EXPECT_EQ(open_device(&other, &bus_, 0u), -KOS_EINVAL) << "the live CTAR0 holds the other device's rate";
}

TEST_F(DspiStall, a_device_opened_at_rate_zero_is_refused_before_the_clock_is_asked)
{
    g_clock_hz = 0u;
    struct kos_spi_device other;
    EXPECT_EQ(open_device(&other, &bus_, 0u), -KOS_EINVAL);
}

TEST_F(DspiStall, open_reaches_its_registers_where_the_window_record_says)
{
    g_held.base = reinterpret_cast<uintptr_t>(g_other_window);
    memset(mmap_k64::g_dspi0_window, 0, sizeof(mmap_k64::g_dspi0_window));
    struct kos_spi_bus moved;
    struct kos_spi_bus_config const cfg = bus_config();

    ASSERT_EQ(kos_spi_bus_open(&moved, BUS, &cfg), 0);
    EXPECT_EQ(moved.regs, reinterpret_cast<uintptr_t>(g_other_window));
    EXPECT_EQ(moved.window, PLACE);
    EXPECT_EQ(g_other_window[MCR / 4u], MCR_MSTR);
    EXPECT_EQ(mmap_k64::g_dspi0_window[MCR / 4u], 0u) << "a store outside the window kos_window_get answered";

    EXPECT_EQ(kos_spi_bus_close(&moved), 0);
    EXPECT_EQ(g_other_window[MCR / 4u], MCR_HALTED);
    EXPECT_EQ(mmap_k64::g_dspi0_window[MCR / 4u], 0u);
}

TEST_F(DspiStall, the_peripheral_calls_take_the_place_and_an_empty_one_is_ebadf)
{
    constexpr uint32_t OTHER_PLACE = 5u;
    struct kos_spi_bus_config const cfg = bus_config();
    struct kos_spi_bus placed;
    placed.regs = 0x1234u;
    g_enables = 0u;
    reg(gpioc() + PSOR) = 0u;

    EXPECT_EQ(kos_spi_bus_open_window(&placed, OTHER_PLACE, DEVICE, &cfg), -KOS_EBADF);
    EXPECT_EQ(placed.regs, 0u);
    g_held.size = 0x38u;
    EXPECT_EQ(kos_spi_bus_open_window(&placed, PLACE, DEVICE, &cfg), -KOS_EBADF)
        << "a window one register short of the block";
    EXPECT_EQ(g_enables, 0u) << "neither reached the block";
    EXPECT_EQ(reg(gpioc() + PSOR), 0u) << "or a chip select";

    g_held.size = 0x3Cu;
    g_held.place = OTHER_PLACE;
    ASSERT_EQ(kos_spi_bus_open_window(&placed, OTHER_PLACE, DEVICE, &cfg), 0);
    EXPECT_EQ(placed.window, OTHER_PLACE);
    EXPECT_EQ(g_enabled_place, OTHER_PLACE);
    struct kos_spi_device d;
    EXPECT_GT(open_device(&d, &placed, 1000000u), 0);
    EXPECT_EQ(g_clock_place, OTHER_PLACE);
    EXPECT_EQ(kos_spi_bus_close(&placed), 0);
    EXPECT_EQ(g_disabled_place, OTHER_PLACE);
}

// One task driving two buses in one loop, as a motor driver on one and an encoder on the other.
TEST_F(DspiStall, two_buses_held_by_one_task_each_reach_only_their_own_registers)
{
    constexpr uintptr_t CTAR0 = 0x0Cu;
    constexpr uintptr_t PUSHR = 0x34u;
    constexpr uintptr_t POPR = 0x38u;
    constexpr uint32_t SECOND_PLACE = 3u;
    constexpr uint32_t SECOND_CS_BIT = 1u << 20; // PTB20
    uintptr_t const first = mmap_k64::DSPI0_BASE;
    uintptr_t const second = reinterpret_cast<uintptr_t>(g_other_window);
    uintptr_t const gpiob = mmap_k64::GPIOA_BASE + mmap_k64::GPIO_STRIDE;
    kickos::test::g_second = {SECOND_PLACE, second, sizeof(g_other_window), KOS_WINDOW_DEVICE,
                              "/raw/dspi2"};

    struct kos_spi_bus_config const cfg = bus_config();
    struct kos_spi_bus encoder_bus;
    ASSERT_EQ(kos_spi_bus_open(&encoder_bus, "/dev/spi2", &cfg), 0);
    struct kos_spi_device encoder;
    ASSERT_GT(open_device(&encoder, &encoder_bus, 250000u), 0);
    EXPECT_EQ(bus_.regs, first) << "opening the second bus moved the first";
    EXPECT_EQ(encoder_bus.regs, second);
    ASSERT_NE(dev_.prog[0], encoder.prog[0]) << "the arm tells the two devices apart by their rate";

    reg(first + POPR) = 0xA1u;
    reg(second + POPR) = 0xB2u;
    for (unsigned char round = 0u; round < 3u; round++)
    {
        unsigned char motor_byte = static_cast<unsigned char>(0x10u + round);
        unsigned char encoder_byte = static_cast<unsigned char>(0x20u + round);

        // The frame comes back on the second fill-level read, after its byte was pushed.
        g_rx_reads = 0u;
        g_rx_on_read = 2u;
        reg(gpioc() + PSOR) = 0u;
        ASSERT_EQ(transfer_or_die(&dev_, &motor_byte, 1u), 1);
        EXPECT_EQ(g_rx_regs, first);
        EXPECT_EQ(motor_byte, 0xA1u) << "the first bus read another's receive register";
        EXPECT_EQ(reg(first + CTAR0), dev_.prog[0]);
        EXPECT_EQ(reg(gpioc() + PSOR), CS_BIT);

        g_rx_reads = 0u;
        reg(gpiob + PSOR) = 0u;
        ASSERT_EQ(transfer_or_die(&encoder, &encoder_byte, 1u), 1);
        EXPECT_EQ(g_rx_regs, second);
        EXPECT_EQ(encoder_byte, 0xB2u) << "the second bus read another's receive register";
        EXPECT_EQ(reg(second + CTAR0), encoder.prog[0]);
        EXPECT_EQ(reg(gpiob + PSOR), SECOND_CS_BIT);

        EXPECT_EQ(reg(first + CTAR0), dev_.prog[0])
            << "the second bus's transfer reached the first's registers";
        EXPECT_EQ(reg(first + PUSHR), 0x10u + round);
        EXPECT_EQ(reg(second + PUSHR), 0x20u + round);
    }

    EXPECT_EQ(kos_spi_bus_close(&encoder_bus), 0);
    EXPECT_EQ(g_disabled_place, SECOND_PLACE);
    EXPECT_EQ(bus_.regs, first) << "closing one bus closed the other";
    EXPECT_EQ(reg(first + MCR), MCR_MSTR) << "and halted its module";
}

TEST_F(DspiStall, the_name_and_the_window_reach_the_same_row)
{
    struct kos_spi_bus_config const cfg = bus_config();
    uint32_t const by_name = dev_.prog[1];

    struct kos_spi_bus placed;
    ASSERT_EQ(kos_spi_bus_open_window(&placed, PLACE, DEVICE, &cfg), 0);
    struct kos_spi_device d;
    ASSERT_GT(open_device(&d, &placed, 1000000u), 0);
    EXPECT_EQ(d.prog[1], by_name) << "the chip select of the row";
    EXPECT_EQ(placed.regs, bus_.regs);

    reg(gpioc() + PSOR) = 0u;
    g_muxed.clear();
    ASSERT_EQ(kos_spi_bus_open_window(&placed, PLACE, nullptr, &cfg), 0) << "a device no board entry wires";
    EXPECT_TRUE(g_muxed.empty());
    EXPECT_EQ(reg(gpioc() + PSOR), 0u) << "which has no chip select to idle";
    EXPECT_EQ(open_device(&d, &placed, 1000000u), -KOS_ENOTSUP) << "and none to open a device on";
    EXPECT_EQ(kos_spi_bus_open_window(&placed, PLACE, "/raw/dspi1", &cfg), -KOS_ENOENT)
        << "a path no board device is over";
    EXPECT_EQ(placed.regs, 0u);
}

TEST_F(DspiStall, a_device_of_another_class_is_refused)
{
    struct kos_spi_bus_config const cfg = bus_config();
    struct kos_spi_bus other;
    other.regs = 0x1234u;
    g_enables = 0u;
    EXPECT_EQ(kos_spi_bus_open(&other, "/dev/uart9", &cfg), -KOS_ENOENT) << "a row over a held device";
    EXPECT_EQ(other.regs, 0u);
    EXPECT_EQ(g_enables, 0u) << "the block was enabled";
}

TEST_F(DspiStall, an_open_by_name_answers_for_the_name_and_for_the_grant)
{
    struct kos_spi_bus_config const cfg = bus_config();
    struct kos_spi_bus other;
    other.regs = 0x1234u;
    g_enables = 0u;

    EXPECT_EQ(kos_spi_bus_open(&other, "/dev/spi9", &cfg), -KOS_ENOENT);
    EXPECT_EQ(other.regs, 0u);
    g_held.granted = nullptr;
    other.regs = 0x1234u;
    EXPECT_EQ(kos_spi_bus_open(&other, BUS, &cfg), -KOS_EACCES) << "the device's grant is not held";
    EXPECT_EQ(other.regs, 0u);
    EXPECT_EQ(kos_spi_bus_open(&other, nullptr, &cfg), -KOS_EINVAL);
    EXPECT_EQ(kos_spi_bus_open(&other, BUS, nullptr), -KOS_EINVAL);
    EXPECT_EQ(kos_spi_bus_open(nullptr, BUS, &cfg), -KOS_EINVAL);
    EXPECT_EQ(g_enables, 0u);
}

// K64 Sub-Family RM Rev. 4: SCK is fP / PBR x (1 + DBR) / BR (50.4.3.1), and an odd prescaler with
// DBR set is the only uneven clock (Table 50-2).
TEST_F(DspiStall, a_rate_only_the_double_baud_bit_reaches_sets_it)
{
    constexpr uint32_t DBR = 1u << 31;
    struct
    {
        uint32_t hz;
        int32_t rate;
        uint32_t pbr;
        uint32_t br;
    } const rows[] = {
        {60000000u, 30000000, 0u, 0u}, {30000000u, 30000000, 0u, 0u}, {20000000u, 20000000, 1u, 0u},
        {12000000u, 12000000, 2u, 0u}, {9000000u, 8571428, 3u, 0u},   {7000000u, 6666666, 1u, 2u},
    };
    for (auto const& row : rows)
    {
        struct kos_spi_device d;
        ASSERT_EQ(open_device(&d, &bus_, row.hz), row.rate) << row.hz;
        EXPECT_EQ(d.hz, static_cast<uint32_t>(row.rate));
        EXPECT_EQ(d.prog[0] & (DBR | 0x3000Fu), DBR | (row.pbr << 16) | row.br) << row.hz;
    }

    struct kos_spi_device d;
    ASSERT_EQ(open_device(&d, &bus_, 20000000u), 20000000);
    unsigned char buf[1] = {0x5Au};
    struct kos_bus_seg const seg = {1u, 0u, 0u};
    (void)kos_spi_transfer(&d, &seg, 1u, buf, 1u, kos_after(kos_monotonic_now(), kos_ms(100)));
    EXPECT_EQ(reg(bus_.regs + 0x0Cu), d.prog[0]) << "CTAR0 of the transfer";
}

TEST_F(DspiStall, a_rate_a_single_baud_reaches_keeps_the_even_clock)
{
    constexpr uint32_t DBR = 1u << 31;
    for (uint32_t const hz : {15000000u, 10000000u, 7500000u, 6000000u, 5000000u, 1000000u, 300u})
    {
        struct kos_spi_device d;
        ASSERT_GT(open_device(&d, &bus_, hz), 0) << hz;
        EXPECT_EQ(d.prog[0] & DBR, 0u) << hz;
    }
    struct kos_spi_device d;
    EXPECT_EQ(open_device(&d, &bus_, 200u), -KOS_ENOTSUP) << "below the slowest pair";
}

// Every pair of the two tables (RM Table 50-4) with and without DBR, tried one by one.
TEST_F(DspiStall, the_rate_is_the_fastest_the_dividers_reach_at_or_under_the_request)
{
    constexpr uint32_t PBR[] = {2u, 3u, 5u, 7u};
    constexpr uint32_t BR[] = {2u,   4u,   6u,    8u,    16u,   32u,   64u,    128u,
                               256u, 512u, 1024u, 2048u, 4096u, 8192u, 16384u, 32768u};
    for (uint32_t hz = 100u; hz < 70000000u; hz += hz / 53u + 1u)
    {
        int32_t best = -KOS_ENOTSUP;
        for (uint32_t const pbr : PBR)
        {
            for (uint32_t const br : BR)
            {
                for (uint32_t const mult : {1u, 2u})
                {
                    uint32_t const rate = g_clock_hz * mult / (pbr * br);
                    if (rate <= hz and static_cast<int32_t>(rate) > best)
                    {
                        best = static_cast<int32_t>(rate);
                    }
                }
            }
        }
        struct kos_spi_device d;
        ASSERT_EQ(open_device(&d, &bus_, hz), best) << hz;
    }
}
