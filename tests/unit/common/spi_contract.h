// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What an engine of the SPI class <kickos/driver/spi.h> owes its caller, as typed suites run against each engine
// over a register model of its controller (spi_host.h): SpiContract for one that selects by GPIO, SpiPaced for such
// a one paced by its interrupt, SpiLeftover for every one. An engine's test instantiates them with a bench:
//
//   struct Bench
//   {
//       static constexpr char RAW[];          // the device under /dev/spi0
//       static constexpr char OTHER_RAW[];    // and that of a second controller, which no board row is over
//       static constexpr uint32_t PLACE, OTHER_PLACE; // their windows' places
//       static constexpr uint32_t FAST_HZ, SLOW_HZ;   // the ends of what the divider reaches, or near: a
//                                             // frame of 8 bits takes 2 ms and more at the slow one
//       static constexpr int32_t MEGAHERTZ;   // the rate a device asking for 1 MHz gets
//       static constexpr int64_t STOP_NS;     // the longest it runs on past a deadline, at SLOW_HZ
//       static constexpr uint8_t BITS_MIN;    // the shortest frame, of 8 bits at most
//       static constexpr bool LSB_FIRST;      // whether a frame may start with its least significant bit
//       static constexpr kos_pin_t PINS[4];   // the chip select, SCK, MOSI, MISO
//       static constexpr char SELECT[];       // the board file's name of the chip select
//       void power_on();                      // two controllers in g_parts out of reset, the grants held
//       void drop_port();                     // the grant of the chip select's port alone goes
//
//       // For SpiLeftover, which needs of the others power_on() alone.
//       static constexpr uint32_t LEFTOVER_HZ;  // about 1 MHz, or 0 where the engine fixes the rate
//       static constexpr bool CLOCK_IS_A_CALL;  // KICKOS_CLOCK_USER is not set for the chip
//       void wire_second(struct kos_spi_bus&);  // gives an open bus the chip select 1 where its row has one alone
//   };

#ifndef KICKOS_TESTS_UNIT_COMMON_SPI_CONTRACT_H
#define KICKOS_TESTS_UNIT_COMMON_SPI_CONTRACT_H

#include <spi_host.h>

#include "../drvbringup/window_fake.h"

#include <iterator>
#include <string>
#include <type_traits>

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
        cfg.event.notification = NOTE;
        cfg.event.bits = 1u << bit;
        return cfg;
    }

    inline kos_monotonic_t in_ms(int64_t ms)
    {
        return kos_after(kos_monotonic_now(), kos_ms(ms));
    }

    inline int32_t send(struct kos_spi_device* d, std::vector<uint8_t>& buf, kos_monotonic_t until = KOS_NEVER)
    {
        return kos_spi_transfer(d, buf.data(), buf.data(), static_cast<uint32_t>(buf.size()), until);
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
            int32_t const rc = kos_spi_device_open(&device, &bus, &cfg);
            if (rc != 0)
            {
                return rc;
            }
            return static_cast<int32_t>(device.hz); // the rate, for the cases to check
        }

        int32_t device_rc(struct kos_spi_device_config const& cfg)
        {
            struct kos_spi_device d;
            int32_t const rc = kos_spi_device_open(&d, &bus, &cfg);
            if (rc != 0)
            {
                return rc;
            }
            return static_cast<int32_t>(d.hz);
        }

        // A transfer of `n` bytes that must succeed, whole and in order.
        void exchange(size_t n, uint8_t first)
        {
            std::vector<uint8_t> buf = pattern(n, first);
            std::vector<uint8_t> const sent = buf;
            part().wire.clear();
            ASSERT_EQ(send(&device, buf), 0);
            EXPECT_EQ(buf, complement(sent));
            ASSERT_EQ(part().wire.size(), n);
            if (part().shifting and part().enabled())
            {
                advance(part().idle_at); // inside a transaction the last frame may end after the transfer
            }
            for (size_t i = 0; i < n; i++)
            {
                EXPECT_EQ(part().wire[i].data, sent[i]) << "byte " << i;
                EXPECT_TRUE(part().wire[i].whole) << "the block stopped ahead of the last edge of byte " << i;
            }
        }

        // An exchange after a transfer that failed. The block may first clock out what it kept, with the chip
        // select released.
        void exchange_alone(size_t n, uint8_t first)
        {
            part().wire.clear();
            std::vector<uint8_t> buf = pattern(n, first);
            std::vector<uint8_t> const sent = buf;
            ASSERT_EQ(send(&device, buf), 0);
            EXPECT_EQ(buf, complement(sent)) << "the transfer reads its own bytes";
            std::vector<uint8_t> selected;
            for (Frame const& f : part().wire)
            {
                if (f.selected)
                {
                    selected.push_back(static_cast<uint8_t>(f.data));
                }
            }
            EXPECT_EQ(selected, sent) << "the device saw its own bytes";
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
            if (bits != 0u and (bits < TypeParam::BITS_MIN or bits > 8u))
            {
                EXPECT_EQ(rc, -KOS_ENOTSUP) << int{bits};
                continue;
            }
            ASSERT_EQ(rc, 0) << int{bits};
            uint32_t width = 8u;
            if (bits != 0u)
            {
                width = bits;
            }
            this->part().wire.clear();
            std::vector<uint8_t> buf = {0x05u};
            ASSERT_EQ(send(&d, buf), 0);
            EXPECT_EQ(this->part().wire[0].bits, width);
            EXPECT_EQ(buf[0], static_cast<uint8_t>(~0x05u & ((1u << width) - 1u)));
        }
    }

    TYPED_TEST_P(SpiContract, what_the_part_or_the_board_lacks_is_refused)
    {
        struct kos_spi_device_config cfg = config_of(1000000u, KOS_BUS_MODE_LSB_FIRST);
        int32_t reversed = -KOS_ENOTSUP;
        if (TypeParam::LSB_FIRST)
        {
            reversed = TypeParam::MEGAHERTZ;
        }
        EXPECT_EQ(this->device_rc(cfg), reversed) << "least significant bit first";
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
                for (size_t n = 1u; n <= static_cast<size_t>(KOS_SPI_SERVED_LEN_MAX); n++)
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

    // A length on each side of what fills half the FIFO, as the engines clock them differently.
    TYPED_TEST_P(SpiContract, either_buffer_may_be_missing_or_apart)
    {
        for (size_t n : {3u, 13u})
        {
            std::vector<uint8_t> const sent = pattern(n, 3u);
            uint32_t const len = static_cast<uint32_t>(n);
            auto const out = [&]() {
                std::vector<uint8_t> bytes;
                for (Frame const& f : this->part().wire)
                {
                    bytes.push_back(static_cast<uint8_t>(f.data));
                }
                this->part().wire.clear();
                return bytes;
            };
            this->part().wire.clear();
            std::vector<uint8_t> got(n);
            ASSERT_EQ(kos_spi_transfer(&this->device, sent.data(), got.data(), len, KOS_NEVER), 0);
            EXPECT_EQ(got, complement(sent));
            EXPECT_EQ(out(), sent);
            ASSERT_EQ(kos_spi_transfer(&this->device, nullptr, got.data(), len, KOS_NEVER), 0);
            EXPECT_EQ(got, std::vector<uint8_t>(n, 0xFFu)) << "the complement of the zeros sent";
            EXPECT_EQ(out(), std::vector<uint8_t>(n));
            ASSERT_EQ(kos_spi_transfer(&this->device, sent.data(), nullptr, len, KOS_NEVER), 0);
            EXPECT_EQ(out(), sent);
        }
        this->exchange(9u, 1u);
    }

    TYPED_TEST_P(SpiContract, a_transfer_of_more_bytes_than_sixteen_bits_count_is_one_bracket)
    {
        ASSERT_GT(this->open_device(TypeParam::FAST_HZ), 0);
        g_edges.clear();
        this->exchange(70001u, 1u);
        EXPECT_EQ(g_edges.size(), 2u);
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
            EXPECT_TRUE(this->part().stopped());

            this->part().clock_dead = false;
            this->exchange_alone(6u, 0x20u);
        }
    }

    TYPED_TEST_P(SpiContract, a_driver_opened_after_one_that_died_in_a_transfer_reads_its_own_bytes)
    {
        std::vector<uint8_t> lost = pattern(60u, 0x80u);
        g_dies_at = g_now + 200000;
        EXPECT_THROW((void)send(&this->device, lost), Death);
        ASSERT_TRUE(g_selected);

        ASSERT_EQ(this->open_bus(), 0);
        EXPECT_FALSE(g_selected);
        EXPECT_FALSE(this->part().busy()) << "the frames it left are out, or gone";
        ASSERT_GT(this->open_device(1000000u), 0);
        this->exchange(9u, 1u);
    }

    TYPED_TEST_P(SpiContract, the_longest_transfer_completes_at_the_slowest_clock)
    {
        int32_t const rate = this->open_device(TypeParam::SLOW_HZ);
        ASSERT_GT(rate, 0);
        int64_t const began = g_now;
        this->exchange(KOS_SPI_SERVED_LEN_MAX, 1u);
        EXPECT_GE(g_now - began, int64_t{KOS_SPI_SERVED_LEN_MAX} * 8 * 1000000000 / (rate + 1));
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

    TYPED_TEST_P(SpiContract, a_transfer_running_at_its_deadline_stops_there)
    {
        ASSERT_GT(this->open_device(TypeParam::SLOW_HZ), 0);
        for (bool const inside : {false, true})
        {
            for (size_t n : {size_t{3u}, size_t{40u}})
            {
                g_edges.clear();
                kos_monotonic_t const until = in_ms(5);
                std::vector<uint8_t> buf = pattern(n, 1u);
                if (inside)
                {
                    ASSERT_EQ(kos_spi_begin(&this->device, until), 0);
                    EXPECT_EQ(send(&this->device, buf), -KOS_ETIMEDOUT) << "the deadline of the transaction, " << n;
                }
                else
                {
                    EXPECT_EQ(send(&this->device, buf, until), -KOS_ETIMEDOUT) << n;
                }
                EXPECT_GE(g_now, until.ns);
                EXPECT_LT(g_now, until.ns + TypeParam::STOP_NS);
                EXPECT_TRUE(this->part().stopped());
                EXPECT_FALSE(this->part().interrupts());
                EXPECT_FALSE(g_selected);
                EXPECT_EQ(g_edges.size(), 2u);
                if (inside)
                {
                    EXPECT_EQ(send(&this->device, buf), -KOS_ETIMEDOUT);
                    EXPECT_EQ(kos_spi_end(&this->device), -KOS_ETIMEDOUT);
                    EXPECT_EQ(g_edges.size(), 2u);
                }
                this->exchange_alone(4u, 2u);
            }
        }
    }

    // On a bus faster than the thread the line is up at every wait, and none expires.
    TYPED_TEST_P(SpiContract, bytes_that_keep_coming_do_not_put_the_deadline_off)
    {
        kos_monotonic_t const until = in_ms(5);
        g_clock_cost = 200000; // more than a FIFO's worth
        std::vector<uint8_t> buf = pattern(20000u, 1u);
        EXPECT_EQ(send(&this->device, buf, until), -KOS_ETIMEDOUT);
        EXPECT_GE(g_now, until.ns);
        EXPECT_LT(g_now, until.ns + 1000000);
        g_clock_cost = 0;
        this->exchange_alone(4u, 2u);
    }

    // A controller that stopped is told from a deadline, whichever of the two comes first.
    TYPED_TEST_P(SpiContract, a_dead_controller_is_eio_only_ahead_of_the_deadline)
    {
        this->part().clock_dead = true;
        std::vector<uint8_t> buf = pattern(9u, 1u);
        EXPECT_EQ(send(&this->device, buf, in_ms(1)), -KOS_ETIMEDOUT);
        EXPECT_FALSE(g_selected);
        EXPECT_EQ(send(&this->device, buf, in_ms(900)), -KOS_EIO);
        this->part().clock_dead = false;
        this->exchange_alone(4u, 2u);
    }

    TYPED_TEST_P(SpiContract, a_chip_select_is_found_by_its_name_in_the_board_file)
    {
        uint8_t cs = 7u;
        ASSERT_EQ(kos_spi_cs_find(&this->bus, TypeParam::SELECT, &cs), 0);
        EXPECT_EQ(cs, 0u);
        EXPECT_EQ(kos_spi_cs_find(&this->bus, "lost", &cs), -KOS_ENOENT);
        EXPECT_EQ(cs, KOS_SPI_CS_NONE);
        struct kos_spi_bus second;
        struct kos_spi_bus_config const cfg = bus_config(1u);
        ASSERT_EQ(kos_spi_bus_open_window(&second, TypeParam::OTHER_PLACE, nullptr, &cfg), 0);
        EXPECT_EQ(kos_spi_cs_find(&second, TypeParam::SELECT, &cs), -KOS_ENOENT) << "a bus no board row wires";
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
        EXPECT_EQ(send(&this->device, buf), 0);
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
        g_dies_at = g_now + 200000;
        EXPECT_THROW((void)send(&this->device, lost), Death);
        ASSERT_TRUE(g_selected);
        g_disabled.clear();
        ASSERT_EQ(kos_spi_bus_close(&this->bus), 0);
        EXPECT_TRUE(this->part().stopped());
        EXPECT_FALSE(this->part().interrupts());
        EXPECT_FALSE(g_selected);
        EXPECT_EQ(g_disabled, std::vector<uint32_t>{TypeParam::PLACE});

        EXPECT_EQ(kos_spi_bus_close(&this->bus), 0);
        EXPECT_EQ(g_disabled.size(), 1u);
        std::vector<uint8_t> buf = {1u};
        EXPECT_EQ(send(&this->device, buf), -KOS_EBADF);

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
        EXPECT_EQ(kos_spi_bus_open(&this->bus, "/dev/spi1", &good), -KOS_ENOENT) << "no such row";
        EXPECT_EQ(this->bus.regs, 0u);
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

    template <typename Bench>
    class SpiPaced : public SpiContract<Bench>
    {
    };

    TYPED_TEST_SUITE_P(SpiPaced);

    TYPED_TEST_P(SpiPaced, a_silent_line_ends_the_transfer_with_eio_and_the_next_one_works)
    {
        for (size_t n : {4u, 8u, 9u, uint32_t{KOS_SPI_SERVED_LEN_MAX}})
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
            EXPECT_FALSE(g_edges[1].enabled) << "ahead of the chip select's rise, " << n;
            EXPECT_FALSE(g_selected) << "and the chip select released";

            this->part().line_dead = false;
            this->exchange(n, 0x40u);
        }
    }

    TYPED_TEST_P(SpiPaced, an_interrupt_that_races_the_expiry_is_progress)
    {
        g_late_events = 2u;
        this->exchange(30u, 5u);
        EXPECT_EQ(g_late_events, 0u);
        EXPECT_EQ(g_banked, 0u) << "no late bit is left";
    }

    TYPED_TEST_P(SpiPaced, a_cancel_told_by_the_look_after_an_expiry_is_not_eio)
    {
        this->part().line_dead = true;
        g_cancel_a_poll = true;
        std::vector<uint8_t> buf = pattern(9u, 1u);
        EXPECT_EQ(send(&this->device, buf), -KOS_ECANCELED);
        EXPECT_FALSE(g_selected);
        next_thread();
        this->part().line_dead = false;
        this->exchange_alone(4u, 2u);
    }

    TYPED_TEST_P(SpiPaced, a_wake_with_nothing_received_is_waited_out)
    {
        g_spurious = 5u;
        this->exchange(30u, 9u);
        g_spurious = 5u;
        this->exchange(4u, 9u);
    }

    TYPED_TEST_P(SpiPaced, wakes_with_nothing_received_do_not_put_the_bound_off)
    {
        this->part().line_dead = true;
        g_spurious = 1000000u;
        int64_t const began = g_now;
        std::vector<uint8_t> buf = pattern(4u, 1u);
        this->part().clock_dead = true;
        EXPECT_EQ(send(&this->device, buf), -KOS_EIO);
        EXPECT_LE(g_now - began, this->stall_ns() + 1000) << "one wake of 1 us past it";
    }

    TYPED_TEST_P(SpiPaced, two_buses_run_at_once_each_on_its_own_profile)
    {
        struct kos_spi_bus second;
        struct kos_spi_bus_config const cfg = bus_config(1u);
        ASSERT_EQ(kos_spi_bus_open_window(&second, TypeParam::OTHER_PLACE, nullptr, &cfg), 0);
        struct kos_spi_device_config const dcfg = config_of(4000000u, MODE_CPOL | MODE_CPHA, KOS_SPI_CS_NONE);
        struct kos_spi_device other;
        ASSERT_EQ(kos_spi_device_open(&other, &second, &dcfg), 0);
        ASSERT_GT(other.hz, 3000000u);

        std::vector<uint8_t> inner = pattern(50u, 0xA0u);
        std::vector<uint8_t> const inner_sent = inner;
        g_during_wait = [&]() { EXPECT_EQ(send(&other, inner), 0); };
        this->exchange(100u, 0x30u);
        EXPECT_EQ(inner, complement(inner_sent));
        ASSERT_EQ(g_parts[1]->wire.size(), 50u);
        EXPECT_TRUE(g_parts[1]->wire[0].cpol and g_parts[1]->wire[0].cpha);
        EXPECT_FALSE(this->part().wire[99].cpol or this->part().wire[99].cpha);

        ASSERT_EQ(kos_spi_bus_close(&second), 0);
        this->exchange(10u, 0x31u);
        struct kos_spi_device_config const wired = config_of(4000000u);
        EXPECT_EQ(kos_spi_device_open(&other, &second, &wired), -KOS_EBADF) << "closed";
    }

    TYPED_TEST_P(SpiPaced, a_bus_with_no_event_to_wait_for_is_refused)
    {
        struct kos_spi_bus_config const deaf = {};
        EXPECT_EQ(kos_spi_bus_open(&this->bus, "/dev/spi0", &deaf), -KOS_EACCES);
        EXPECT_EQ(this->bus.regs, 0u);
    }

    // A bus whose chip selects are those of `Row`, its first and `pin`.
    template <typename Row>
    void add_chip_select(struct kos_spi_bus& bus, kos_pin_t pin)
    {
        static Row row;
        static std::remove_cv_t<std::remove_pointer_t<decltype(row.chip_selects)>> selects[2];
        row = *static_cast<Row const*>(bus.board);
        selects[0] = row.chip_selects[0];
        selects[1] = selects[0];
        selects[1].pin = pin;
        row.chip_selects = selects;
        row.chip_select_count = 2u;
        bus.board = &row;
    }

    // A thread is ended at each of its waits, system calls, clock reads and stores in turn, and another one goes on
    // with the bus.
    template <typename Bench>
    class SpiLeftover : public ::testing::Test
    {
    protected:
        enum Way
        {
            SHORT,
            LONG,
            TRANSACTION,
            TRANSACTION_TOO_LATE, // for its second transfer
            TRANSFER_TOO_LATE,    // the second of a transaction that has time left
            WAYS
        };
        static constexpr uint32_t CALLS_MAX = 2000u;
        static constexpr uint8_t FRESH = 0xEEu; // a byte no other transfer sends
        static constexpr int64_t GAP_NS = 10000000; // what the controller still holds is out by then

        Bench bench;
        struct kos_spi_bus bus = {};
        struct kos_spi_device device[2] = {};
        size_t edges = 0u; // those of the thread that ended
        bool inside = false; // it ended inside a transfer of its transaction

        Part& part()
        {
            return *g_parts[0];
        }

        void bring_up()
        {
            reset_host();
            g_clock_is_a_call = Bench::CLOCK_IS_A_CALL;
            kickos::test::g_on_window_call = []() { (void)enter(Call::RETURNS); };
            bench = Bench();
            bench.power_on();
            struct kos_spi_bus_config const cfg = bus_config(0u);
            ASSERT_EQ(kos_spi_bus_open(&bus, "/dev/spi0", &cfg), 0);
            bench.wire_second(bus);
            for (uint8_t cs = 0u; cs < 2u; cs++)
            {
                struct kos_spi_device_config const dcfg = config_of(Bench::LEFTOVER_HZ, 0u, cs);
                ASSERT_EQ(kos_spi_device_open(&device[cs], &bus, &dcfg), 0);
            }
        }

        // Under a deadline, without which a polled engine reads no clock.
        static kos_monotonic_t later()
        {
            return {g_now + 500000000};
        }

        int32_t use(Way way)
        {
            std::vector<uint8_t> few = pattern(3u, 0x10u);
            std::vector<uint8_t> many = pattern(40u, 0x20u);
            if (way == SHORT)
            {
                return send(&device[0], few, later());
            }
            if (way == LONG)
            {
                return send(&device[0], many, later());
            }
            kos_monotonic_t until = later();
            if (way == TRANSACTION_TOO_LATE)
            {
                until.ns = g_now + 1000000;
            }
            int32_t rc = kos_spi_begin(&device[0], until);
            if (rc != 0)
            {
                return rc;
            }
            inside = true;
            rc = send(&device[0], few);
            inside = false;
            kos_monotonic_t second = KOS_NEVER;
            if (way == TRANSACTION_TOO_LATE)
            {
                advance(until.ns);
            }
            if (way == TRANSFER_TOO_LATE)
            {
                second.ns = g_now;
            }
            if (rc == 0)
            {
                inside = true;
                rc = send(&device[0], many, second);
                inside = false;
            }
            int32_t const ended = kos_spi_end(&device[0]);
            if (rc == 0)
            {
                return ended;
            }
            return rc;
        }

        // Runs the thread that ends `how` after so many of them, then `gap_ns` with no thread on the bus. False where
        // it was through before.
        bool end_a_thread(Way way, End how, uint32_t calls, int64_t gap_ns)
        {
            bring_up();
            g_end = how;
            g_calls_left = calls;
            inside = false;
            bool dead = false;
            int32_t rc = 0;
            try
            {
                rc = use(way);
            }
            catch (Death const&)
            {
                dead = true;
            }
            bool const ended = dead or g_cancelled;
            bool const told = g_told and not dead;
            next_thread();
            advance(g_now + gap_ns);
            if (told)
            {
                EXPECT_EQ(rc, -KOS_ECANCELED);
                EXPECT_EQ(bus.held, nullptr);
                // The USIC ends the word in its shifter first.
                EXPECT_TRUE(gap_ns == 0 or not(g_selected or g_second)) << "left selected by a thread that was told";
            }
            part().wire.clear();
            edges = g_edges.size();
            g_both_selected = false;
            return ended;
        }

        // A transfer to chip select `cs` of which each device sees what it owes to see.
        void exchange(uint8_t cs)
        {
            std::vector<uint8_t> buf = pattern(9u, static_cast<uint8_t>(0xC0u + cs));
            std::vector<uint8_t> const sent = buf;
            EXPECT_EQ(send(&device[cs], buf), 0);
            EXPECT_EQ(buf, complement(sent)) << "the transfer reads its own bytes";
            if (part().shifting and part().enabled())
            {
                advance(part().idle_at);
            }
            std::vector<uint8_t> seen[2];
            for (Frame const& f : part().wire)
            {
                if (f.selected)
                {
                    seen[0].push_back(static_cast<uint8_t>(f.data));
                }
                if (f.second)
                {
                    seen[1].push_back(static_cast<uint8_t>(f.data));
                }
                EXPECT_TRUE(f.whole or not(f.selected or f.second)) << "a byte cut short";
            }
            EXPECT_EQ(seen[cs], sent) << "the device sees its own bytes";
            EXPECT_TRUE(seen[1u - cs].empty()) << "and the other one none";
            EXPECT_FALSE(g_both_selected);
            uint32_t falls = 0u;
            for (size_t i = edges; i < g_edges.size(); i++)
            {
                if (g_edges[i].asserted)
                {
                    falls++;
                    EXPECT_EQ(g_edges[i].second, cs == 1u);
                    EXPECT_FALSE(g_edges[i].busy) << "selected in the middle of an old byte";
                }
            }
            EXPECT_EQ(falls, 1u) << "a frame of its own";
            EXPECT_FALSE(g_selected or g_second);
            part().wire.clear();
            edges = g_edges.size();
        }

        // Calls `next` for each way a thread can end on the bus, with the bus as it left it.
        template <typename Next>
        void after_each_end(Next next)
        {
            for (int way = 0; way < WAYS; way++)
            {
                for (End how : {End::SLAIN, End::CANCELLED, End::CANCELLED_LATE})
                {
                    for (int64_t gap_ns : {int64_t{0}, GAP_NS})
                    {
                        for (uint32_t calls = 0u;; calls++)
                        {
                            SCOPED_TRACE("way " + std::to_string(way) + ", end " + std::to_string(static_cast<int>(how))
                                         + " after " + std::to_string(calls) + " calls, gap "
                                         + std::to_string(gap_ns));
                            ASSERT_LT(calls, CALLS_MAX);
                            if (not end_a_thread(static_cast<Way>(way), how, calls, gap_ns))
                            {
                                break;
                            }
                            next();
                            if (this->HasFailure())
                            {
                                return;
                            }
                        }
                    }
                }
            }
        }

        // Ends the transaction a thread that is gone left open.
        void end_what_is_held()
        {
            if (bus.held == nullptr)
            {
                return;
            }
            EXPECT_EQ(kos_spi_begin(&device[1], KOS_NEVER), -KOS_EDEADLK);
            EXPECT_EQ(kos_spi_bus_close(&bus), -KOS_EBUSY);
            (void)kos_spi_end(&device[0]);
            EXPECT_EQ(bus.held, nullptr);
            // The USIC ends the word in its shifter first.
            EXPECT_TRUE(part().shifting or not(g_selected or g_second));
        }
    };

    TYPED_TEST_SUITE_P(SpiLeftover);

    TYPED_TEST_P(SpiLeftover, the_next_transfer_to_the_other_device_is_alone_on_the_wire)
    {
        this->after_each_end([this]() {
            this->end_what_is_held();
            this->exchange(1u);
            this->exchange(0u);
        });
    }

    TYPED_TEST_P(SpiLeftover, the_next_transfer_to_the_same_device_is_a_frame_of_its_own)
    {
        this->after_each_end([this]() {
            this->end_what_is_held();
            this->exchange(0u);
            this->exchange(1u);
        });
    }

    TYPED_TEST_P(SpiLeftover, a_close_leaves_every_chip_select_released)
    {
        this->after_each_end([this]() {
            this->end_what_is_held();
            EXPECT_EQ(kos_spi_bus_close(&this->bus), 0);
            EXPECT_FALSE(g_selected or g_second);
            EXPECT_TRUE(this->part().stopped());
            EXPECT_FALSE(this->part().interrupts());
        });
    }

    // The device saw a part of the command: the rest must not reach it as a new one.
    TYPED_TEST_P(SpiLeftover, a_transaction_goes_on_only_where_no_transfer_was_cut_short)
    {
        this->after_each_end([this]() {
            if (this->bus.held == nullptr)
            {
                return;
            }
            std::vector<uint8_t> buf(5u, this->FRESH);
            int32_t const rc = send(&this->device[0], buf);
            if (this->inside)
            {
                EXPECT_EQ(rc, -KOS_ECANCELED);
            }
            size_t seen = 0u;
            for (Frame const& f : this->part().wire)
            {
                if (f.data == this->FRESH)
                {
                    seen++;
                    EXPECT_TRUE(f.selected);
                }
            }
            if (rc == 0)
            {
                EXPECT_EQ(seen, buf.size());
                EXPECT_EQ(buf, complement(std::vector<uint8_t>(5u, this->FRESH)));
            }
            else
            {
                EXPECT_TRUE(this->inside or rc == -KOS_ETIMEDOUT) << rc;
                EXPECT_EQ(seen, 0u);
            }
            EXPECT_EQ(kos_spi_end(&this->device[0]), rc);
            this->part().wire.clear();
            this->edges = g_edges.size();
            this->exchange(1u);
        });
    }

    REGISTER_TYPED_TEST_SUITE_P(
        SpiContract, a_transfer_runs_at_the_rate_its_open_reported, each_mode_and_frame_size_reaches_the_wire,
        what_the_part_or_the_board_lacks_is_refused, every_length_arrives_whole_in_order_in_one_chip_select_bracket,
        the_clock_idles_at_the_device_s_level_before_its_chip_select_falls, either_buffer_may_be_missing_or_apart,
        a_transfer_of_more_bytes_than_sixteen_bits_count_is_one_bracket,
        a_block_whose_clock_stops_is_eio_and_what_it_kept_reaches_no_device,
        a_driver_opened_after_one_that_died_in_a_transfer_reads_its_own_bytes,
        the_longest_transfer_completes_at_the_slowest_clock,
        a_transaction_is_one_chip_select_bracket_around_its_transfers,
        a_transaction_s_deadline_between_two_transfers_clocks_nothing_more,
        a_transfer_running_at_its_deadline_stops_there, bytes_that_keep_coming_do_not_put_the_deadline_off,
        a_dead_controller_is_eio_only_ahead_of_the_deadline, a_chip_select_is_found_by_its_name_in_the_board_file,
        a_stall_inside_a_transaction_ends_it, the_guard_releases_at_the_end_of_its_scope_and_once,
        a_bus_no_board_row_wires_has_no_chip_select, close_stops_the_block_releases_the_chip_select_and_is_idempotent,
        the_open_routes_the_board_s_pins_with_the_chip_select_first, a_refused_open_leaves_the_bus_closed);

    REGISTER_TYPED_TEST_SUITE_P(
        SpiPaced, a_silent_line_ends_the_transfer_with_eio_and_the_next_one_works,
        an_interrupt_that_races_the_expiry_is_progress, a_cancel_told_by_the_look_after_an_expiry_is_not_eio, a_wake_with_nothing_received_is_waited_out,
        wakes_with_nothing_received_do_not_put_the_bound_off, two_buses_run_at_once_each_on_its_own_profile,
        a_bus_with_no_event_to_wait_for_is_refused);

    REGISTER_TYPED_TEST_SUITE_P(SpiLeftover, the_next_transfer_to_the_other_device_is_alone_on_the_wire,
                                the_next_transfer_to_the_same_device_is_a_frame_of_its_own,
                                a_close_leaves_every_chip_select_released,
                                a_transaction_goes_on_only_where_no_transfer_was_cut_short);
}

#endif
