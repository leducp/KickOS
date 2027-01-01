// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The DW_apb_i2c engine behind the I2C class front, over a model of one controller: the class contract
// every engine owes, then what is this controller's own.

#include "dw_i2c/dw_i2c_model.h"

#include <i2c_contract.h>
#include <i2c_engine.h>

#include <kickos/driver/i2c.h>
#include <kickos/io/mmio.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include "window_fake.h"

#include <gtest/gtest.h>

#include <stdint.h>

#include <memory>
#include <string>
#include <vector>

namespace
{
    namespace i2c = kickos::test::i2c;
    namespace engine = kickos::i2c::engine;
    namespace timing = kickos::i2c::timing;
    namespace reg = kickos::dw_i2c;
    using kickos::test::dw::Model;

    constexpr char BUS[] = "/dev/i2c0";
    constexpr char DEVICE[] = "/raw/i2c0";
    constexpr uint32_t PLACE = 3u;
    constexpr uint32_t WINDOW_SIZE = 0x10000u;
    constexpr kos_cap_t NOTE = 0x51;
    constexpr uint32_t NOTE_BIT = 3u;
    // Pads IIC0_SCL and IIC0_SDA, GPIO0 pins 28 and 29: function 4, pulled up, and back to a GPIO.
    constexpr uint32_t SCL_PIN = 28u;
    constexpr uint32_t SDA_PIN = 29u;
    constexpr uint32_t SELECT_WORD = 0x4014u;
    constexpr uint32_t RELEASE_WORD = 0x3000u;

    kickos::test::WindowFake& g_held = kickos::test::g_window;

    struct Pinmux
    {
        uint32_t pin;
        uint32_t word;
        bool running;
        bool enabled;
    };

    // What the kernel answers the engine, and what it was asked.
    struct Host
    {
        Model model;
        uint32_t clock_hz = Model::CLOCK_HZ;
        int enable_rc = 0;
        int disable_rc = 0;
        int pinmux_rc = 0;
        // The block runs, but takes no store.
        bool dead = false;
        // Waits kos_notify_wait still serves before it answers `wait_rc` to every one.
        uint32_t waits_left = i2c::NO_LIMIT;
        int wait_rc = -KOS_ECANCELED;
        bool cancelled = false; // the driver thread, as a wait told it
        std::vector<Pinmux> pinmux;
        uint32_t enables = 0u;
        uint32_t disables = 0u;
    };

    std::unique_ptr<Host> g_host;

    // For Host::wait_rc: the wait never returns.
    constexpr int KILLED = 1;

    // A cancelled thread has one window over what it already holds, and its next system call ends it.
    void system_call(char const* name)
    {
        if (g_host->cancelled)
        {
            ADD_FAILURE() << name << " ends the cancelled thread in the middle of its cleanup";
        }
    }

    struct kos_i2c_bus_config lines()
    {
        struct kos_i2c_bus_config cfg = {};
        cfg.event.notification = NOTE;
        cfg.event.bits = 1u << NOTE_BIT;
        return cfg;
    }

    struct DwBench
    {
        static constexpr bool RECOVERS_LINES = false;
        static constexpr bool SENDS_ADDRESS_ALONE = false;
        static constexpr bool PLACES_NACK = false;

        DwBench() { power_on(); }

        void power_on()
        {
            g_host = std::make_unique<Host>();
            g_held = {PLACE, Model::BASE, WINDOW_SIZE, KOS_WINDOW_DEVICE, DEVICE};
        }

        i2c::Wire& wire() { return g_host->model.wire; }

        int32_t open(struct kos_i2c_bus* b)
        {
            struct kos_i2c_bus_config const cfg = lines();
            return kos_i2c_bus_open(b, BUS, &cfg);
        }

        int64_t now() { return g_host->model.now; }

        uint32_t accesses() { return g_host->model.accesses; }

        void preempt_after(uint32_t bytes, int64_t ns)
        {
            g_host->model.preempt_after = bytes;
            g_host->model.preempt_ns = ns;
        }

        void late_reader(uint32_t reads, int64_t ns)
        {
            g_host->model.preempt_read_after = reads;
            g_host->model.preempt_ns = ns;
        }

        void cancel_after(uint32_t waits)
        {
            g_host->waits_left = waits;
            g_host->wait_rc = -KOS_ECANCELED;
        }

        void kill_after(uint32_t waits)
        {
            g_host->waits_left = waits;
            g_host->wait_rc = KILLED;
        }

        bool cancelled() { return g_host->cancelled; }

        void next_thread()
        {
            g_host->waits_left = i2c::NO_LIMIT;
            g_host->cancelled = false;
        }

        void allow_endless_park() { g_host->model.endless_park = true; }

        int64_t open_wait_ns() { return 0; }

        int64_t close_wait_ns() { return 0; }

        int64_t cleanup_ns(struct kos_i2c_device const& d) { return engine::cleanup_ns(d.hz); }

        int64_t byte_ns(struct kos_i2c_device const& d) { return 9 * (1000000000 / static_cast<int64_t>(d.hz)); }

        std::vector<std::string> const& violations() { return g_host->model.violations; }
    };

    class DwI2c : public i2c::I2cContract<DwBench>
    {
    protected:
        Model& model() { return g_host->model; }

        int32_t open_device(struct kos_i2c_device* d, uint16_t addr, uint32_t hz)
        {
            struct kos_i2c_device_config cfg = {};
            cfg.hz = hz;
            cfg.addr = addr;
            int32_t const rc = kos_i2c_device_open(d, &bus, &cfg);
            if (rc != 0)
            {
                return rc;
            }
            return static_cast<int32_t>(d->hz); // the rate, for the cases to check
        }

        int32_t write_until(uint32_t n, int64_t until)
        {
            unsigned char buf[40] = {};
            struct kos_bus_seg seg = {};
            seg.len = static_cast<uint16_t>(n);
            seg.flags = KOS_BUS_SEG_STOP;
            return kos_i2c_transfer(&device, &seg, 1u, buf, n, kos_monotonic_t{until}, &xferred);
        }

        void expect_at_rest()
        {
            EXPECT_EQ(model().interrupt_mask(), 0u);
            EXPECT_FALSE(model().enabled());
        }
    };
}

uint32_t mmio_read(uintptr_t addr, uint32_t width)
{
    EXPECT_EQ(width, 4u);
    if (addr - g_held.base >= WINDOW_SIZE)
    {
        ADD_FAILURE() << "a read outside the window kos_window_get answered";
        return 0u;
    }
    if (g_host->dead)
    {
        return 0u;
    }
    return g_host->model.read(addr - g_held.base);
}

void mmio_write(uintptr_t addr, uint32_t width, uint32_t value)
{
    EXPECT_EQ(width, 4u);
    if (addr - g_held.base >= WINDOW_SIZE)
    {
        ADD_FAILURE() << "a store outside the window kos_window_get answered";
        return;
    }
    if (not g_host->dead)
    {
        g_host->model.write(addr - g_held.base, value);
    }
}

extern "C"
{
    int kos_periph_enable(uint32_t window)
    {
        system_call("kos_periph_enable");
        EXPECT_EQ(window, g_held.place);
        g_host->enables++;
        if (g_host->enable_rc == 0)
        {
            g_host->model.power(true);
        }
        return g_host->enable_rc;
    }

    int kos_periph_disable(uint32_t window)
    {
        system_call("kos_periph_disable");
        EXPECT_EQ(window, g_held.place);
        g_host->disables++;
        if (g_host->disable_rc == 0)
        {
            g_host->model.power(false);
        }
        return g_host->disable_rc;
    }

    uint32_t kos_periph_clock_hz(uint32_t window)
    {
        system_call("kos_periph_clock_hz");
        EXPECT_EQ(window, g_held.place);
        return g_host->clock_hz;
    }

    int kos_pinmux_set(kos_pin_t pin, uint32_t func)
    {
        system_call("kos_pinmux_set");
        g_host->pinmux.push_back({pin, func, g_host->model.running, g_host->model.enabled()});
        if (g_host->pinmux_rc == 0)
        {
            g_host->model.route(pin == SDA_PIN, func == SELECT_WORD);
        }
        return g_host->pinmux_rc;
    }

    int kos_notify_wait(kos_cap_t notify, uint32_t mask, kos_monotonic_t until, uint32_t* out_bits)
    {
        system_call("kos_notify_wait");
        EXPECT_EQ(notify, NOTE);
        EXPECT_EQ(mask, 1u << NOTE_BIT);
        EXPECT_EQ(out_bits, nullptr);
        if (g_host->waits_left == 0u)
        {
            if (g_host->wait_rc == KILLED)
            {
                throw i2c::Killed{};
            }
            g_host->cancelled = g_host->wait_rc == -KOS_ECANCELED;
            return g_host->wait_rc;
        }
        if (until.ns == KOS_POLL.ns)
        {
            return -KOS_EAGAIN;
        }
        if (g_host->waits_left != i2c::NO_LIMIT)
        {
            g_host->waits_left--;
        }
        int const rc = g_host->model.notify_wait(until.ns);
        g_host->cancelled = rc == -KOS_ECANCELED;
        return rc;
    }

    int64_t kickos_monotonic_now(void)
    {
        return g_host->model.clock();
    }
}

namespace kickos::test::i2c
{
    INSTANTIATE_TYPED_TEST_SUITE_P(DwI2c, I2cContract, DwBench);
}

TEST_F(DwI2c, open_routes_the_row_s_pins_onto_a_controller_that_rests)
{
    ASSERT_EQ(bench.open(&bus), 0);
    ASSERT_EQ(g_host->pinmux.size(), 2u);
    EXPECT_EQ(g_host->pinmux[0].pin, SCL_PIN);
    EXPECT_EQ(g_host->pinmux[1].pin, SDA_PIN);
    for (Pinmux const& p : g_host->pinmux)
    {
        EXPECT_EQ(p.word, SELECT_WORD);
        EXPECT_TRUE(p.running);
        EXPECT_FALSE(p.enabled);
    }
    EXPECT_EQ(bus.regs, Model::BASE);
    EXPECT_EQ(bus.window, PLACE);
    EXPECT_EQ(model().resets, 1u);
    expect_at_rest();
}

TEST_F(DwI2c, open_takes_over_a_controller_left_in_the_middle_of_a_transfer)
{
    // What ran before: a command with no STOP on a routed bus.
    model().route(false, true);
    model().route(true, true);
    model().power(true);
    i2c::Target target;
    target.addr = i2c::HERE;
    model().wire.targets.push_back(target);
    model().write(reg::REG_CON, reg::CON_MASTER | reg::CON_SLAVE_DISABLE | reg::CON_RESTART_EN | (1u << reg::CON_SPEED_SHIFT));
    model().write(reg::REG_TAR, i2c::HERE);
    model().write(reg::REG_ENABLE, 1u);
    model().write(reg::REG_DATA_CMD, 0x11u);
    model().now += 1000000;
    ASSERT_EQ(bench.open(&bus), 0);
    expect_at_rest();
    I2cContract::open_device(i2c::HERE);
    unsigned char buf[1] = {0x22u};
    EXPECT_EQ(write(buf, 1u), 1);
}

TEST_F(DwI2c, close_releases_the_pins_and_puts_the_block_in_reset)
{
    ASSERT_EQ(bench.open(&bus), 0);
    g_host->pinmux.clear();
    EXPECT_EQ(kos_i2c_bus_close(&bus), 0);
    ASSERT_EQ(g_host->pinmux.size(), 2u);
    EXPECT_EQ(g_host->pinmux[0].word, RELEASE_WORD);
    EXPECT_EQ(g_host->pinmux[1].word, RELEASE_WORD);
    EXPECT_FALSE(model().running);
    EXPECT_EQ(bus.regs, 0u);

    ASSERT_EQ(bench.open(&bus), 0);
    g_host->pinmux_rc = -KOS_EPERM;
    EXPECT_EQ(kos_i2c_bus_close(&bus), -KOS_EPERM);
    EXPECT_FALSE(model().running) << "the block is stopped all the same";
    EXPECT_EQ(bus.regs, 0u);
}

TEST_F(DwI2c, open_refuses_what_it_was_not_handed)
{
    struct kos_i2c_bus_config const cfg = lines();
    EXPECT_EQ(kos_i2c_bus_open(&bus, "/dev/i2c9", &cfg), -KOS_ENOENT);
    EXPECT_EQ(kos_i2c_bus_open(&bus, "/dev/gpio0", &cfg), -KOS_ENOENT) << "a name of another class";
    struct kos_i2c_bus_config const none = {};
    EXPECT_EQ(kos_i2c_bus_open(&bus, BUS, &none), -KOS_EACCES) << "it waits on its line";
    g_held.size = reg::SPAN - 4u;
    EXPECT_EQ(kos_i2c_bus_open(&bus, BUS, &cfg), -KOS_EBADF) << "a window short of the block";
    g_held.size = WINDOW_SIZE;
    g_held.granted = nullptr;
    EXPECT_EQ(kos_i2c_bus_open(&bus, BUS, &cfg), -KOS_EACCES);
    EXPECT_EQ(g_host->enables + g_host->disables, 0u) << "nothing above reached the block";
}

TEST_F(DwI2c, the_open_takes_the_event_of_the_bus_s_lines)
{
    kickos::test::g_events["/raw/i2c0"] = {NOTE, 1u << NOTE_BIT};
    ASSERT_EQ(kos_i2c_bus_open(&bus, BUS, nullptr), 0);
    EXPECT_EQ(bus.event.notification, NOTE);
    EXPECT_EQ(bus.event.bits, 1u << NOTE_BIT);
    ASSERT_FALSE(kickos::test::g_arms.empty());
    EXPECT_EQ(kickos::test::g_arms.back().bits, 1u << NOTE_BIT);
    EXPECT_EQ(kos_i2c_bus_close(&bus), 0);
    kickos::test::events_reset();
}

TEST_F(DwI2c, open_in_a_thread_off_the_line_s_core_is_eperm_with_the_block_untouched)
{
    struct kos_i2c_bus_config const cfg = lines();
    kickos::test::g_arm_rc = -KOS_EPERM;
    EXPECT_EQ(kos_i2c_bus_open(&bus, BUS, &cfg), -KOS_EPERM);
    kickos::test::events_reset();
    EXPECT_EQ(bus.calls, nullptr);
    EXPECT_EQ(g_host->enables + g_host->disables, 0u);
}

TEST_F(DwI2c, a_failed_open_leaves_the_block_as_a_close_does)
{
    struct kos_i2c_bus_config const cfg = lines();
    g_host->enable_rc = -KOS_EIO;
    EXPECT_EQ(kos_i2c_bus_open(&bus, BUS, &cfg), -KOS_EIO);

    bench.power_on();
    g_host->clock_hz = 0u;
    EXPECT_EQ(kos_i2c_bus_open(&bus, BUS, &cfg), -KOS_ENOTSUP) << "a clock the chip cannot report";
    EXPECT_FALSE(model().running);

    bench.power_on();
    g_host->dead = true;
    EXPECT_EQ(kos_i2c_bus_open(&bus, BUS, &cfg), -KOS_EIO) << "a block that takes no store";
    EXPECT_EQ(g_host->disables, 2u);

    bench.power_on();
    g_host->pinmux_rc = -KOS_EACCES;
    EXPECT_EQ(kos_i2c_bus_open(&bus, BUS, &cfg), -KOS_EACCES) << "a pin the task does not hold";
    EXPECT_FALSE(model().running);
    EXPECT_EQ(bus.regs, 0u);
}

TEST_F(DwI2c, a_transfer_past_the_fifo_is_refilled_both_ways)
{
    constexpr uint32_t BYTES = 4u * reg::FIFO_DEPTH;
    bring_up();
    unsigned char out[BYTES];
    std::vector<uint8_t> expected;
    for (uint32_t i = 0u; i < sizeof(out); i++)
    {
        out[i] = static_cast<unsigned char>(i * 7u + 1u);
        expected.push_back(out[i]);
    }
    struct kos_bus_seg seg = {};
    seg.len = sizeof(out);
    seg.flags = KOS_BUS_SEG_STOP;
    int64_t const span = 2 * 9 * static_cast<int64_t>(sizeof(out)) * model().period_ns();
    ASSERT_EQ(kos_i2c_transfer(&device, &seg, 1u, out, sizeof(out), kos_monotonic_t{model().now + span}, &xferred),
              static_cast<int32_t>(sizeof(out)));
    EXPECT_EQ(xferred, sizeof(out));
    EXPECT_EQ(model().wire.targets[0].received, expected);
    EXPECT_EQ(model().most_queued, engine::QUEUE) << "no more than the engine states its cleanup for";

    model().wire.targets[0].reply = expected;
    unsigned char in[BYTES] = {};
    seg.flags = KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP;
    uint32_t const parks = model().parks;
    ASSERT_EQ(kos_i2c_transfer(&device, &seg, 1u, in, sizeof(in), kos_monotonic_t{model().now + span}, &xferred),
              static_cast<int32_t>(sizeof(in)));
    EXPECT_EQ(std::vector<uint8_t>(in, in + sizeof(in)), expected);
    EXPECT_LE(model().parks - parks, 2u + 2u * sizeof(in) / engine::QUEUE) << "one wake for half a queue";
}

// The byte refused moves past the refill, where the engine reads a level: the command on the wire and
// the one fetched behind it have left the FIFO by then.
TEST_F(DwI2c, a_byte_refused_around_the_refill_is_never_over_counted)
{
    unsigned char out[40] = {};
    uint32_t most = 0u;
    for (uint32_t refused = 0u; refused < sizeof(out); refused++)
    {
        SCOPED_TRACE(refused);
        bring_up(i2c::HERE, refused);
        EXPECT_EQ(write(out, sizeof(out)), -KOS_EIO);
        EXPECT_LE(xferred, refused);
        EXPECT_TRUE(ends_with_stop()) << model().wire.log;
        most = xferred;
    }
    EXPECT_GE(most, sizeof(out) - engine::QUEUE - engine::UNPROVEN) << "the refills are counted";
}

// The driver loses the CPU after each of its register accesses in turn, for long enough to meet the
// refusal: the abort then empties the FIFOs between two of its reads.
TEST_F(DwI2c, a_driver_late_at_any_access_never_over_counts)
{
    constexpr uint32_t REFUSED = 10u;
    constexpr uint32_t READ = 20u;
    unsigned char out[40] = {};
    std::vector<uint8_t> reply;
    for (uint32_t i = 0u; i < READ; i++)
    {
        reply.push_back(static_cast<uint8_t>(0xA1u + i));
    }
    bool ended = false;
    for (uint32_t late_at = 1u; not ended; late_at++)
    {
        SCOPED_TRACE("late after access " + std::to_string(late_at));
        bring_up(i2c::HERE, REFUSED);
        uint32_t const from = model().accesses;
        model().preempt_access = from + late_at;
        model().preempt_ns = 40 * bench.byte_ns(device);
        EXPECT_EQ(write(out, sizeof(out)), -KOS_EIO);
        EXPECT_LE(xferred, REFUSED);
        EXPECT_TRUE(ends_with_stop()) << model().wire.log;
        ended = model().accesses < from + late_at;

        // A read ahead of the refused write: a byte the count includes is in the buffer.
        bring_up(i2c::HERE, 0u);
        model().wire.targets[0].reply = reply;
        model().preempt_access = model().accesses + late_at;
        model().preempt_ns = 40 * bench.byte_ns(device);
        unsigned char mixed[READ + 4u] = {};
        struct kos_bus_seg seg[2] = {};
        seg[0].len = READ;
        seg[0].flags = KOS_BUS_SEG_RD;
        seg[1].len = 4u;
        seg[1].flags = KOS_BUS_SEG_STOP;
        EXPECT_EQ(transfer(seg, 2u, mixed, sizeof(mixed)), -KOS_EIO);
        ASSERT_LE(xferred, READ);
        for (uint32_t i = 0u; i < xferred; i++)
        {
            EXPECT_EQ(mixed[i], reply[i]) << "byte " << i;
        }
    }
}

TEST_F(DwI2c, an_unanswered_address_after_a_restart_counts_to_a_segment_s_edge)
{
    for (uint32_t late_at = 0u; late_at <= 40u; late_at++)
    {
        SCOPED_TRACE(late_at);
        bring_up(i2c::HERE);
        model().wire.targets[0].answers = 1u;
        model().preempt_access = model().accesses + late_at;
        model().preempt_ns = 2 * bench.byte_ns(device);
        unsigned char buf[6] = {0x01u, 0x02u};
        struct kos_bus_seg seg[2] = {};
        seg[0].len = 2u;
        seg[1].len = 4u;
        seg[1].flags = KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP;
        EXPECT_EQ(transfer(seg, 2u, buf, 6u), -KOS_ENXIO);
        EXPECT_TRUE(xferred == 0u or xferred == 2u) << xferred;
        EXPECT_TRUE(ends_with_stop()) << model().wire.log;
    }
}

// DW 4.3.17, IC_DATA_CMD.RESTART: without the bit, two segments one way run into one.
TEST_F(DwI2c, two_writes_are_joined_by_a_repeated_start)
{
    bring_up();
    unsigned char buf[4] = {0x01u, 0x02u, 0x03u, 0x04u};
    struct kos_bus_seg seg[2] = {};
    seg[0].len = 1u;
    seg[1].len = 3u;
    seg[1].flags = KOS_BUS_SEG_STOP;
    EXPECT_EQ(transfer(seg, 2u, buf, 4u), 4);
    EXPECT_EQ(model().wire.log, "S A0+ 01+ Sr A0+ 02+ 03+ 04+ P");
}

TEST_F(DwI2c, an_address_with_no_byte_goes_out_as_the_probe_alone)
{
    bring_up();
    unsigned char buf[2] = {0x01u, 0x02u};
    struct kos_bus_seg seg[2] = {};
    seg[1].len = 2u;
    seg[1].flags = KOS_BUS_SEG_STOP;
    EXPECT_EQ(transfer(seg, 2u, buf, 2u), -KOS_ENOTSUP);
    EXPECT_EQ(xferred, 0u);
    EXPECT_EQ(model().wire.log, "") << "the bus is untouched";

    model().wire.targets[0].stretch_at = 0u;
    model().wire.targets[0].stretch_ns = i2c::FOREVER_NS;
    EXPECT_EQ(kos_i2c_probe(&device, soon()), -KOS_ETIMEDOUT);
    struct kos_bus_seg none = {};
    none.flags = KOS_BUS_SEG_STOP;
    model().wire.scl_stuck = false;
    model().wire.targets[0].stretch_at = i2c::NO_LIMIT;
    EXPECT_EQ(transfer(&none, 1u, buf, 0u), 0);
    EXPECT_EQ(xferred, 0u);
}

TEST_F(DwI2c, a_bus_that_comes_free_takes_the_next_transfer)
{
    bring_up();
    unsigned char buf[2] = {0x01u, 0x02u};
    for (int held = 0; held < 4; held++)
    {
        SCOPED_TRACE(held);
        model().wire.stuck_until_pulses = 0u;
        model().held_sda_aborts = held == 1;
        if (held <= 1)
        {
            model().wire.stuck_until_pulses = 1u;
        }
        else if (held == 2)
        {
            model().wire.scl_stuck = true;
        }
        else
        {
            model().foreign_busy = true;
        }
        model().wire.log.clear();
        EXPECT_EQ(write(buf, 2u), -KOS_EBUSY);
        EXPECT_EQ(xferred, 0u);
        EXPECT_EQ(model().wire.log, "") << "nothing goes out";
        expect_at_rest();
        model().wire.stuck_until_pulses = 0u;
        model().wire.scl_stuck = false;
        model().foreign_busy = false;
        EXPECT_EQ(write(buf, 2u), 2);
        EXPECT_EQ(model().resets, 1u) << "the open's alone";
    }
}

TEST_F(DwI2c, a_lost_bus_is_busy_until_its_winner_lets_go)
{
    bring_up();
    unsigned char buf[3] = {0x01u, 0x02u, 0x03u};
    model().wire.lose_at = 1u;
    EXPECT_EQ(write(buf, 3u), -KOS_EAGAIN);
    expect_at_rest();
    model().wire.lose_at = i2c::NO_LIMIT;
    EXPECT_EQ(write(buf, 3u), -KOS_EBUSY);
    model().foreign_busy = false;
    EXPECT_EQ(write(buf, 3u), 3);
}

TEST_F(DwI2c, another_master_s_stop_ahead_of_the_start_does_not_end_the_transfer)
{
    bring_up();
    unsigned char buf[3] = {0x01u, 0x02u, 0x03u};
    model().foreign_busy = true;
    model().foreign_stop_at = model().now + model().period_ns();
    EXPECT_EQ(write(buf, 3u), 3);
    EXPECT_EQ(model().wire.log, "S A0+ 01+ 02+ 03+ P");
}

TEST_F(DwI2c, a_controller_a_device_holds_is_reset_and_an_other_is_not)
{
    bring_up();
    EXPECT_EQ(write_until(40u, model().now + 5 * bench.byte_ns(device)), -KOS_ETIMEDOUT);
    EXPECT_TRUE(ends_with_stop()) << model().wire.log;
    EXPECT_EQ(model().resets, 1u) << "the open's alone";
    expect_at_rest();

    model().wire.targets[0].stretch_at = 1u;
    model().wire.targets[0].stretch_ns = i2c::FOREVER_NS;
    EXPECT_EQ(write_until(40u, model().now + 5 * bench.byte_ns(device)), -KOS_ETIMEDOUT);
    EXPECT_EQ(model().resets, 2u);
    expect_at_rest();

    model().wire.scl_stuck = false;
    model().wire.targets[0].stretch_at = i2c::NO_LIMIT;
    unsigned char buf[2] = {0x01u, 0x02u};
    EXPECT_EQ(write(buf, 2u), 2) << "the device let go";
}

TEST_F(DwI2c, a_refused_reset_of_a_controller_left_on_is_the_kernel_s_answer)
{
    bring_up();
    model().wire.targets[0].stretch_at = 1u;
    model().wire.targets[0].stretch_ns = i2c::FOREVER_NS;
    bench.allow_endless_park();
    EXPECT_EQ(write_until(3u, INT64_MAX), -KOS_ECANCELED);
    bench.next_thread();
    std::string const log = model().wire.log;
    g_host->disable_rc = -KOS_EPERM;
    unsigned char buf[1] = {0x01u};
    EXPECT_EQ(write(buf, 1u), -KOS_EPERM);
    EXPECT_EQ(model().wire.log, log) << "nothing goes out";
}

TEST_F(DwI2c, an_expired_transfer_counts_the_bytes_ahead_of_the_one_held)
{
    std::vector<uint8_t> reply;
    for (uint32_t i = 0u; i < 40u; i++)
    {
        reply.push_back(static_cast<uint8_t>(0x31u + i));
    }
    for (uint32_t held : {2u, 5u, 12u, 30u})
    {
        SCOPED_TRACE(held);
        bring_up();
        model().wire.targets[0].stretch_at = held;
        model().wire.targets[0].stretch_ns = i2c::FOREVER_NS;
        model().wire.targets[0].reply = reply;
        unsigned char buf[40] = {};
        EXPECT_EQ(read(buf, sizeof(buf)), -KOS_ETIMEDOUT);
        EXPECT_EQ(xferred, held);
        EXPECT_EQ(std::vector<uint8_t>(buf, buf + held), std::vector<uint8_t>(reply.begin(), reply.begin() + held));

        bring_up();
        model().wire.targets[0].stretch_at = held;
        model().wire.targets[0].stretch_ns = i2c::FOREVER_NS;
        EXPECT_EQ(write(buf, sizeof(buf)), -KOS_ETIMEDOUT);
        EXPECT_EQ(xferred, held);
    }
}

// The most a transfer leaves behind: eight segments of one byte, the reads of a 10-bit device, on the
// slowest edges the bus specification allows.
TEST_F(DwI2c, the_cleanup_bound_holds_for_a_queue_of_addresses)
{
    for (uint32_t periods = 1u; periods < 400u; periods += 7u)
    {
        SCOPED_TRACE(periods);
        bring_up(i2c::WIDE);
        model().edge_ns = timing::EDGES_STANDARD_NS;
        struct kos_bus_seg seg[KOS_I2C_SEG_MAX] = {};
        for (struct kos_bus_seg& s : seg)
        {
            s.len = 1u;
            s.flags = KOS_BUS_SEG_RD;
        }
        seg[KOS_I2C_SEG_MAX - 1].len = 13u;
        seg[KOS_I2C_SEG_MAX - 1].flags = KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP;
        unsigned char buf[20] = {};
        int64_t const until = model().now + periods * model().period_ns();
        int32_t const rc = kos_i2c_transfer(&device, seg, KOS_I2C_SEG_MAX, buf, 20u, kos_monotonic_t{until}, &xferred);
        EXPECT_TRUE(rc == -KOS_ETIMEDOUT or rc == 20) << rc;
        EXPECT_LE(model().now, until + bench.cleanup_ns(device) + i2c::SAMPLE_NS);
        EXPECT_EQ(model().resets, 1u) << "a healthy bus is ended by a STOP";
    }
}

TEST_F(DwI2c, a_wait_the_kernel_refuses_still_ends_the_transaction_in_a_stop)
{
    int const refusals[] = {-KOS_ECANCELED, -KOS_EPERM};
    for (int refusal : refusals)
    {
        for (uint32_t served = 0u; served <= 4u; served++)
        {
            SCOPED_TRACE(std::to_string(refusal) + " after " + std::to_string(served) + " waits");
            bring_up();
            g_host->waits_left = served;
            g_host->wait_rc = refusal;
            EXPECT_EQ(write_until(40u, model().now + 20000000), refusal);
            EXPECT_LE(xferred, model().wire.targets[0].received.size());
            if (served == 0u)
            {
                EXPECT_EQ(model().wire.log, "") << "refused before the START was on the wire";
            }
            else
            {
                EXPECT_TRUE(ends_with_stop()) << model().wire.log;
            }
            EXPECT_EQ(model().resets, 1u);
            expect_at_rest();
            bench.next_thread();
            unsigned char buf[1] = {0x01u};
            EXPECT_EQ(write(buf, 1u), 1) << "the bus is left usable";
        }
    }
}

TEST_F(DwI2c, a_transfer_parks_and_polls_for_the_controller_going_idle_alone)
{
    bring_up();
    uint32_t const reads = model().clock_reads;
    unsigned char buf[8] = {};
    EXPECT_EQ(write(buf, 8u), 8);
    int64_t const polled = static_cast<int64_t>(model().clock_reads - reads) * model().tick_ns;
    EXPECT_LE(polled, model().period_ns()) << "the bus free time after a STOP";
    expect_at_rest();
}

// The two clocks Table 12-1 gives counts for, and one with a fraction of a megahertz.
TEST_F(DwI2c, every_rate_keeps_the_scl_minima_and_never_runs_over_the_reported_one)
{
    uint32_t const clocks[] = {25000000u, 33333333u, 100000000u};
    uint32_t const rates[] = {1000u, 10000u, 100000u, 100001u, 250000u, 400000u, 1000000u};
    for (uint32_t clock : clocks)
    {
        for (uint32_t hz : rates)
        {
            SCOPED_TRACE(std::to_string(hz) + " Hz at " + std::to_string(clock));
            bring_up();
            g_host->clock_hz = clock;
            model().clock_hz = clock;
            uint32_t ceiling = hz;
            if (ceiling > reg::RATE_MAX_HZ)
            {
                ceiling = reg::RATE_MAX_HZ;
            }
            int32_t const rate = open_device(&device, i2c::HERE, hz);
            ASSERT_GT(rate, 0);
            EXPECT_LE(static_cast<uint32_t>(rate), ceiling);
            EXPECT_GE(static_cast<uint64_t>(rate) * 100u, static_cast<uint64_t>(ceiling) * 98u);
            unsigned char buf[1] = {0x01u};
            struct kos_bus_seg seg = {};
            seg.len = 1u;
            seg.flags = KOS_BUS_SEG_STOP;
            ASSERT_EQ(kos_i2c_transfer(&device, &seg, 1u, buf, 1u, kos_monotonic_t{model().now + 100000000}, &xferred), 1);
            uint32_t const counts = model().high_counts() + model().low_counts();
            EXPECT_LE(clock, static_cast<uint64_t>(rate) * counts) << "the wire runs over the reported rate";
            EXPECT_GT(clock + counts, static_cast<uint64_t>(rate) * counts) << "a looser bound than the setting's";
            timing::Scl const min = timing::scl_minima(ceiling);
            EXPECT_GE(model().low_counts(), timing::counts_for(clock, min.low_ns));
            EXPECT_GE(model().high_counts(), timing::counts_for(clock, min.high_ns));
            uint32_t speed = reg::SPEED_STANDARD;
            if (hz > 100000u)
            {
                speed = reg::SPEED_FAST;
            }
            EXPECT_EQ((model().con() >> reg::CON_SPEED_SHIFT) & 3u, speed);
            EXPECT_GE(model().sda_hold() * 1000000000ull, 300ull * clock);
            EXPECT_LT(model().sda_hold(), model().low_counts());
        }
    }
    EXPECT_GT(open_device(&device, i2c::HERE, 1000u), 0);
    EXPECT_EQ(open_device(&device, i2c::HERE, 700u), -KOS_ENOTSUP) << "under the slowest at 100 MHz";
    g_host->clock_hz = 25000000u;
    EXPECT_GT(open_device(&device, i2c::HERE, 191u), 0) << "both counts at their most";
    EXPECT_EQ(open_device(&device, i2c::HERE, 190u), -KOS_ENOTSUP);
    g_host->clock_hz = 0u;
    EXPECT_EQ(open_device(&device, i2c::HERE, 100000u), -KOS_ENOTSUP) << "a clock the chip cannot report";
}
