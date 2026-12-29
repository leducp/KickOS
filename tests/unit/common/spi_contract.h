// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What an engine of the SPI class <kickos/driver/spi.h> that is paced by its interrupt and selects by GPIO
// owes its caller, as one typed suite run against each such engine over a register model of its controller
// (spi_host.h). An engine's test instantiates it with a bench:
//
//   struct Bench
//   {
//       static constexpr char RAW[];          // the device under /dev/spi0
//       static constexpr char OTHER_RAW[];    // and that of a second controller, which no board row is over
//       static constexpr uint32_t PLACE, OTHER_PLACE; // their windows' places
//       static constexpr uint32_t FAST_HZ, SLOW_HZ;   // the ends of what the divider reaches, or near: a
//                                             // frame of 8 bits takes 2 ms and more at the slow one
//       static constexpr int32_t MEGAHERTZ;   // the rate a device asking for 1 MHz gets
//       static constexpr kos_pin_t PINS[4];   // the chip select, SCK, MOSI, MISO
//       void power_on();                      // two controllers in g_parts out of reset, the grants held
//       void drop_port();                     // the grant of the chip select's port alone goes
//   };

#ifndef KICKOS_TESTS_UNIT_COMMON_SPI_CONTRACT_H
#define KICKOS_TESTS_UNIT_COMMON_SPI_CONTRACT_H

#include <spi_host.h>

#include "../drvbringup/window_fake.h"

#include <iterator>

namespace kickos::test::spi
{
    constexpr uint8_t MODE_CPOL = KOS_BUS_MODE_CPOL;
    constexpr uint8_t MODE_CPHA = KOS_BUS_MODE_CPHA;
    constexpr uint8_t MODES[] = {0u, MODE_CPOL, MODE_CPHA, MODE_CPOL | MODE_CPHA};

    inline struct kos_spi_device_config config_of(uint32_t hz, uint8_t mode = 0u, uint8_t cs = 0u)
    {
        struct kos_spi_device_config cfg = {};
        cfg.hz = hz;
        cfg.mode = mode;
        cfg.cs = cs;
        return cfg;
    }

    inline struct kos_spi_bus_config bus_config(uint32_t bit)
    {
        struct kos_spi_bus_config cfg = {};
        cfg.irq = 3;
        cfg.notify = 4;
        cfg.notify_bit = bit;
        return cfg;
    }

    inline kos_monotonic_t in_ms(int64_t ms)
    {
        return kos_after(kos_monotonic_now(), kos_ms(ms));
    }

    inline int32_t send_by(struct kos_spi_device* d, std::vector<uint8_t>& buf, kos_monotonic_t until)
    {
        struct kos_bus_seg const seg = {static_cast<uint16_t>(buf.size()), 0u, 0u};
        return kos_spi_transfer(d, &seg, 1u, buf.data(), static_cast<uint32_t>(buf.size()), until);
    }

    inline int32_t send(struct kos_spi_device* d, std::vector<uint8_t>& buf)
    {
        return send_by(d, buf, in_ms(KOS_SPI_DEADLINE_MAX_MS));
    }

    inline std::vector<uint8_t> pattern(size_t n, uint8_t first)
    {
        std::vector<uint8_t> out(n);
        for (size_t i = 0; i < n; i++)
        {
            out[i] = static_cast<uint8_t>(first + 7u * i);
        }
        return out;
    }

    inline std::vector<uint8_t> complement(std::vector<uint8_t> bytes)
    {
        for (uint8_t& b : bytes)
        {
            b = static_cast<uint8_t>(~b);
        }
        return bytes;
    }

    template <typename Bench>
    class SpiContract : public ::testing::Test
    {
    protected:
        Bench bench;
        struct kos_spi_bus bus = {};
        struct kos_spi_device device = {};

        Part& part()
        {
            return *g_parts[0];
        }

        void SetUp() override
        {
            reset_host();
            bench.power_on();
            ASSERT_EQ(open_bus(), 0);
            ASSERT_EQ(open_device(1000000u), Bench::MEGAHERTZ);
            g_edges.clear();
        }

        void TearDown() override
        {
            for (Part const* p : g_parts)
            {
                EXPECT_LE(p->in_flight_max, p->depth);
                EXPECT_EQ(p->overruns, 0u);
                EXPECT_EQ(p->misuses, 0u);
            }
        }

        int32_t open_bus()
        {
            struct kos_spi_bus_config const cfg = bus_config(0u);
            return kos_spi_bus_open(&bus, "/dev/spi0", &cfg);
        }

        int32_t open_device(uint32_t hz, uint8_t mode = 0u)
        {
            struct kos_spi_device_config const cfg = config_of(hz, mode);
            return kos_spi_device_open(&device, &bus, &cfg);
        }

        int32_t device_rc(struct kos_spi_device_config const& cfg)
        {
            struct kos_spi_device d;
            return kos_spi_device_open(&d, &bus, &cfg);
        }

        // A transfer of `n` bytes that must succeed, whole and in order.
        void exchange(size_t n, uint8_t first)
        {
            std::vector<uint8_t> buf = pattern(n, first);
            std::vector<uint8_t> const sent = buf;
            part().wire.clear();
            ASSERT_EQ(send(&device, buf), static_cast<int32_t>(n));
            EXPECT_EQ(buf, complement(sent));
            ASSERT_EQ(part().wire.size(), n);
            for (size_t i = 0; i < n; i++)
            {
                EXPECT_EQ(part().wire[i].data, sent[i]) << "byte " << i;
                EXPECT_TRUE(part().wire[i].whole) << "the block stopped ahead of the last edge of byte " << i;
            }
        }

        // The time of a FIFO of frames of twelve clocks each, in whole microseconds, and 10 ms.
        int64_t stall_ns()
        {
            int64_t const clocks = static_cast<int64_t>(part().depth) * 12;
            return ((clocks * 1000000 + Bench::MEGAHERTZ - 1) / Bench::MEGAHERTZ + 10000) * 1000;
        }
    };

    TYPED_TEST_SUITE_P(SpiContract);

    TYPED_TEST_P(SpiContract, a_transfer_runs_at_the_rate_its_open_reported)
    {
        for (uint32_t asked : {TypeParam::FAST_HZ, 3000000u, 400000u, TypeParam::SLOW_HZ})
        {
            int32_t const rate = this->open_device(asked);
            ASSERT_GT(rate, 0);
            EXPECT_LE(static_cast<uint32_t>(rate), asked);
            this->exchange(1u, 0x11u);
            EXPECT_EQ(static_cast<int32_t>(this->part().clock_hz / this->part().wire[0].divider), rate) << asked;
        }
    }

    TYPED_TEST_P(SpiContract, each_mode_and_frame_size_reaches_the_wire)
    {
        for (uint8_t mode : MODES)
        {
            ASSERT_GT(this->open_device(1000000u, mode), 0);
            this->exchange(5u, 0x21u);
            Frame const& f = this->part().wire[0];
            EXPECT_EQ(f.cpol, (mode & MODE_CPOL) != 0u) << "mode " << int{mode};
            EXPECT_EQ(f.cpha, (mode & MODE_CPHA) != 0u) << "mode " << int{mode};
            EXPECT_EQ(f.bits, 8u) << "mode " << int{mode};
        }
        for (uint8_t bits = 0u; bits <= 17u; bits++)
        {
            struct kos_spi_device_config cfg = config_of(1000000u);
            cfg.word_bits = bits;
            struct kos_spi_device d;
            int32_t const rc = kos_spi_device_open(&d, &this->bus, &cfg);
            if (bits != 0u and (bits < 4u or bits > 8u))
            {
                EXPECT_EQ(rc, -KOS_ENOTSUP) << int{bits};
                continue;
            }
            ASSERT_GT(rc, 0) << int{bits};
            uint32_t width = 8u;
            if (bits != 0u)
            {
                width = bits;
            }
            this->part().wire.clear();
            std::vector<uint8_t> buf = {0x05u};
            ASSERT_EQ(send(&d, buf), 1);
            EXPECT_EQ(this->part().wire[0].bits, width);
            EXPECT_EQ(buf[0], static_cast<uint8_t>(~0x05u & ((1u << width) - 1u)));
        }
    }

    TYPED_TEST_P(SpiContract, what_the_part_or_the_board_lacks_is_refused)
    {
        struct kos_spi_device_config cfg = config_of(1000000u, KOS_BUS_MODE_LSB_FIRST);
        EXPECT_EQ(this->device_rc(cfg), -KOS_ENOTSUP) << "least significant bit first";
        EXPECT_EQ(this->device_rc(config_of(1000000u, 0u, 1u)), -KOS_ENOTSUP)
            << "a chip select the board does not wire";
        EXPECT_EQ(this->device_rc(config_of(1000000u, 0x08u)), -KOS_EINVAL) << "no mode bit";
        cfg = config_of(1000000u);
        cfg.rsv = 1u;
        EXPECT_EQ(this->device_rc(cfg), -KOS_EINVAL) << "a reserved byte";
    }

    TYPED_TEST_P(SpiContract, every_length_arrives_whole_in_order_in_one_chip_select_bracket)
    {
        for (uint32_t hz : {TypeParam::FAST_HZ, 1000000u, 20000u})
        {
            ASSERT_GT(this->open_device(hz), 0);
            // How long after its interrupt the thread runs: at once, or once every FIFO is full.
            for (int64_t latency : {int64_t{0}, int64_t{10000000}})
            {
                g_wake_latency = latency;
                for (size_t n = 1u; n <= static_cast<size_t>(KOS_SPI_XFER_MAX); n++)
                {
                    g_edges.clear();
                    this->exchange(n, static_cast<uint8_t>(n));
                    ASSERT_EQ(g_edges.size(), 2u) << n;
                    EXPECT_TRUE(g_edges[0].asserted);
                    EXPECT_FALSE(g_edges[1].asserted);
                    EXPECT_FALSE(g_edges[1].busy) << "released before the last clock edge, " << n << " bytes";
                    for (Frame const& f : this->part().wire)
                    {
                        ASSERT_TRUE(f.selected) << n;
                    }
                }
            }
        }
        EXPECT_EQ(this->part().in_flight_max, this->part().depth) << "the FIFO is used whole";
    }

    TYPED_TEST_P(SpiContract, the_clock_idles_at_the_device_s_level_before_its_chip_select_falls)
    {
        ASSERT_GT(this->open_device(1000000u, 0u), 0);
        this->exchange(5u, 1u);
        for (uint8_t mode : {3u, 0u, 2u, 1u})
        {
            ASSERT_GT(this->open_device(1000000u, mode), 0);
            g_edges.clear();
            this->exchange(5u, 1u);
            ASSERT_EQ(g_edges.size(), 2u);
            EXPECT_EQ(g_edges[0].cpol, (mode & MODE_CPOL) != 0u) << "mode " << int{mode};
            EXPECT_EQ(g_edges[0].cpha, (mode & MODE_CPHA) != 0u) << "mode " << int{mode};
            EXPECT_TRUE(g_edges[0].enabled) << "mode " << int{mode};
        }
    }

    TYPED_TEST_P(SpiContract, two_segments_share_one_bracket)
    {
        std::vector<uint8_t> buf = pattern(13u, 3u);
        std::vector<uint8_t> const sent = buf;
        struct kos_bus_seg const seg[2] = {{3u, 0u, 0u}, {10u, 0u, 0u}};
        ASSERT_EQ(kos_spi_transfer(&this->device, seg, 2u, buf.data(), 13u, in_ms(100)), 13);
        EXPECT_EQ(buf, complement(sent));
        EXPECT_EQ(g_edges.size(), 2u);
    }

    TYPED_TEST_P(SpiContract, a_silent_line_ends_the_transfer_with_eio_and_the_next_one_works)
    {
        for (size_t n : {4u, 8u, 9u, uint32_t{KOS_SPI_XFER_MAX}})
        {
            g_edges.clear();
            this->part().line_dead = true;
            int64_t const began = g_now;
            std::vector<uint8_t> buf = pattern(n, 1u);
            EXPECT_EQ(send(&this->device, buf), -KOS_EIO) << n;
            EXPECT_LE(g_now - began, this->stall_ns()) << n;
            EXPECT_FALSE(this->part().enabled()) << "the block is stopped";
            EXPECT_FALSE(this->part().interrupts());
            ASSERT_EQ(g_edges.size(), 2u);
            EXPECT_FALSE(g_selected) << "and the chip select released";

            this->part().line_dead = false;
            this->exchange(n, 0x40u);
        }
    }

    TYPED_TEST_P(SpiContract, a_block_whose_clock_stops_is_eio_and_what_it_kept_reaches_no_device)
    {
        for (size_t n : {1u, 3u, 8u, 40u})
        {
            this->part().clock_dead = true;
            std::vector<uint8_t> buf = pattern(n, 0x80u);
            EXPECT_EQ(send(&this->device, buf), -KOS_EIO) << n;
            EXPECT_FALSE(g_selected);
            buf = pattern(n, 0x90u);
            EXPECT_EQ(send(&this->device, buf), -KOS_EIO) << "still stopped, " << n;
            EXPECT_FALSE(g_selected);
            EXPECT_FALSE(this->part().enabled());

            this->part().clock_dead = false;
            this->part().wire.clear();
            std::vector<uint8_t> next = pattern(6u, 0x20u);
            std::vector<uint8_t> const sent = next;
            ASSERT_EQ(send(&this->device, next), 6) << n;
            EXPECT_EQ(next, complement(sent)) << "the transfer reads its own bytes, " << n;
            std::vector<uint8_t> selected;
            for (Frame const& f : this->part().wire)
            {
                if (f.selected)
                {
                    selected.push_back(static_cast<uint8_t>(f.data));
                }
            }
            EXPECT_EQ(selected, sent) << "the device saw its own bytes, " << n;
        }
    }

    TYPED_TEST_P(SpiContract, a_driver_opened_after_one_that_died_in_a_transfer_reads_its_own_bytes)
    {
        std::vector<uint8_t> lost = pattern(60u, 0x80u);
        g_dies_at_wait = g_waits + 3u;
        EXPECT_THROW((void)send(&this->device, lost), Death);
        g_dies_at_wait = 0u;
        ASSERT_TRUE(g_selected);

        ASSERT_EQ(this->open_bus(), 0);
        EXPECT_FALSE(g_selected);
        EXPECT_FALSE(this->part().busy()) << "the frames it left are out, or gone";
        ASSERT_GT(this->open_device(1000000u), 0);
        this->exchange(9u, 1u);
    }

    TYPED_TEST_P(SpiContract, a_deadline_inside_a_transfer_stops_the_block_and_frees_the_bus)
    {
        ASSERT_GT(this->open_device(TypeParam::SLOW_HZ), 0);
        for (size_t n : {3u, 8u, 60u})
        {
            g_edges.clear();
            this->part().wire.clear();
            kos_monotonic_t const until = in_ms(7);
            std::vector<uint8_t> buf = pattern(n, 0x80u);
            EXPECT_EQ(send_by(&this->device, buf, until), -KOS_ETIMEDOUT) << n;
            EXPECT_EQ(g_now, until.ns) << "at the deadline, " << n;
            EXPECT_FALSE(this->part().enabled());
            EXPECT_FALSE(this->part().interrupts());
            ASSERT_EQ(g_edges.size(), 2u);
            EXPECT_FALSE(g_edges[1].enabled) << "stopped ahead of the chip select's rise, " << n;
            EXPECT_FALSE(g_selected);

            std::vector<uint8_t> next = pattern(6u, 0x20u);
            std::vector<uint8_t> const sent = next;
            ASSERT_EQ(send(&this->device, next), 6) << n;
            EXPECT_EQ(next, complement(sent)) << "the transfer reads its own bytes, " << n;
            size_t selected = 0u;
            for (Frame const& f : this->part().wire)
            {
                if (f.selected)
                {
                    selected++;
                }
            }
            EXPECT_LE(selected, n + 6u) << "what the block kept reaches no device";
        }
    }

    TYPED_TEST_P(SpiContract, a_transaction_is_one_chip_select_bracket_around_its_transfers)
    {
        ASSERT_EQ(kos_spi_begin(&this->device, in_ms(500)), 0);
        EXPECT_TRUE(g_selected);
        for (size_t n : {1u, 4u, 40u, 3u})
        {
            advance(g_now + 20000000);
            this->exchange(n, static_cast<uint8_t>(n));
            for (Frame const& f : this->part().wire)
            {
                EXPECT_TRUE(f.selected);
            }
            EXPECT_TRUE(g_selected) << "held after " << n;
        }
        EXPECT_EQ(kos_spi_end(&this->device), 0);
        EXPECT_FALSE(g_selected);
        ASSERT_EQ(g_edges.size(), 2u);
        EXPECT_FALSE(g_edges[1].busy);
        this->exchange(5u, 9u);
        EXPECT_EQ(g_edges.size(), 4u) << "a transfer after it has a bracket of its own";
    }

    TYPED_TEST_P(SpiContract, a_transaction_s_deadline_between_two_transfers_clocks_nothing_more)
    {
        ASSERT_EQ(kos_spi_begin(&this->device, in_ms(5)), 0);
        this->exchange(4u, 1u);
        advance(g_now + 6000000);
        this->part().wire.clear();
        std::vector<uint8_t> buf = pattern(4u, 1u);
        EXPECT_EQ(send(&this->device, buf), -KOS_ETIMEDOUT);
        EXPECT_FALSE(g_selected);
        EXPECT_EQ(send(&this->device, buf), -KOS_ETIMEDOUT) << "to the end of it";
        EXPECT_TRUE(this->part().wire.empty());
        EXPECT_EQ(kos_spi_end(&this->device), -KOS_ETIMEDOUT);
        this->exchange(4u, 2u);
    }

    TYPED_TEST_P(SpiContract, a_transaction_s_deadline_cuts_a_transfer_that_asks_for_more)
    {
        ASSERT_GT(this->open_device(TypeParam::SLOW_HZ), 0);
        kos_monotonic_t const until = in_ms(30);
        ASSERT_EQ(kos_spi_begin(&this->device, until), 0);
        std::vector<uint8_t> buf = pattern(40u, 1u);
        EXPECT_EQ(send_by(&this->device, buf, in_ms(900)), -KOS_ETIMEDOUT);
        EXPECT_EQ(g_now, until.ns);
        EXPECT_FALSE(g_selected);
        EXPECT_EQ(kos_spi_end(&this->device), -KOS_ETIMEDOUT);
    }

    TYPED_TEST_P(SpiContract, a_stall_inside_a_transaction_ends_it)
    {
        ASSERT_EQ(kos_spi_begin(&this->device, in_ms(500)), 0);
        this->part().clock_dead = true;
        std::vector<uint8_t> buf = pattern(9u, 1u);
        EXPECT_EQ(send(&this->device, buf), -KOS_EIO);
        EXPECT_FALSE(g_selected);
        this->part().clock_dead = false;
        this->part().wire.clear();
        EXPECT_EQ(send(&this->device, buf), -KOS_EIO) << "the rest of a command is not sent as a new one";
        EXPECT_TRUE(this->part().wire.empty());
        EXPECT_EQ(kos_spi_end(&this->device), -KOS_EIO);
        std::vector<uint8_t> const sent = buf = pattern(9u, 2u);
        EXPECT_EQ(send(&this->device, buf), 9);
        EXPECT_EQ(buf, complement(sent));
    }

    TYPED_TEST_P(SpiContract, the_guard_releases_at_the_end_of_its_scope_and_once)
    {
        {
            kos::SpiTransaction const held(this->device, in_ms(100));
            ASSERT_EQ(held.status(), 0);
            EXPECT_TRUE(g_selected);
            kos::SpiTransaction const second(this->device, in_ms(100));
            EXPECT_EQ(second.status(), -KOS_EDEADLK);
        }
        EXPECT_FALSE(g_selected);
        EXPECT_EQ(g_edges.size(), 2u) << "the one that took nothing released nothing";
        this->exchange(4u, 1u);
        {
            kos::SpiTransaction const late(this->device, in_ms(1));
            advance(g_now + 2000000);
            std::vector<uint8_t> buf = pattern(4u, 1u);
            EXPECT_EQ(send(&this->device, buf), -KOS_ETIMEDOUT);
            g_edges.clear();
        }
        EXPECT_TRUE(g_edges.empty()) << "the deadline had released it";
        this->exchange(4u, 1u);
    }

    TYPED_TEST_P(SpiContract, an_interrupt_that_races_the_expiry_is_progress)
    {
        g_late_events = 2u;
        this->exchange(30u, 5u);
        EXPECT_EQ(g_late_events, 0u);
        EXPECT_EQ(g_banked, 0u) << "no late bit is left";
    }

    TYPED_TEST_P(SpiContract, a_wake_with_nothing_received_is_waited_out)
    {
        g_spurious = 5u;
        this->exchange(30u, 9u);
        g_spurious = 5u;
        this->exchange(4u, 9u);
    }

    TYPED_TEST_P(SpiContract, wakes_with_nothing_received_do_not_put_the_bound_off)
    {
        this->part().line_dead = true;
        g_spurious = 1000000u;
        int64_t const began = g_now;
        std::vector<uint8_t> buf = pattern(4u, 1u);
        this->part().clock_dead = true;
        EXPECT_EQ(send(&this->device, buf), -KOS_EIO);
        EXPECT_LE(g_now - began, this->stall_ns() + 1000) << "one wake of 1 us past it";
    }

    TYPED_TEST_P(SpiContract, two_buses_run_at_once_each_on_its_own_profile)
    {
        struct kos_spi_bus second;
        struct kos_spi_bus_config const cfg = bus_config(1u);
        ASSERT_EQ(kos_spi_bus_open_window(&second, TypeParam::OTHER_PLACE, nullptr, &cfg), 0);
        struct kos_spi_device_config const dcfg = config_of(4000000u, MODE_CPOL | MODE_CPHA, KOS_SPI_CS_NONE);
        struct kos_spi_device other;
        ASSERT_GT(kos_spi_device_open(&other, &second, &dcfg), 3000000);

        std::vector<uint8_t> inner = pattern(50u, 0xA0u);
        std::vector<uint8_t> const inner_sent = inner;
        g_during_wait = [&]() { EXPECT_EQ(send(&other, inner), 50); };
        this->exchange(100u, 0x30u);
        EXPECT_EQ(inner, complement(inner_sent));
        ASSERT_EQ(g_parts[1]->wire.size(), 50u);
        EXPECT_TRUE(g_parts[1]->wire[0].cpol and g_parts[1]->wire[0].cpha);
        EXPECT_FALSE(this->part().wire[99].cpol or this->part().wire[99].cpha);

        ASSERT_EQ(kos_spi_bus_close(&second), 0);
        this->exchange(10u, 0x31u);
        struct kos_spi_device_config const wired = config_of(4000000u);
        EXPECT_EQ(kos_spi_device_open(&other, &second, &wired), -KOS_EINVAL) << "closed";
    }

    TYPED_TEST_P(SpiContract, a_bus_no_board_row_wires_has_no_chip_select)
    {
        struct kos_spi_bus second;
        struct kos_spi_bus_config const cfg = bus_config(1u);
        ASSERT_EQ(kos_spi_bus_open_window(&second, TypeParam::OTHER_PLACE, nullptr, &cfg), 0);
        struct kos_spi_device_config const dcfg = config_of(4000000u);
        struct kos_spi_device other;
        EXPECT_EQ(kos_spi_device_open(&other, &second, &dcfg), -KOS_ENOTSUP);
    }

    TYPED_TEST_P(SpiContract, close_stops_the_block_releases_the_chip_select_and_is_idempotent)
    {
        std::vector<uint8_t> lost = pattern(60u, 0x80u);
        g_dies_at_wait = g_waits + 2u;
        EXPECT_THROW((void)send(&this->device, lost), Death);
        g_dies_at_wait = 0u;
        ASSERT_TRUE(g_selected);
        g_disabled.clear();
        ASSERT_EQ(kos_spi_bus_close(&this->bus), 0);
        EXPECT_FALSE(this->part().enabled());
        EXPECT_FALSE(this->part().interrupts());
        EXPECT_FALSE(g_selected);
        EXPECT_EQ(g_disabled, std::vector<uint32_t>{TypeParam::PLACE});

        EXPECT_EQ(kos_spi_bus_close(&this->bus), 0);
        EXPECT_EQ(g_disabled.size(), 1u);
        std::vector<uint8_t> buf = {1u};
        EXPECT_EQ(send(&this->device, buf), -KOS_EINVAL);

        ASSERT_EQ(this->open_bus(), 0);
        ASSERT_GT(this->open_device(1000000u), 0);
        this->exchange(9u, 2u);
    }

    TYPED_TEST_P(SpiContract, the_open_routes_the_board_s_pins_with_the_chip_select_first)
    {
        g_muxed.clear();
        ASSERT_EQ(this->open_bus(), 0);
        EXPECT_EQ(g_muxed, (std::vector<kos_pin_t>(std::begin(TypeParam::PINS), std::end(TypeParam::PINS))));
    }

    TYPED_TEST_P(SpiContract, a_refused_open_leaves_the_bus_closed)
    {
        struct kos_spi_bus_config const good = bus_config(0u);
        struct kos_spi_bus_config cfg = good;
        cfg.irq = KOS_CAP_NONE;
        EXPECT_EQ(kos_spi_bus_open(&this->bus, "/dev/spi0", &cfg), -KOS_EINVAL) << "no line";
        cfg = good;
        cfg.notify = KOS_CAP_NONE;
        EXPECT_EQ(kos_spi_bus_open(&this->bus, "/dev/spi0", &cfg), -KOS_EINVAL) << "no notification";
        EXPECT_EQ(this->bus.regs, 0u);

        EXPECT_EQ(kos_spi_bus_open(&this->bus, "/dev/spi1", &good), -KOS_ENOENT) << "no such row";
        EXPECT_EQ(kos_spi_bus_open_window(&this->bus, TypeParam::OTHER_PLACE, TypeParam::OTHER_RAW, &good),
                  -KOS_ENOENT)
            << "no row over it";
        EXPECT_EQ(kos_spi_bus_open_window(&this->bus, 9u, TypeParam::RAW, &good), -KOS_EBADF) << "no such window";
        uint32_t const whole = kickos::test::g_window.size;
        kickos::test::g_window.size = 0x20u;
        EXPECT_EQ(this->open_bus(), -KOS_EBADF) << "a window shorter than the registers";
        kickos::test::g_window.size = whole;

        g_enable_rc = -KOS_EIO;
        EXPECT_EQ(this->open_bus(), -KOS_EIO) << "held in reset";
        g_enable_rc = 0;
        g_refused_pin = TypeParam::PINS[2];
        EXPECT_EQ(this->open_bus(), -KOS_EACCES) << "a pin another task holds";
        g_refused_pin = NO_PIN;
        this->bench.drop_port();
        EXPECT_EQ(this->open_bus(), -KOS_EACCES) << "no window over the chip select's port";
        EXPECT_EQ(this->bus.regs, 0u);
    }

    REGISTER_TYPED_TEST_SUITE_P(
        SpiContract, a_transfer_runs_at_the_rate_its_open_reported, each_mode_and_frame_size_reaches_the_wire,
        what_the_part_or_the_board_lacks_is_refused,
        every_length_arrives_whole_in_order_in_one_chip_select_bracket,
        the_clock_idles_at_the_device_s_level_before_its_chip_select_falls, two_segments_share_one_bracket,
        a_silent_line_ends_the_transfer_with_eio_and_the_next_one_works,
        a_block_whose_clock_stops_is_eio_and_what_it_kept_reaches_no_device,
        a_driver_opened_after_one_that_died_in_a_transfer_reads_its_own_bytes,
        a_deadline_inside_a_transfer_stops_the_block_and_frees_the_bus,
        a_transaction_is_one_chip_select_bracket_around_its_transfers,
        a_transaction_s_deadline_between_two_transfers_clocks_nothing_more,
        a_transaction_s_deadline_cuts_a_transfer_that_asks_for_more, a_stall_inside_a_transaction_ends_it,
        the_guard_releases_at_the_end_of_its_scope_and_once,
        an_interrupt_that_races_the_expiry_is_progress, a_wake_with_nothing_received_is_waited_out,
        wakes_with_nothing_received_do_not_put_the_bound_off, two_buses_run_at_once_each_on_its_own_profile,
        a_bus_no_board_row_wires_has_no_chip_select,
        close_stops_the_block_releases_the_chip_select_and_is_idempotent,
        the_open_routes_the_board_s_pins_with_the_chip_select_first, a_refused_open_leaves_the_bus_closed);
}

#endif
