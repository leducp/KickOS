// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What every engine of the I2C class <kickos/driver/i2c.h> owes its caller, as one typed suite
// run against each engine over a register model of its controller driving an i2c::Wire. An
// engine's test instantiates it with a bench:
//
//   struct Bench
//   {
//       // What the class leaves to a controller: it clocks SCL alone and reads both lines, it sends
//       // an address with no byte behind it, it places a NACK exactly.
//       static constexpr bool RECOVERS_LINES, SENDS_ADDRESS_ALONE, PLACES_NACK;
//       void power_on();                    // a controller out of reset, its grants held
//       kickos::test::i2c::Wire& wire();
//       int32_t open(struct kos_i2c_bus*);  // kos_i2c_bus_open on its bus, with its lines
//       int64_t now();                      // the clock, without moving it
//       uint32_t accesses();                // its register reads and writes so far
//       void preempt_after(uint32_t bytes, int64_t ns); // the driver thread loses the CPU
//                                           // right after it hands the controller that byte
//       void late_reader(uint32_t reads, int64_t ns);   // and right after it takes that byte
//                                           // from the controller, a dummy read counted
//       void allow_endless_park();          // the caller gives KOS_NEVER; else such a park is a
//                                           // violation
//       void cancel_after(uint32_t waits);  // a wait after so many is answered -KOS_ECANCELED, as is
//                                           // one that nothing else would end. Any system call after
//                                           // that is a failure of the test
//       void kill_after(uint32_t waits);    // a wait after so many ends the thread: it throws Killed
//       bool cancelled();                   // whether that wait came
//       void next_thread();                 // the calls to come are another thread's
//       int64_t open_wait_ns();             // the waiting its header bounds an open by
//       int64_t close_wait_ns();            // a close by
//       int64_t cleanup_ns(struct kos_i2c_device const&); // and a transfer past `until`
//       int64_t byte_ns(struct kos_i2c_device const&);    // one byte at the device's rate
//       std::vector<std::string> const& violations();     // what its controller forbids
//   };

#ifndef KICKOS_TESTS_UNIT_COMMON_I2C_CONTRACT_H
#define KICKOS_TESTS_UNIT_COMMON_I2C_CONTRACT_H

#include <i2c_wire.h>

#include <kickos/driver/i2c.h>
#include <kickos/sys/errno.h>

#include <gtest/gtest.h>

#include <stdint.h>

#include <algorithm>
#include <string>
#include <vector>

namespace kickos::test::i2c
{
    constexpr uint16_t HERE = 0x50u;
    constexpr uint16_t NOWHERE = 0x51u;
    constexpr uint16_t WIDE = 0x2A5u;
    constexpr int64_t BUDGET_NS = 20000000;
    // The clock samples a bound's own polling takes.
    constexpr int64_t SAMPLE_NS = 1000;

    struct Killed
    {
    };

    template <typename Bench>
    class I2cContract : public ::testing::Test
    {
    protected:
        Bench bench;
        struct kos_i2c_bus bus = {};
        struct kos_i2c_device device = {};
        uint32_t xferred = 77u;

        Wire& wire() { return bench.wire(); }

        void TearDown() override { expect_no_violation(); }

        void expect_no_violation()
        {
            for (std::string const& what : bench.violations())
            {
                ADD_FAILURE() << "the controller forbids: " << what;
            }
        }

        // A fresh controller with one device at HERE that acknowledges `acks` payload bytes of
        // a write, opened, and a handle on `addr`.
        void bring_up(uint16_t addr = HERE, uint32_t acks = NO_LIMIT)
        {
            expect_no_violation(); // of the round before, whose record goes
            bench.power_on();
            Target here;
            here.addr = HERE;
            here.acks = acks;
            wire().targets.push_back(here);
            Target wide;
            wide.addr = WIDE;
            wide.ten_bit = true;
            wide.reply = {0x77u, 0x88u};
            wire().targets.push_back(wide);
            ASSERT_EQ(bench.open(&bus), 0);
            open_device(addr);
            wire().log.clear();
        }

        void open_device(uint16_t addr)
        {
            struct kos_i2c_device_config cfg = {};
            cfg.hz = 100000u;
            cfg.addr = addr;
            if (addr > 0x7Fu)
            {
                cfg.mode = KOS_BUS_ADDR_10BIT;
            }
            ASSERT_EQ(kos_i2c_device_open(&device, &bus, &cfg), 0);
        }

        kos_monotonic_t soon()
        {
            return kos_monotonic_t{bench.now() + BUDGET_NS};
        }

        int32_t write(unsigned char* buf, uint32_t n)
        {
            struct kos_bus_seg seg = {};
            seg.len = static_cast<uint16_t>(n);
            seg.flags = KOS_BUS_SEG_STOP;
            xferred = 77u;
            return kos_i2c_transfer(&device, &seg, 1u, buf, n, soon(), &xferred);
        }

        int32_t read(unsigned char* buf, uint32_t n)
        {
            struct kos_bus_seg seg = {};
            seg.len = static_cast<uint16_t>(n);
            seg.flags = KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP;
            xferred = 77u;
            return kos_i2c_transfer(&device, &seg, 1u, buf, n, soon(), &xferred);
        }

        int32_t transfer(struct kos_bus_seg const* seg, uint8_t nseg, unsigned char* buf, uint32_t len)
        {
            xferred = 77u;
            return kos_i2c_transfer(&device, seg, nseg, buf, len, soon(), &xferred);
        }

        // `xferred` after a NACK at `at`.
        void expect_nack_at(uint32_t at)
        {
            if (Bench::PLACES_NACK)
            {
                EXPECT_EQ(xferred, at);
            }
            else
            {
                EXPECT_LE(xferred, at);
            }
        }

        // The open of a held bus on a controller with no recovery: no line moves, and where the open
        // cannot see it, the first transfer does.
        void expect_no_recovery()
        {
            int32_t const opened = bench.open(&bus);
            EXPECT_EQ(wire().cycles, 0u);
            EXPECT_EQ(wire().log, "");
            if (opened != 0)
            {
                EXPECT_EQ(opened, -KOS_EBUSY);
                return;
            }
            open_device(HERE);
            unsigned char buf[1] = {0x01u};
            EXPECT_EQ(write(buf, 1u), -KOS_EBUSY);
            EXPECT_EQ(wire().log, "");
            EXPECT_EQ(kos_i2c_bus_close(&bus), 0);
        }

        bool ends_with_stop()
        {
            std::string const& log = wire().log;
            return not log.empty() and log.back() == 'P';
        }
    };

    TYPED_TEST_SUITE_P(I2cContract);

    TYPED_TEST_P(I2cContract, a_whole_write_reports_its_length)
    {
        this->bring_up();
        unsigned char buf[3] = {0x0Du, 0x01u, 0x02u};
        EXPECT_EQ(this->write(buf, 3u), 3);
        EXPECT_EQ(this->xferred, 3u);
        EXPECT_EQ(this->wire().log, "S A0+ 0D+ 01+ 02+ P");
        EXPECT_EQ(this->wire().targets[0].received, (std::vector<uint8_t>{0x0Du, 0x01u, 0x02u}));
    }

    TYPED_TEST_P(I2cContract, a_refused_data_byte_is_eio_at_its_position)
    {
        for (uint32_t n = 1u; n <= 5u; n++)
        {
            for (uint32_t refused = 0u; refused < n; refused++)
            {
                SCOPED_TRACE("a write of " + std::to_string(n) + " refused at " + std::to_string(refused));
                this->bring_up(HERE, refused);
                unsigned char buf[5] = {0x10u, 0x11u, 0x12u, 0x13u, 0x14u};
                EXPECT_EQ(this->write(buf, n), -KOS_EIO);
                this->expect_nack_at(refused);
                EXPECT_EQ(this->wire().targets[0].received.size(), refused);
                EXPECT_TRUE(this->ends_with_stop()) << this->wire().log;

                this->wire().targets[0].acks = NO_LIMIT;
                EXPECT_EQ(this->write(buf, 1u), 1) << "the bus is left usable";
            }
        }
    }

    TYPED_TEST_P(I2cContract, a_refused_byte_is_never_over_counted_by_a_late_driver)
    {
        for (uint32_t refused = 0u; refused < 4u; refused++)
        {
            // Handed bytes count the address byte too.
            for (uint32_t late_at = 1u; late_at <= 5u; late_at++)
            {
                SCOPED_TRACE("refused at " + std::to_string(refused) + ", late after byte "
                             + std::to_string(late_at));
                this->bring_up(HERE, refused);
                this->bench.preempt_after(late_at, 3 * this->bench.byte_ns(this->device));
                unsigned char buf[4] = {0x10u, 0x11u, 0x12u, 0x13u};
                EXPECT_EQ(this->write(buf, 4u), -KOS_EIO);
                this->expect_nack_at(refused);
                EXPECT_TRUE(this->ends_with_stop()) << this->wire().log;
            }
        }
    }

    TYPED_TEST_P(I2cContract, an_unanswered_address_is_enxio_with_nothing_counted)
    {
        this->bring_up(NOWHERE);
        unsigned char buf[3] = {0x01u, 0x02u, 0x03u};
        EXPECT_EQ(this->write(buf, 3u), -KOS_ENXIO);
        EXPECT_EQ(this->xferred, 0u);
        EXPECT_EQ(this->wire().log, "S A2- P");

        this->wire().log.clear();
        EXPECT_EQ(this->read(buf, 2u), -KOS_ENXIO);
        EXPECT_EQ(this->xferred, 0u);
        EXPECT_EQ(this->wire().log, "S A3- P");

        for (uint32_t late_at = 1u; late_at <= 2u; late_at++)
        {
            this->bring_up(NOWHERE);
            this->bench.preempt_after(late_at, 3 * this->bench.byte_ns(this->device));
            EXPECT_EQ(this->write(buf, 3u), -KOS_ENXIO) << "late after byte " << late_at;
            EXPECT_EQ(this->xferred, 0u);
        }
    }

    TYPED_TEST_P(I2cContract, a_nack_in_a_later_segment_counts_the_segments_before_it)
    {
        this->bring_up(HERE, 2u);
        unsigned char buf[5] = {0x0Du, 0x0Eu, 0x21u, 0x22u, 0x23u};
        struct kos_bus_seg seg[2] = {};
        seg[0].len = 2u;
        seg[1].len = 3u;
        seg[1].flags = KOS_BUS_SEG_STOP;
        EXPECT_EQ(kos_i2c_transfer(&this->device, seg, 2u, buf, 5u, this->soon(), &this->xferred), -KOS_EIO);
        this->expect_nack_at(4u); // the first segment whole, and two bytes of the second
        EXPECT_TRUE(this->ends_with_stop()) << this->wire().log;
    }

    TYPED_TEST_P(I2cContract, a_read_stores_every_byte_and_refuses_the_last)
    {
        this->bring_up();
        this->wire().targets[0].reply = {0x01u, 0x02u, 0x03u, 0x04u};
        unsigned char buf[4] = {};
        EXPECT_EQ(this->read(buf, 4u), 4);
        EXPECT_EQ(this->xferred, 4u);
        EXPECT_EQ(this->wire().log, "S A1+ 01+ 02+ 03+ 04- P");
        EXPECT_EQ(buf[0], 0x01u);
        EXPECT_EQ(buf[3], 0x04u);

        this->wire().log.clear();
        this->wire().targets[0].sent = 0u;
        EXPECT_EQ(this->read(buf, 1u), 1);
        EXPECT_EQ(this->wire().log, "S A1+ 01- P");
    }

    TYPED_TEST_P(I2cContract, a_write_then_a_read_join_with_a_repeated_start)
    {
        this->bring_up();
        this->wire().targets[0].reply = {0xC7u, 0x5Au};
        unsigned char buf[3] = {0x0Du, 0u, 0u};
        struct kos_bus_seg seg[2] = {};
        seg[0].len = 1u;
        seg[1].len = 2u;
        seg[1].flags = KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP;
        EXPECT_EQ(kos_i2c_transfer(&this->device, seg, 2u, buf, 3u, this->soon(), &this->xferred), 3);
        EXPECT_EQ(this->xferred, 3u);
        EXPECT_EQ(this->wire().log, "S A0+ 0D+ Sr A1+ C7+ 5A- P");
        EXPECT_EQ(buf[1], 0xC7u);
        EXPECT_EQ(buf[2], 0x5Au);
    }

    TYPED_TEST_P(I2cContract, a_list_may_carry_two_transactions)
    {
        this->bring_up();
        unsigned char buf[3] = {0x01u, 0x02u, 0x03u};
        struct kos_bus_seg seg[2] = {};
        seg[0].len = 1u;
        seg[0].flags = KOS_BUS_SEG_STOP;
        seg[1].len = 2u;
        seg[1].flags = KOS_BUS_SEG_STOP;
        EXPECT_EQ(kos_i2c_transfer(&this->device, seg, 2u, buf, 3u, this->soon(), &this->xferred), 3);
        EXPECT_EQ(this->wire().log, "S A0+ 01+ P S A0+ 02+ 03+ P");
    }

    TYPED_TEST_P(I2cContract, a_held_line_is_ebusy_at_once_with_nothing_sent)
    {
        for (int line = 0; line < 2; line++)
        {
            SCOPED_TRACE(line);
            this->bring_up();
            if (line == 0)
            {
                this->wire().stuck_until_pulses = this->wire().pulses + 100u;
            }
            else
            {
                this->wire().scl_stuck = true;
            }
            uint32_t const cycles = this->wire().cycles;
            int64_t const before = this->bench.now();
            unsigned char buf[2] = {0x01u, 0x02u};
            EXPECT_EQ(this->write(buf, 2u), -KOS_EBUSY);
            EXPECT_EQ(this->xferred, 0u);
            EXPECT_EQ(this->wire().cycles, cycles) << "a transfer runs no line recovery";
            EXPECT_EQ(this->wire().log, "") << "nothing goes out on a held line";
            EXPECT_LT(this->bench.now() - before, BUDGET_NS / 10) << "it does not wait on `until`";
        }
    }

    TYPED_TEST_P(I2cContract, back_to_back_transactions_meet_a_free_bus)
    {
        this->bring_up();
        unsigned char buf[2] = {0x01u, 0x02u};
        for (int i = 0; i < 3; i++)
        {
            EXPECT_EQ(this->write(buf, 2u), 2) << "transfer " << i;
        }
        this->wire().targets[0].reply = {0x01u, 0x02u, 0x03u, 0x04u};
        EXPECT_EQ(this->read(buf, 2u), 2);
        EXPECT_EQ(this->read(buf, 2u), 2);
        EXPECT_EQ(this->write(buf, 1u), 1);
    }

    TYPED_TEST_P(I2cContract, a_stretch_inside_until_is_waited_out)
    {
        this->bring_up();
        this->wire().targets[0].stretch_at = 1u;
        this->wire().targets[0].stretch_ns = BUDGET_NS / 4;
        unsigned char buf[3] = {0x01u, 0x02u, 0x03u};
        EXPECT_EQ(this->write(buf, 3u), 3);
        EXPECT_EQ(this->xferred, 3u);
    }

    // The limits of a served bus, KOS_I2C_SERVED_LEN_MAX and KOS_I2C_SERVED_DEADLINE_MAX_MS, are not an own one's.
    TYPED_TEST_P(I2cContract, an_own_bus_takes_the_longest_segment_with_no_deadline)
    {
        constexpr uint32_t LONGEST = UINT16_MAX;
        for (uint32_t const n : {uint32_t{KOS_I2C_SERVED_LEN_MAX} + 1u, 256u, LONGEST})
        {
            SCOPED_TRACE(n);
            this->bring_up();
            this->bench.allow_endless_park();
            std::vector<uint8_t> out(n);
            std::vector<uint8_t> back(n);
            for (uint32_t i = 0u; i < n; i++)
            {
                out[i] = static_cast<uint8_t>(i * 7u + (i >> 8));
                back[i] = static_cast<uint8_t>(i * 5u + (i >> 8) + 1u);
            }
            this->wire().targets[0].reply = back;
            std::vector<unsigned char> buf(out);
            buf.resize(2u * n);
            struct kos_bus_seg seg[2] = {};
            seg[0].len = static_cast<uint16_t>(n);
            seg[1].len = static_cast<uint16_t>(n);
            seg[1].flags = KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP;
            EXPECT_EQ(kos_i2c_transfer(&this->device, seg, 2u, buf.data(), 2u * n, KOS_NEVER, &this->xferred),
                      static_cast<int32_t>(2u * n));
            EXPECT_EQ(this->xferred, 2u * n);
            EXPECT_TRUE(this->wire().targets[0].received == out);
            EXPECT_TRUE(std::vector<uint8_t>(buf.begin() + n, buf.end()) == back);
            std::string const& log = this->wire().log;
            EXPECT_EQ(std::count(log.begin(), log.end(), '-'), 1) << "a byte ahead of the last is refused";
            EXPECT_TRUE(this->ends_with_stop());
        }
    }

    TYPED_TEST_P(I2cContract, an_own_bus_waits_out_a_stretch_of_seconds)
    {
        constexpr int64_t SERVED_NS = int64_t{KOS_I2C_SERVED_DEADLINE_MAX_MS} * 1000000;
        for (int never = 0; never < 2; never++)
        {
            SCOPED_TRACE(never);
            this->bring_up();
            Target& here = this->wire().targets[0];
            here.stretch_at = 1u;
            here.stretch_ns = 3 * SERVED_NS;
            kos_monotonic_t until = {this->bench.now() + 4 * SERVED_NS};
            if (never == 1)
            {
                this->bench.allow_endless_park();
                until = KOS_NEVER;
            }
            unsigned char buf[3] = {0x01u, 0x02u, 0x03u};
            struct kos_bus_seg seg = {};
            seg.len = 3u;
            seg.flags = KOS_BUS_SEG_STOP;
            EXPECT_EQ(kos_i2c_transfer(&this->device, &seg, 1u, buf, 3u, until, &this->xferred), 3);
            EXPECT_EQ(here.received.size(), 3u);
        }

        this->bring_up();
        this->wire().targets[0].stretch_at = 1u;
        this->wire().targets[0].stretch_ns = FOREVER_NS;
        int64_t const until = this->bench.now() + 2 * SERVED_NS;
        unsigned char buf[3] = {0x01u, 0x02u, 0x03u};
        struct kos_bus_seg seg = {};
        seg.len = 3u;
        seg.flags = KOS_BUS_SEG_STOP;
        EXPECT_EQ(kos_i2c_transfer(&this->device, &seg, 1u, buf, 3u, kos_monotonic_t{until}, &this->xferred),
                  -KOS_ETIMEDOUT);
        EXPECT_GE(this->bench.now(), until);
        EXPECT_LE(this->bench.now(), until + this->bench.cleanup_ns(this->device) + SAMPLE_NS)
            << "the cleanup does not grow with the deadline";
    }

    // Under KOS_NEVER a cancel is the only end of a wait for a device that holds the clock. Each wait of the
    // transfer is cancelled in turn, and with a deadline those of its cleanup too.
    TYPED_TEST_P(I2cContract, a_cancelled_wait_leaves_the_bus_to_the_next_thread)
    {
        constexpr uint32_t BYTES = 40u;
        enum
        {
            HEALTHY,
            HELD, // the device holds the clock for good at the fourth byte
            EXPIRES,
            HELD_AND_EXPIRES,
            WAYS
        };
        for (int way = 0; way < 2 * WAYS; way++)
        {
            bool const reads = way >= WAYS;
            bool const held = way % WAYS == HELD or way % WAYS == HELD_AND_EXPIRES;
            bool const expires = way % WAYS >= EXPIRES;
            bool ended = false;
            for (uint32_t served = 0u; not ended; served++)
            {
                SCOPED_TRACE("way " + std::to_string(way) + ", cancelled after " + std::to_string(served) + " waits");
                ASSERT_LT(served, 4u * BYTES);
                this->bring_up();
                Target& here = this->wire().targets[0];
                here.reply.assign(BYTES, 0xA5u);
                if (held)
                {
                    here.stretch_at = 3u;
                    here.stretch_ns = FOREVER_NS;
                }
                kos_monotonic_t until = KOS_NEVER;
                if (expires)
                {
                    until = kos_monotonic_t{this->bench.now() + 11 * this->bench.byte_ns(this->device) / 2};
                }
                else
                {
                    this->bench.allow_endless_park();
                }
                this->bench.cancel_after(served);
                unsigned char buf[BYTES] = {};
                struct kos_bus_seg seg = {};
                seg.len = BYTES;
                seg.flags = KOS_BUS_SEG_STOP;
                if (reads)
                {
                    seg.flags = KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP;
                }
                int32_t const rc =
                    kos_i2c_transfer(&this->device, &seg, 1u, buf, BYTES, until, &this->xferred);
                ended = not this->bench.cancelled() or (held and not expires and this->wire().scl_stuck);
                if (this->bench.cancelled())
                {
                    EXPECT_TRUE(rc == -KOS_ECANCELED or (expires and rc == -KOS_ETIMEDOUT)) << rc;
                }
                if (reads and rc < 0)
                {
                    EXPECT_LE(this->xferred, here.sent);
                }
                else if (rc < 0)
                {
                    EXPECT_LE(this->xferred, here.received.size());
                }

                this->bench.next_thread();
                buf[0] = 0x01u;
                if (this->wire().scl_stuck)
                {
                    EXPECT_EQ(this->write(buf, 1u), -KOS_EBUSY) << "the device still holds the clock";
                    this->wire().scl_stuck = false;
                }
                here.stretch_at = NO_LIMIT;
                size_t const taken = here.received.size();
                EXPECT_EQ(this->write(buf, 1u), 1) << this->wire().log;
                EXPECT_EQ(here.received.size(), taken + 1u) << "a byte of the abandoned transfer went out";
                EXPECT_TRUE(this->ends_with_stop()) << this->wire().log;
                this->expect_no_violation();
            }
        }
    }

    // A cancel that finds the thread between two waits ends it at the next one, with no cleanup, as a slay does.
    TYPED_TEST_P(I2cContract, the_next_transfer_recovers_what_a_dead_thread_left)
    {
        constexpr uint32_t BYTES = 40u;
        constexpr uint8_t OLD = 0x11u;
        constexpr uint8_t NEW = 0x5Au;
        for (int way = 0; way < 4; way++)
        {
            bool const reads = way % 2 == 1;
            bool const held = way >= 2; // the device holds the clock for good at the fourth byte
            bool died = true;
            for (uint32_t served = 0u; died; served++)
            {
                SCOPED_TRACE("way " + std::to_string(way) + ", dead after " + std::to_string(served) + " waits");
                ASSERT_LT(served, 4u * BYTES);
                this->bring_up();
                Target other;
                other.addr = NOWHERE;
                this->wire().targets.push_back(other);
                Target& here = this->wire().targets[0];
                here.reply.assign(BYTES, OLD);
                if (held)
                {
                    here.stretch_at = 3u;
                    here.stretch_ns = FOREVER_NS;
                }
                this->bench.kill_after(served);
                unsigned char buf[BYTES];
                std::fill(buf, buf + BYTES, OLD);
                died = false;
                try
                {
                    if (reads)
                    {
                        (void)this->read(buf, BYTES);
                    }
                    else
                    {
                        (void)this->write(buf, BYTES);
                    }
                }
                catch (Killed const&)
                {
                    died = true;
                }

                this->bench.next_thread();
                this->open_device(NOWHERE);
                buf[0] = NEW;
                if (this->wire().scl_stuck)
                {
                    EXPECT_EQ(this->write(buf, 1u), -KOS_EBUSY) << "the device still holds the clock";
                    this->wire().scl_stuck = false;
                }
                EXPECT_EQ(this->write(buf, 1u), 1) << this->wire().log;
                std::string const whole = "S A2+ 5A+ P";
                std::string const& log = this->wire().log;
                ASSERT_GE(log.size(), whole.size());
                EXPECT_EQ(log.substr(log.size() - whole.size()), whole) << log;
                EXPECT_EQ(this->wire().targets[2].received, (std::vector<uint8_t>{NEW}));
                EXPECT_EQ(std::count(here.received.begin(), here.received.end(), NEW), 0) << log;
                EXPECT_TRUE(this->wire().targets[1].received.empty()) << log;
                this->expect_no_violation();
            }
        }
    }

    TYPED_TEST_P(I2cContract, a_passed_deadline_is_etimedout_with_the_bus_untouched)
    {
        this->bring_up();
        uint32_t const accesses = this->bench.accesses();
        unsigned char buf[1] = {0x01u};
        struct kos_bus_seg seg = {};
        seg.len = 1u;
        seg.flags = KOS_BUS_SEG_STOP;
        for (kos_monotonic_t const until : {KOS_POLL, kos_monotonic_t{this->bench.now()}})
        {
            EXPECT_EQ(kos_i2c_transfer(&this->device, &seg, 1u, buf, 1u, until, &this->xferred), -KOS_ETIMEDOUT);
            EXPECT_EQ(this->xferred, 0u);
        }
        EXPECT_EQ(this->bench.accesses(), accesses);
    }

    TYPED_TEST_P(I2cContract, a_stretch_past_until_is_etimedout_and_clocks_no_recovery)
    {
        for (int direction = 0; direction < 2; direction++)
        {
            SCOPED_TRACE(direction);
            this->bring_up();
            this->wire().targets[0].stretch_at = 1u;
            this->wire().targets[0].stretch_ns = FOREVER_NS;
            this->wire().targets[0].reply = {0x01u, 0x02u, 0x03u};
            uint32_t const cycles = this->wire().cycles;
            int64_t const until = this->bench.now() + BUDGET_NS;
            unsigned char buf[3] = {0x01u, 0x02u, 0x03u};
            if (direction == 0)
            {
                EXPECT_EQ(this->write(buf, 3u), -KOS_ETIMEDOUT);
            }
            else
            {
                EXPECT_EQ(this->read(buf, 3u), -KOS_ETIMEDOUT);
            }
            EXPECT_LE(this->xferred, 1u) << "the stretched byte is unproven";
            EXPECT_GE(this->bench.now(), until);
            EXPECT_LE(this->bench.now(), until + this->bench.cleanup_ns(this->device) + SAMPLE_NS)
                << "past `until` by more than the engine's stated cleanup";
            EXPECT_EQ(this->wire().cycles, cycles) << "a transfer runs no line recovery";

            this->wire().log.clear();
            EXPECT_EQ(this->write(buf, 1u), -KOS_EBUSY);
            EXPECT_EQ(this->wire().log, "") << "the device still holds the clock";
        }
    }

    TYPED_TEST_P(I2cContract, a_deadline_passing_in_a_healthy_transfer_ends_in_a_stop)
    {
        for (int direction = 0; direction < 2; direction++)
        {
            SCOPED_TRACE(direction);
            this->bring_up();
            Target& here = this->wire().targets[0];
            here.reply = {0x01u, 0x02u, 0x03u, 0x04u, 0x05u, 0x06u, 0x07u, 0x08u};
            unsigned char buf[8] = {0x11u, 0x12u, 0x13u, 0x14u, 0x15u, 0x16u, 0x17u, 0x18u};
            struct kos_bus_seg seg = {};
            seg.len = 8u;
            seg.flags = KOS_BUS_SEG_STOP;
            if (direction == 1)
            {
                seg.flags = KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP;
            }
            int64_t const until = this->bench.now() + 7 * this->bench.byte_ns(this->device) / 2;
            uint32_t const cycles = this->wire().cycles;
            EXPECT_EQ(kos_i2c_transfer(&this->device, &seg, 1u, buf, 8u, kos_monotonic_t{until}, &this->xferred),
                      -KOS_ETIMEDOUT);
            EXPECT_TRUE(this->ends_with_stop()) << this->wire().log;
            EXPECT_LE(this->bench.now(), until + this->bench.cleanup_ns(this->device) + SAMPLE_NS)
                << "past `until` by more than the engine's stated cleanup";
            EXPECT_EQ(this->wire().cycles, cycles);
            EXPECT_LT(this->xferred, 8u);
            if (direction == 0)
            {
                EXPECT_LE(this->xferred, here.received.size());
            }
            else
            {
                EXPECT_LE(this->xferred, here.sent);
                for (uint32_t i = 0u; i < this->xferred; i++)
                {
                    EXPECT_EQ(buf[i], here.reply[i]) << "byte " << i;
                }
            }
            EXPECT_EQ(this->write(buf, 1u), 1) << "the bus is left usable";
        }
    }

    TYPED_TEST_P(I2cContract, lost_arbitration_is_eagain_with_a_lower_bound)
    {
        for (uint32_t lost_at = 0u; lost_at <= 3u; lost_at++)
        {
            SCOPED_TRACE(lost_at);
            this->bring_up();
            this->wire().lose_at = lost_at;
            unsigned char buf[4] = {0x01u, 0x02u, 0x03u, 0x04u};
            EXPECT_EQ(this->write(buf, 4u), -KOS_EAGAIN);
            uint32_t acknowledged = 0u;
            if (lost_at > 0u)
            {
                acknowledged = lost_at - 1u;
            }
            EXPECT_LE(this->xferred, acknowledged);
            EXPECT_FALSE(this->ends_with_stop()) << "the loser drives no STOP: " << this->wire().log;
        }
    }

    TYPED_TEST_P(I2cContract, probe_tells_present_from_absent_with_the_address_alone)
    {
        this->bring_up();
        EXPECT_EQ(kos_i2c_probe(&this->device, this->soon()), 1);
        if (TypeParam::SENDS_ADDRESS_ALONE)
        {
            EXPECT_EQ(this->wire().log, "S A0+ P");
        }
        else
        {
            EXPECT_EQ(this->wire().log, "S A1+ FF- P") << "a read of one byte";
        }

        this->bring_up(NOWHERE);
        EXPECT_EQ(kos_i2c_probe(&this->device, this->soon()), 0);
        EXPECT_TRUE(this->ends_with_stop()) << this->wire().log;

        this->wire().scl_stuck = true;
        EXPECT_EQ(kos_i2c_probe(&this->device, this->soon()), -KOS_EBUSY);
        EXPECT_EQ(kos_i2c_probe(nullptr, this->soon()), -KOS_EINVAL);
    }

    TYPED_TEST_P(I2cContract, a_ten_bit_address_goes_out_in_both_directions)
    {
        this->bring_up(WIDE);
        unsigned char buf[2] = {0x11u, 0x22u};
        EXPECT_EQ(this->write(buf, 2u), 2);
        EXPECT_EQ(this->wire().log, "S F4+ A5+ 11+ 22+ P");

        this->wire().log.clear();
        EXPECT_EQ(this->read(buf, 2u), 2);
        EXPECT_EQ(this->wire().log, "S F4+ A5+ Sr F5+ 77+ 88- P");
        EXPECT_EQ(buf[0], 0x77u);

        this->wire().log.clear();
        this->wire().targets[1].sent = 0u;
        unsigned char both[3] = {0x0Du, 0u, 0u};
        struct kos_bus_seg seg[2] = {};
        seg[0].len = 1u;
        seg[1].len = 2u;
        seg[1].flags = KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP;
        EXPECT_EQ(this->transfer(seg, 2u, both, 3u), 3);
        EXPECT_EQ(this->wire().log, "S F4+ A5+ 0D+ Sr F5+ 77+ 88- P")
            << "the write before it already sent the full address";

        this->bring_up(0x2A6u);
        EXPECT_EQ(this->write(buf, 2u), -KOS_ENXIO) << "the second address byte found nobody";
        EXPECT_EQ(this->xferred, 0u);
        EXPECT_EQ(this->read(buf, 2u), -KOS_ENXIO);
        EXPECT_EQ(this->xferred, 0u);
    }

    TYPED_TEST_P(I2cContract, open_frees_a_stuck_device_with_nine_pulses_at_most_then_a_stop)
    {
        for (uint32_t stuck = 0u; stuck <= 9u; stuck += 3u)
        {
            SCOPED_TRACE(stuck);
            this->bench.power_on();
            this->wire().stuck_until_pulses = stuck;
            if (not TypeParam::RECOVERS_LINES)
            {
                if (stuck != 0u)
                {
                    this->expect_no_recovery();
                }
                continue;
            }
            int64_t const before = this->bench.now();
            int32_t const opened = this->bench.open(&this->bus);
            EXPECT_LE(this->bench.now() - before, this->bench.open_wait_ns() + SAMPLE_NS);
            ASSERT_EQ(opened, 0);
            EXPECT_EQ(this->wire().pulses, stuck) << "it clocks until SDA is let go, and no further";
            EXPECT_TRUE(this->ends_with_stop()) << this->wire().log;
            EXPECT_EQ(this->wire().log.find('S'), std::string::npos) << "no START goes out: " << this->wire().log;
            int64_t const closing = this->bench.now();
            EXPECT_EQ(kos_i2c_bus_close(&this->bus), 0);
            EXPECT_LE(this->bench.now() - closing, this->bench.close_wait_ns() + SAMPLE_NS);
        }
    }

    TYPED_TEST_P(I2cContract, open_frees_a_device_that_takes_sda_back_at_the_stop)
    {
        this->bench.power_on();
        // Low for two cycles, high for one, low again for two, then let go.
        this->wire().stuck_bits = {0u, 0u, 1u, 0u, 0u, 1u};
        if (not TypeParam::RECOVERS_LINES)
        {
            this->expect_no_recovery();
            return;
        }
        int64_t const before = this->bench.now();
        ASSERT_EQ(this->bench.open(&this->bus), 0);
        EXPECT_LE(this->bench.now() - before, this->bench.open_wait_ns() + SAMPLE_NS);
        EXPECT_LE(this->wire().pulses, 9u);
        EXPECT_TRUE(this->ends_with_stop()) << this->wire().log;
        EXPECT_EQ(this->wire().log.find('S'), std::string::npos) << "no START goes out: " << this->wire().log;
        this->open_device(HERE);
        Target here;
        here.addr = HERE;
        this->wire().targets.push_back(here);
        unsigned char buf[1] = {0x01u};
        EXPECT_EQ(this->write(buf, 1u), 1);
    }

    TYPED_TEST_P(I2cContract, open_answers_ebusy_for_a_line_it_cannot_free)
    {
        if (not TypeParam::RECOVERS_LINES)
        {
            this->bench.power_on();
            this->wire().scl_stuck = true;
            this->expect_no_recovery();
            return;
        }
        this->bench.power_on();
        this->wire().stuck_until_pulses = 10u;
        int64_t before = this->bench.now();
        EXPECT_EQ(this->bench.open(&this->bus), -KOS_EBUSY);
        EXPECT_EQ(this->wire().pulses, 9u);
        EXPECT_EQ(this->bus.calls, nullptr) << "a failed open leaves a closed handle";
        EXPECT_LE(this->bench.now() - before, this->bench.open_wait_ns() + SAMPLE_NS);

        this->bench.power_on();
        this->wire().scl_stuck = true;
        before = this->bench.now();
        EXPECT_EQ(this->bench.open(&this->bus), -KOS_EBUSY);
        EXPECT_LE(this->bench.now() - before, this->bench.open_wait_ns() + SAMPLE_NS);
        EXPECT_EQ(this->wire().cycles, 0u) << "nothing is clocked under a held clock";
        EXPECT_EQ(this->wire().log.find('P'), std::string::npos) << "no STOP can go out under a held clock";
    }

    TYPED_TEST_P(I2cContract, a_closed_bus_opens_again)
    {
        this->bring_up();
        unsigned char buf[1] = {0x01u};
        EXPECT_EQ(this->write(buf, 1u), 1);
        int64_t const before = this->bench.now();
        EXPECT_EQ(kos_i2c_bus_close(&this->bus), 0);
        EXPECT_LE(this->bench.now() - before, this->bench.close_wait_ns() + SAMPLE_NS);
        EXPECT_EQ(this->bus.regs, 0u);
        EXPECT_EQ(kos_i2c_bus_close(&this->bus), 0) << "close is idempotent";
        EXPECT_EQ(this->write(buf, 1u), -KOS_EBADF) << "a handle of a closed bus is dead";
        EXPECT_EQ(kos_i2c_probe(&this->device, this->soon()), -KOS_EBADF);
        struct kos_i2c_device_config cfg = {};
        cfg.hz = 100000u;
        cfg.addr = HERE;
        struct kos_i2c_device d;
        EXPECT_EQ(kos_i2c_device_open(&d, &this->bus, &cfg), -KOS_EBADF);
        struct kos_i2c_bus zeroed = {};
        EXPECT_EQ(kos_i2c_device_open(&d, &zeroed, &cfg), -KOS_EBADF);
        EXPECT_EQ(kos_i2c_probe(&d, this->soon()), -KOS_EBADF) << "a device no open filled";
        EXPECT_EQ(kos_i2c_bus_close(&zeroed), 0);
        ASSERT_EQ(this->bench.open(&this->bus), 0);
        this->open_device(HERE);
        EXPECT_EQ(this->write(buf, 1u), 1);
    }

    TYPED_TEST_P(I2cContract, a_read_continued_by_a_repeated_start_acknowledges_what_follows)
    {
        this->bring_up();
        this->wire().targets[0].reply = {0x01u, 0x02u, 0x03u, 0x04u, 0x05u, 0x06u};
        unsigned char buf[6] = {};
        struct kos_bus_seg two[2] = {};
        two[0].len = 2u;
        two[0].flags = KOS_BUS_SEG_RD;
        two[1].len = 4u;
        two[1].flags = KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP;
        EXPECT_EQ(this->transfer(two, 2u, buf, 6u), 6);
        EXPECT_EQ(this->wire().log, "S A1+ 01+ 02- Sr A1+ 03+ 04+ 05+ 06- P");
        EXPECT_EQ(buf[2], 0x03u);
        EXPECT_EQ(buf[5], 0x06u);

        this->wire().log.clear();
        this->wire().targets[0].sent = 0u;
        unsigned char mixed[5] = {0u, 0x0Du, 0u, 0u, 0u};
        struct kos_bus_seg three[3] = {};
        three[0].len = 1u;
        three[0].flags = KOS_BUS_SEG_RD;
        three[1].len = 1u;
        three[2].len = 3u;
        three[2].flags = KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP;
        EXPECT_EQ(this->transfer(three, 3u, mixed, 5u), 5);
        EXPECT_EQ(this->wire().log, "S A1+ 01- Sr A0+ 0D+ Sr A1+ 02+ 03+ 04- P");
        EXPECT_EQ(mixed[2], 0x02u);
        EXPECT_EQ(mixed[4], 0x04u);
    }

    TYPED_TEST_P(I2cContract, a_late_reader_still_refuses_the_last_byte_and_no_other)
    {
        std::string const whole = "S A1+ 01+ 02+ 03+ 04+ 05-";
        for (uint32_t n = 1u; n <= 5u; n++)
        {
            for (uint32_t late_at = 1u; late_at <= n + 1u; late_at++)
            {
                SCOPED_TRACE("a read of " + std::to_string(n) + ", late after read " + std::to_string(late_at));
                this->bring_up();
                this->wire().targets[0].reply = {0x01u, 0x02u, 0x03u, 0x04u, 0x05u};
                this->bench.late_reader(late_at, 3 * this->bench.byte_ns(this->device));
                unsigned char buf[5] = {};
                EXPECT_EQ(this->read(buf, n), static_cast<int32_t>(n));
                std::string expected = whole.substr(0u, 5u + 4u * n);
                expected.back() = '-';
                EXPECT_EQ(this->wire().log, expected + " P");
                EXPECT_EQ(buf[n - 1u], n);
            }
        }
    }

    TYPED_TEST_P(I2cContract, a_transfer_clocks_scl_in_its_bytes_alone)
    {
        this->bring_up(HERE, 1u);
        uint32_t const cycles = this->wire().cycles;
        unsigned char buf[3] = {0x01u, 0x02u, 0x03u};
        EXPECT_EQ(this->write(buf, 3u), -KOS_EIO);
        EXPECT_EQ(this->wire().cycles, cycles) << "no recovery after a data NACK";

        this->bring_up(NOWHERE);
        uint32_t const opened = this->wire().cycles;
        EXPECT_EQ(this->write(buf, 3u), -KOS_ENXIO);
        EXPECT_EQ(this->read(buf, 3u), -KOS_ENXIO);
        EXPECT_EQ(this->wire().cycles, opened) << "nor after an address NACK";

        this->bring_up();
        uint32_t const fresh = this->wire().cycles;
        this->wire().lose_at = 1u;
        EXPECT_EQ(this->write(buf, 3u), -KOS_EAGAIN);
        EXPECT_EQ(this->wire().cycles, fresh) << "nor after lost arbitration";
    }

    TYPED_TEST_P(I2cContract, a_device_open_touches_no_register_and_rounds_its_rate_down)
    {
        this->bring_up();
        uint32_t const accesses = this->bench.accesses();
        int64_t const before = this->bench.now();
        struct kos_i2c_device_config cfg = {};
        cfg.addr = HERE;
        struct kos_i2c_device d;
        uint32_t const asked[] = {100000u, 400000u, 400001u, KOS_I2C_HZ_MAX, KOS_I2C_HZ_MAX + 1u, 0xFFFFFFFFu};
        for (uint32_t hz : asked)
        {
            cfg.hz = hz;
            ASSERT_EQ(kos_i2c_device_open(&d, &this->bus, &cfg), 0) << "a ceiling is rounded down, not refused: " << hz;
            EXPECT_GT(d.hz, 0u);
            EXPECT_LE(d.hz, hz);
            EXPECT_LE(d.hz, static_cast<uint32_t>(KOS_I2C_HZ_MAX));
        }
        cfg.hz = 100000u;
        cfg.rsv = 1u;
        EXPECT_EQ(kos_i2c_device_open(&d, &this->bus, &cfg), -KOS_EINVAL);
        EXPECT_EQ(d.bus, nullptr) << "the handle is all zero on a failure";
        EXPECT_EQ(this->bench.accesses(), accesses);
        EXPECT_EQ(this->bench.now(), before) << "it waits on nothing";
    }

    TYPED_TEST_P(I2cContract, a_null_pointer_is_einval)
    {
        this->bring_up();
        struct kos_i2c_device_config cfg = {};
        cfg.hz = 100000u;
        cfg.addr = HERE;
        struct kos_i2c_device d;
        EXPECT_EQ(kos_i2c_device_open(nullptr, &this->bus, &cfg), -KOS_EINVAL);
        EXPECT_EQ(kos_i2c_device_open(&d, nullptr, &cfg), -KOS_EINVAL);
        EXPECT_EQ(kos_i2c_device_open(&d, &this->bus, nullptr), -KOS_EINVAL);
        unsigned char buf[1] = {0x01u};
        struct kos_bus_seg seg = {};
        seg.len = 1u;
        seg.flags = KOS_BUS_SEG_STOP;
        EXPECT_EQ(kos_i2c_transfer(nullptr, &seg, 1u, buf, 1u, this->soon(), &this->xferred), -KOS_EINVAL);
        EXPECT_EQ(kos_i2c_bus_close(nullptr), -KOS_EINVAL);
        EXPECT_EQ(kos_i2c_bus_open(nullptr, "/dev/i2c0", nullptr), -KOS_EINVAL);
        EXPECT_EQ(this->write(buf, 1u), 1) << "none of them touched the open bus";
    }

    REGISTER_TYPED_TEST_SUITE_P(I2cContract, a_whole_write_reports_its_length,
                                a_refused_data_byte_is_eio_at_its_position,
                                a_refused_byte_is_never_over_counted_by_a_late_driver,
                                an_unanswered_address_is_enxio_with_nothing_counted,
                                a_nack_in_a_later_segment_counts_the_segments_before_it,
                                a_read_stores_every_byte_and_refuses_the_last,
                                a_write_then_a_read_join_with_a_repeated_start,
                                a_list_may_carry_two_transactions,
                                a_held_line_is_ebusy_at_once_with_nothing_sent,
                                back_to_back_transactions_meet_a_free_bus,
                                a_stretch_inside_until_is_waited_out,
                                an_own_bus_takes_the_longest_segment_with_no_deadline,
                                an_own_bus_waits_out_a_stretch_of_seconds,
                                a_cancelled_wait_leaves_the_bus_to_the_next_thread,
                                the_next_transfer_recovers_what_a_dead_thread_left,
                                a_passed_deadline_is_etimedout_with_the_bus_untouched,
                                a_stretch_past_until_is_etimedout_and_clocks_no_recovery,
                                a_deadline_passing_in_a_healthy_transfer_ends_in_a_stop,
                                lost_arbitration_is_eagain_with_a_lower_bound,
                                probe_tells_present_from_absent_with_the_address_alone,
                                a_ten_bit_address_goes_out_in_both_directions,
                                open_frees_a_stuck_device_with_nine_pulses_at_most_then_a_stop,
                                open_frees_a_device_that_takes_sda_back_at_the_stop,
                                open_answers_ebusy_for_a_line_it_cannot_free, a_closed_bus_opens_again,
                                a_read_continued_by_a_repeated_start_acknowledges_what_follows,
                                a_late_reader_still_refuses_the_last_byte_and_no_other,
                                a_transfer_clocks_scl_in_its_bytes_alone,
                                a_device_open_touches_no_register_and_rounds_its_rate_down,
                                a_null_pointer_is_einval);
}

#endif
