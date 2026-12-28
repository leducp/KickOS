// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The RX72M RIICa engine behind the I2C class front, over a model of one channel: the class
// contract every engine owes, then what is this controller's own.

#include "riic/riic_model.h"

#include <i2c_contract.h>
#include <riic.h>

#include <kickos/driver/i2c.h>
#include <kickos/io/mmio.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include "window_fake.h"

#include <gtest/gtest.h>

#include <stdint.h>
#include <string.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

namespace
{
    namespace i2c = kickos::test::i2c;
    namespace engine = kickos::i2c::riic;
    using kickos::test::riic::Model;

    constexpr char BUS[] = "/dev/i2c0";
    constexpr char DEVICE[] = "/raw/riic1";
    constexpr uint32_t PLACE = 3u;
    constexpr uint32_t WINDOW_SIZE = 0x20u;
    constexpr kos_cap_t LINE_CAP = 40;
    constexpr kos_cap_t NOTE_CAP = 50;
    constexpr uint32_t NOTE_BIT = 3u;
    constexpr uint32_t SELECT_WORD = 0x30Fu;
    constexpr uint32_t SCL_PIN = 17u;
    constexpr uint32_t SDA_PIN = 16u;

    kickos::test::WindowFake& g_held = kickos::test::g_window;

    struct Pinmux
    {
        uint32_t pin;
        uint32_t word;
        bool channel_enabled;
        bool in_reset;
    };

    // What the kernel answers the engine, and what it was asked.
    struct Host
    {
        Model model;
        uint32_t clock_hz = Model::PCLKB_HZ;
        int enable_rc = 0;
        int pinmux_rc = 0;
        int bind_rc = 0;
        int discard_rc = 0;
        int disable_rc = 0;
        // Timed waits kos_notify_wait still serves before it answers `wait_rc` to every one.
        uint32_t waits_left = i2c::NO_LIMIT;
        int wait_rc = -KOS_ECANCELED;
        std::vector<Pinmux> pinmux;
        uint32_t enables = 0u;
        uint32_t disables = 0u;
        uint32_t binds = 0u;
    };

    std::unique_ptr<Host> g_host;

    // A second channel, RIIC0 behind `/dev/i2c2`, held once a case makes it: its window in
    // kickos::test::g_second, its lines, its notification bit and its pins.
    constexpr uint32_t SECOND_PLACE = 4u;
    constexpr uintptr_t SECOND_BASE = 0x00088300u;
    constexpr kos_cap_t SECOND_LINE_CAP = 60;
    constexpr uint32_t SECOND_NOTE_BIT = 5u;
    constexpr uint32_t SECOND_SCL_PIN = 10u;
    constexpr uint32_t SECOND_SDA_PIN = 11u;
    std::unique_ptr<Host> g_second_host;
    kickos::test::WindowFake& g_second_held = kickos::test::g_second;
    // The channel the driver last reached, whose clock it reads.
    Host* g_reached = nullptr;

    Host& host_at(uint32_t place)
    {
        if (g_second_host != nullptr and place == g_second_held.place)
        {
            return *g_second_host;
        }
        EXPECT_EQ(place, g_held.place);
        return *g_host;
    }

    Host* host_of(uintptr_t addr)
    {
        if (g_second_host != nullptr and addr - g_second_held.base < WINDOW_SIZE)
        {
            g_reached = g_second_host.get();
            return g_reached;
        }
        if (addr - g_held.base < WINDOW_SIZE)
        {
            g_reached = g_host.get();
            return g_reached;
        }
        return nullptr;
    }

    struct kos_i2c_bus_config lines()
    {
        struct kos_i2c_bus_config cfg = {};
        for (unsigned i = 0u; i < KOS_I2C_LINES_MAX; i++)
        {
            cfg.irq[i] = static_cast<kos_cap_t>(LINE_CAP + i);
        }
        cfg.notify = NOTE_CAP;
        cfg.notify_bit = NOTE_BIT;
        return cfg;
    }

    struct RiicBench
    {
        static constexpr bool RECOVERS_LINES = true;
        static constexpr bool SENDS_ADDRESS_ALONE = true;
        static constexpr bool PLACES_NACK = true;

        RiicBench() { power_on(); }

        void power_on()
        {
            g_host = std::make_unique<Host>();
            g_second_host.reset();
            g_reached = g_host.get();
            g_second_held = {};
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

        int64_t open_wait_ns() { return engine::OPEN_WAIT_NS; }

        int64_t close_wait_ns() { return 0; }

        int64_t cleanup_ns(struct kos_i2c_device const& d) { return engine::cleanup_ns(d.hz); }

        int64_t byte_ns(struct kos_i2c_device const& d) { return 9 * (1000000000 / static_cast<int64_t>(d.hz)); }

        std::vector<std::string> const& violations() { return g_host->model.violations; }
    };

    class Riic : public i2c::I2cContract<RiicBench>
    {
    protected:
        Model& model() { return g_host->model; }

        void add_device(uint16_t addr)
        {
            i2c::Target target;
            target.addr = addr;
            model().wire.targets.push_back(target);
        }

        int32_t open_device(struct kos_i2c_device* d, uint16_t addr, uint32_t hz)
        {
            struct kos_i2c_device_config cfg = {};
            cfg.hz = hz;
            cfg.addr = addr;
            return kos_i2c_device_open(d, &bus, &cfg);
        }

        int32_t write(struct kos_i2c_device* d, uint32_t n, uint8_t flags = KOS_BUS_SEG_STOP)
        {
            static unsigned char buf[8] = {1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u};
            struct kos_bus_seg seg = {};
            seg.len = static_cast<uint16_t>(n);
            seg.flags = flags;
            return kos_i2c_transfer(d, &seg, 1u, buf, n, kos_monotonic_t{model().now + 20000000}, &xferred);
        }
    };
}

uint32_t mmio_read(uintptr_t addr, uint32_t width)
{
    EXPECT_EQ(width, 1u) << "the register file is byte-mapped";
    Host* const host = host_of(addr);
    if (host == nullptr)
    {
        ADD_FAILURE() << "a read outside the window kos_window_get answered";
        return 0u;
    }
    return host->model.read(addr & (WINDOW_SIZE - 1u));
}

void mmio_write(uintptr_t addr, uint32_t width, uint32_t value)
{
    EXPECT_EQ(width, 1u) << "the register file is byte-mapped";
    Host* const host = host_of(addr);
    if (host == nullptr)
    {
        ADD_FAILURE() << "a store outside the window kos_window_get answered";
        return;
    }
    host->model.write(addr & (WINDOW_SIZE - 1u), static_cast<uint8_t>(value));
}

extern "C"
{
    int kos_periph_enable(uint32_t window)
    {
        Host& host = host_at(window);
        host.enables++;
        if (host.enable_rc == 0)
        {
            host.model.enabled = true;
        }
        return host.enable_rc;
    }

    int kos_periph_disable(uint32_t window)
    {
        Host& host = host_at(window);
        host.disables++;
        if (host.disable_rc == 0)
        {
            host.model.enabled = false;
        }
        return host.disable_rc;
    }

    uint32_t kos_periph_clock_hz(uint32_t window)
    {
        return host_at(window).clock_hz;
    }

    int kos_pinmux_set(kos_pin_t pin, uint32_t func)
    {
        if (g_second_host != nullptr and (pin == SECOND_SCL_PIN or pin == SECOND_SDA_PIN))
        {
            g_second_host->model.route(pin == SECOND_SDA_PIN, func == SELECT_WORD);
            return 0;
        }
        g_host->pinmux.push_back({pin, func, g_host->model.channel_enabled(), g_host->model.in_reset()});
        if (g_host->pinmux_rc == 0 and (pin == SCL_PIN or pin == SDA_PIN))
        {
            g_host->model.route(pin == SDA_PIN, func == SELECT_WORD);
        }
        return g_host->pinmux_rc;
    }

    int kos_notify_bind(kos_cap_t cap)
    {
        EXPECT_EQ(cap, NOTE_CAP);
        g_host->binds++;
        return g_host->bind_rc;
    }

    int kos_notify_wait(uint32_t mask, kos_monotonic_t until, uint32_t* out_bits)
    {
        if (g_second_host != nullptr and mask == 1u << SECOND_NOTE_BIT)
        {
            g_reached = g_second_host.get();
            return g_second_host->model.notify_wait(mask, until.ns);
        }
        g_reached = g_host.get();
        EXPECT_EQ(mask, 1u << NOTE_BIT);
        EXPECT_EQ(out_bits, nullptr);
        if (until.ns != 0)
        {
            if (g_host->waits_left == 0u)
            {
                return g_host->wait_rc;
            }
            if (g_host->waits_left != i2c::NO_LIMIT)
            {
                g_host->waits_left--;
            }
        }
        return g_host->model.notify_wait(mask, until.ns);
    }

    int kos_irq_discard(kos_cap_t cap)
    {
        if (g_second_host != nullptr and cap >= SECOND_LINE_CAP)
        {
            g_second_host->model.discard(static_cast<unsigned>(cap - SECOND_LINE_CAP));
            return 0;
        }
        g_host->model.discard(static_cast<unsigned>(cap - LINE_CAP));
        return g_host->discard_rc;
    }

    int64_t kickos_monotonic_now(void)
    {
        return g_reached->model.clock();
    }
}

namespace kickos::test::i2c
{
    INSTANTIATE_TYPED_TEST_SUITE_P(Riic, I2cContract, RiicBench);
}

TEST_F(Riic, open_routes_the_row_s_pins_once_the_channel_runs)
{
    ASSERT_EQ(bench.open(&bus), 0);
    ASSERT_EQ(g_host->pinmux.size(), 2u);
    Pinmux const scl = g_host->pinmux[0];
    Pinmux const sda = g_host->pinmux[1];
    EXPECT_EQ(scl.pin, SCL_PIN);
    EXPECT_EQ(scl.word, 0x30Fu);
    EXPECT_EQ(sda.pin, SDA_PIN);
    EXPECT_EQ(sda.word, 0x30Fu);
    EXPECT_TRUE(scl.channel_enabled and sda.channel_enabled) << "sec.43.2.1: no pin on the RIIC while ICE is 0";
    EXPECT_FALSE(scl.in_reset or sda.in_reset);
    EXPECT_EQ(bus.regs, Model::BASE);
    EXPECT_EQ(bus.window, PLACE);
    EXPECT_EQ(g_host->binds, 1u);
    EXPECT_EQ(model().interrupt_enables(), 0u);
}

TEST_F(Riic, open_drops_a_stale_edge_request_before_the_channel_starts)
{
    ASSERT_EQ(bench.open(&bus), 0);
    EXPECT_EQ(model().discards, 2u) << "RXI and TXI, sec.43.16.2";
}

TEST_F(Riic, close_releases_the_pins_then_stops_the_channel_and_gates_the_block)
{
    ASSERT_EQ(bench.open(&bus), 0);
    g_host->pinmux.clear();
    EXPECT_EQ(kos_i2c_bus_close(&bus), 0);
    ASSERT_EQ(g_host->pinmux.size(), 2u);
    EXPECT_EQ(g_host->pinmux[0].word, 0x200u);
    EXPECT_EQ(g_host->pinmux[1].word, 0x200u);
    EXPECT_EQ(g_host->pinmux[0].pin, SCL_PIN);
    EXPECT_TRUE(g_host->pinmux[0].channel_enabled and g_host->pinmux[1].channel_enabled)
        << "the pins leave the RIIC before ICE goes to 0";
    EXPECT_FALSE(model().channel_enabled());
    EXPECT_FALSE(model().in_reset());
    EXPECT_EQ(g_host->disables, 1u);
    EXPECT_EQ(bus.regs, 0u);
}

TEST_F(Riic, a_close_the_kernel_refuses_still_closes_the_handle_and_gates_the_block)
{
    ASSERT_EQ(bench.open(&bus), 0);
    g_host->disable_rc = -KOS_EIO;
    EXPECT_EQ(kos_i2c_bus_close(&bus), -KOS_EIO);
    EXPECT_EQ(bus.regs, 0u) << "the handle is closed on every return";

    bench.power_on();
    ASSERT_EQ(bench.open(&bus), 0);
    g_host->pinmux_rc = -KOS_EPERM;
    EXPECT_EQ(kos_i2c_bus_close(&bus), -KOS_EPERM);
    EXPECT_EQ(g_host->disables, 1u) << "the block is gated all the same";
}

TEST_F(Riic, a_failed_open_leaves_the_block_as_a_close_does)
{
    model().wire.scl_stuck = true;
    EXPECT_EQ(bench.open(&bus), -KOS_EBUSY);
    ASSERT_EQ(g_host->pinmux.size(), 4u);
    EXPECT_EQ(g_host->pinmux[2].word, 0x200u);
    EXPECT_EQ(g_host->pinmux[3].word, 0x200u);
    EXPECT_FALSE(model().channel_enabled());
    EXPECT_EQ(g_host->disables, 1u);
    EXPECT_EQ(bus.regs, 0u);
}

TEST_F(Riic, open_refuses_what_it_was_not_handed)
{
    struct kos_i2c_bus_config cfg = lines();
    bus.regs = 1u;
    EXPECT_EQ(kos_i2c_bus_open(&bus, nullptr, &cfg), -KOS_EINVAL);
    EXPECT_EQ(bus.regs, 0u) << "the handle is written on every return";
    EXPECT_EQ(kos_i2c_bus_open(&bus, BUS, nullptr), -KOS_EINVAL);
    EXPECT_EQ(kos_i2c_bus_open(&bus, "/dev/i2c9", &cfg), -KOS_ENOENT) << "no board device of that name";
    EXPECT_EQ(kos_i2c_bus_open(&bus, "/dev/spi0", &cfg), -KOS_ENOENT) << "a name of another class";
    g_held.granted = "/raw/sci2";
    EXPECT_EQ(kos_i2c_bus_open(&bus, "/dev/i2c1", &cfg), -KOS_ENOENT) << "a bus on a block that is no RIIC";
    g_held.granted = DEVICE;

    for (unsigned missing = 0u; missing < engine::LINE_COUNT; missing++)
    {
        struct kos_i2c_bus_config short_cfg = lines();
        short_cfg.irq[missing] = KOS_CAP_NONE;
        EXPECT_EQ(kos_i2c_bus_open(&bus, BUS, &short_cfg), -KOS_EINVAL) << "line " << missing;
    }
    struct kos_i2c_bus_config unbound = lines();
    unbound.notify = KOS_CAP_NONE;
    EXPECT_EQ(kos_i2c_bus_open(&bus, BUS, &unbound), -KOS_EINVAL);
    struct kos_i2c_bus_config wide = lines();
    wide.notify_bit = 32u;
    EXPECT_EQ(kos_i2c_bus_open(&bus, BUS, &wide), -KOS_EINVAL);
    EXPECT_EQ(g_host->enables, 0u) << "nothing above reached the block";

    g_held.granted = nullptr;
    EXPECT_EQ(kos_i2c_bus_open(&bus, BUS, &cfg), -KOS_EACCES) << "the device's grant is not held";
    EXPECT_EQ(g_host->binds, 0u);
}

TEST_F(Riic, an_open_the_kernel_refuses_answers_the_kernel_s_code_and_shuts_the_block)
{
    struct kos_i2c_bus_config const cfg = lines();
    g_host->bind_rc = -KOS_EBUSY;
    EXPECT_EQ(kos_i2c_bus_open(&bus, BUS, &cfg), -KOS_EINVAL) << "a notification this thread cannot bind";
    EXPECT_EQ(g_host->enables, 0u);

    bench.power_on();
    g_host->enable_rc = -KOS_EIO;
    EXPECT_EQ(kos_i2c_bus_open(&bus, BUS, &cfg), -KOS_EIO) << "a block still in module stop";

    bench.power_on();
    g_host->pinmux_rc = -KOS_EBUSY;
    EXPECT_EQ(kos_i2c_bus_open(&bus, BUS, &cfg), -KOS_EBUSY) << "a pin the kernel holds";
    EXPECT_FALSE(model().channel_enabled());

    bench.power_on();
    g_host->discard_rc = -KOS_EBADF;
    EXPECT_EQ(kos_i2c_bus_open(&bus, BUS, &cfg), -KOS_EINVAL) << "a line that is none";

    bench.power_on();
    g_host->clock_hz = 0u;
    EXPECT_EQ(kos_i2c_bus_open(&bus, BUS, &cfg), -KOS_ENOTSUP);
    EXPECT_EQ(g_host->disables, 1u);

    bench.power_on();
    g_host->clock_hz = 300000u;
    model().pclkb_hz = 300000u;
    EXPECT_EQ(kos_i2c_bus_open(&bus, BUS, &cfg), -KOS_ENOTSUP) << "a recovery past OPEN_WAIT_NS";
}

// One task on two buses in one loop. The two channels keep one time: each transfer starts from
// the later of their clocks.
TEST_F(Riic, two_buses_held_by_one_task_each_reach_only_their_own_registers)
{
    ASSERT_EQ(bench.open(&bus), 0);
    add_device(0x50u);
    ASSERT_GT(open_device(&device, 0x50u, 100000u), 0);

    g_second_host = std::make_unique<Host>();
    Model& second = g_second_host->model;
    second.has_fmpe = true;
    second.now = model().now;
    g_second_held = {SECOND_PLACE, SECOND_BASE, WINDOW_SIZE, KOS_WINDOW_DEVICE, "/raw/riic0"};
    i2c::Target far;
    far.addr = 0x51u;
    second.wire.targets.push_back(far);
    struct kos_i2c_bus_config cfg = lines();
    for (unsigned i = 0u; i < KOS_I2C_LINES_MAX; i++)
    {
        cfg.irq[i] = static_cast<kos_cap_t>(SECOND_LINE_CAP + i);
    }
    cfg.notify_bit = SECOND_NOTE_BIT;
    struct kos_i2c_bus other = {};
    ASSERT_EQ(kos_i2c_bus_open(&other, "/dev/i2c2", &cfg), 0);
    EXPECT_EQ(bus.regs, Model::BASE) << "opening the second bus moved the first";
    EXPECT_EQ(other.regs, SECOND_BASE);
    struct kos_i2c_device_config dcfg = {};
    dcfg.hz = 400000u;
    dcfg.addr = 0x51u;
    struct kos_i2c_device other_device = {};
    ASSERT_GT(kos_i2c_device_open(&other_device, &other, &dcfg), 0);

    for (unsigned char round = 0u; round < 3u; round++)
    {
        unsigned char near_byte = static_cast<unsigned char>(0x10u + round);
        unsigned char far_byte = static_cast<unsigned char>(0x20u + round);
        struct kos_bus_seg seg = {};
        seg.len = 1u;
        seg.flags = KOS_BUS_SEG_STOP;
        int64_t const start = std::max(model().now, second.now);
        model().now = start;
        second.now = start;
        ASSERT_EQ(kos_i2c_transfer(&device, &seg, 1u, &near_byte, 1u, kos_monotonic_t{start + 20000000}, &xferred), 1);
        second.now = std::max(model().now, second.now);
        ASSERT_EQ(kos_i2c_transfer(&other_device, &seg, 1u, &far_byte, 1u,
                                   kos_monotonic_t{second.now + 20000000}, &xferred), 1);
    }
    EXPECT_EQ(model().wire.targets[0].received, (std::vector<uint8_t>{0x10u, 0x11u, 0x12u}));
    EXPECT_EQ(second.wire.targets[0].received, (std::vector<uint8_t>{0x20u, 0x21u, 0x22u}));
    EXPECT_GT(model().period_ns(), second.period_ns()) << "one channel runs at the other's rate";

    EXPECT_EQ(kos_i2c_bus_close(&other), 0);
    EXPECT_FALSE(second.channel_enabled());
    EXPECT_TRUE(model().channel_enabled()) << "closing one bus stopped the other";
    EXPECT_EQ(bus.regs, Model::BASE);
    for (std::string const& what : second.violations)
    {
        ADD_FAILURE() << "the second controller forbids: " << what;
    }
}

TEST_F(Riic, open_reaches_its_registers_where_the_window_record_says)
{
    g_held.base = Model::BASE + 0x4000u;
    ASSERT_EQ(bench.open(&bus), 0);
    EXPECT_EQ(bus.regs, Model::BASE + 0x4000u);
    EXPECT_EQ(bus.window, PLACE);
    EXPECT_TRUE(model().channel_enabled());
    add_device(0x50u);
    ASSERT_GT(open_device(&device, 0x50u, 100000u), 0);
    EXPECT_EQ(write(&device, 2u), 2);
    EXPECT_EQ(kos_i2c_bus_close(&bus), 0);
    EXPECT_FALSE(model().channel_enabled());
}

TEST_F(Riic, the_peripheral_calls_take_the_place_and_an_empty_one_is_ebadf)
{
    struct kos_i2c_bus_config const cfg = lines();
    bus.regs = 1u;
    EXPECT_EQ(kos_i2c_bus_open_window(&bus, 6u, DEVICE, &cfg), -KOS_EBADF);
    EXPECT_EQ(bus.regs, 0u);
    g_held.size = 0x13u;
    EXPECT_EQ(kos_i2c_bus_open_window(&bus, PLACE, DEVICE, &cfg), -KOS_EBADF)
        << "a window one register short of the block";
    EXPECT_EQ(g_host->binds, 0u);
    EXPECT_EQ(g_host->enables, 0u);
    EXPECT_EQ(model().accesses, 0u) << "no register was reached";

    g_held.size = WINDOW_SIZE;
    g_held.place = 6u;
    ASSERT_EQ(kos_i2c_bus_open_window(&bus, 6u, DEVICE, &cfg), 0);
    EXPECT_EQ(bus.window, 6u);
    EXPECT_EQ(g_host->enables, 1u);
    add_device(0x50u);
    EXPECT_GT(open_device(&device, 0x50u, 100000u), 0) << "kos_periph_clock_hz";
    EXPECT_EQ(kos_i2c_bus_close(&bus), 0);
    EXPECT_EQ(g_host->disables, 1u);
}

TEST_F(Riic, the_name_and_the_window_reach_the_same_row)
{
    struct kos_i2c_bus_config const cfg = lines();
    ASSERT_EQ(kos_i2c_bus_open(&bus, BUS, &cfg), 0);
    void const* const by_name = bus.board;
    ASSERT_NE(by_name, nullptr);
    EXPECT_EQ(kos_i2c_bus_close(&bus), 0);

    bench.power_on();
    ASSERT_EQ(kos_i2c_bus_open_window(&bus, PLACE, DEVICE, &cfg), 0);
    EXPECT_EQ(bus.board, by_name);
    EXPECT_EQ(bus.regs, Model::BASE);
    ASSERT_EQ(g_host->pinmux.size(), 2u);
    EXPECT_EQ(g_host->pinmux[0].pin, SCL_PIN);
    EXPECT_EQ(g_host->pinmux[0].word, SELECT_WORD);
}

TEST_F(Riic, a_window_open_refuses_a_device_no_bus_is_wired_over)
{
    struct kos_i2c_bus_config const cfg = lines();
    bus.regs = 1u;
    EXPECT_EQ(kos_i2c_bus_open_window(&bus, PLACE, nullptr, &cfg), -KOS_EINVAL) << "a null device";
    EXPECT_EQ(bus.regs, 0u);
    EXPECT_EQ(kos_i2c_bus_open_window(&bus, PLACE, "/raw/riic9", &cfg), -KOS_ENOENT) << "no row over that device";
    EXPECT_EQ(kos_i2c_bus_open_window(&bus, PLACE, "/raw/sci2", &cfg), -KOS_ENOENT) << "a block that is no RIIC";
    EXPECT_EQ(kos_i2c_bus_open_window(&bus, PLACE, "/raw/riic2", &cfg), -KOS_ENOENT) << "a row of another class";
    EXPECT_EQ(kos_i2c_bus_open_window(&bus, PLACE, DEVICE, nullptr), -KOS_EINVAL);
    EXPECT_EQ(kos_i2c_bus_open_window(nullptr, PLACE, DEVICE, &cfg), -KOS_EINVAL);
    EXPECT_EQ(g_host->binds, 0u);
    EXPECT_EQ(g_host->enables, 0u);
}

TEST_F(Riic, a_pin_routed_onto_a_held_sda_leaves_no_start_latched)
{
    model().wire.stuck_until_pulses = 2u;
    ASSERT_EQ(bench.open(&bus), 0);
    EXPECT_EQ(model().wire.pulses, 2u);
    EXPECT_EQ(model().riic_resets, 2u) << "the one of the ladder, and the one that takes BBSY back down";

    bench.power_on();
    ASSERT_EQ(bench.open(&bus), 0);
    EXPECT_EQ(model().riic_resets, 1u) << "a free bus is brought up once";
}

// sec.43.11.2: an additional SCL needs BBSY 0 outside master mode.
TEST_F(Riic, open_clocks_nothing_on_a_bus_another_master_holds)
{
    model().foreign_busy = true;
    model().wire.stuck_until_pulses = 3u;
    EXPECT_EQ(bench.open(&bus), -KOS_EBUSY);
    EXPECT_EQ(model().wire.cycles, 0u);

    bench.power_on();
    model().foreign_busy = true;
    EXPECT_EQ(bench.open(&bus), -KOS_EBUSY) << "both lines high between two bytes of the other master";
    EXPECT_EQ(model().wire.log, "");
}

// sec.43.2.2, the SP note: no stop request while a restart is being generated.
TEST_F(Riic, a_restart_a_device_blocks_ends_in_the_channel_s_reset)
{
    bring_up();
    model().wire.targets[0].reply = {0x01u};
    model().restart_blocked = true;
    unsigned char buf[2] = {0x0Du, 0u};
    struct kos_bus_seg seg[2] = {};
    seg[0].len = 1u;
    seg[1].len = 1u;
    seg[1].flags = KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP;
    int64_t const until = model().now + 20000000;
    EXPECT_EQ(kos_i2c_transfer(&device, seg, 2u, buf, 2u, kos_monotonic_t{until}, &xferred), -KOS_ETIMEDOUT);
    EXPECT_EQ(xferred, 1u);
    EXPECT_LE(model().now, until + bench.cleanup_ns(device) + i2c::SAMPLE_NS);
    EXPECT_EQ(write(&device, 1u), -KOS_EBUSY) << "the device still holds the clock";
}

TEST_F(Riic, a_device_open_refuses_a_rate_its_clock_cannot_reach)
{
    ASSERT_EQ(bench.open(&bus), 0);
    EXPECT_EQ(open_device(&device, 0x50u, 10u), -KOS_ENOTSUP) << "under the divider's slowest";
    g_host->clock_hz = 0u;
    EXPECT_EQ(open_device(&device, 0x50u, 100000u), -KOS_ENOTSUP) << "a clock the chip cannot report";
}

// RIIC0 is the one channel with ICFER.FMPE (sec.43.2.6 Note 1).
TEST_F(Riic, the_channel_with_fmpe_serves_fast_mode_plus_and_the_others_round_down)
{
    uint32_t const clocks[] = {8000000u,  10000000u, 12500000u, 16000000u, 20000000u, 25000000u,
                               30000000u, 32000000u, 33000000u, 40000000u, 50000000u, 60000000u};
    struct kos_i2c_bus_config const cfg = lines();
    for (uint32_t pclkb : clocks)
    {
        SCOPED_TRACE(pclkb);
        bench.power_on();
        g_held.granted = "/raw/riic0";
        g_host->clock_hz = pclkb;
        model().pclkb_hz = pclkb;
        model().has_fmpe = true;
        add_device(0x50u);
        ASSERT_EQ(kos_i2c_bus_open(&bus, "/dev/i2c2", &cfg), 0);
        struct kos_i2c_device plus;
        int32_t const rate = open_device(&plus, 0x50u, 1000000u);
        ASSERT_GT(rate, 950000);
        EXPECT_LE(rate, 1000000);
        EXPECT_EQ(open_device(&device, 0x50u, 3400000u), rate) << "above Fast-mode Plus rounds down to it";
        ASSERT_EQ(write(&plus, 2u), 2);
        EXPECT_LE(model().phi_hz(), static_cast<uint64_t>(plus.hz) * model().counts());
        EXPECT_GE(model().low_ns(), 500) << "tLOW";
        EXPECT_GE(model().high_ns(), 260) << "tHIGH";

        struct kos_i2c_device fast;
        ASSERT_GT(open_device(&fast, 0x50u, 400000u), 0);
        EXPECT_LE(fast.hz, 400000u);
        EXPECT_EQ(write(&fast, 1u), 1) << "FMPE goes back to 0 with the rate";
        EXPECT_EQ(write(&plus, 1u), 1);
        EXPECT_LE(bench.cleanup_ns(plus), engine::CLEANUP_PERIODS * (1000000000 / rate + 1 + kickos::i2c::timing::EDGES_FMP_NS));
    }

    bench.power_on();
    add_device(0x50u);
    ASSERT_EQ(bench.open(&bus), 0);
    int32_t const fast = open_device(&device, 0x50u, 400000u);
    EXPECT_EQ(open_device(&device, 0x50u, 1000000u), fast) << "RIIC1 has no FMPE";
    EXPECT_EQ(write(&device, 1u), 1);
}

// The peripheral clocks of Table 43.5.
TEST_F(Riic, every_profile_keeps_the_scl_minima_and_never_runs_over_its_reported_rate)
{
    uint32_t const clocks[] = {8000000u,  10000000u, 12500000u, 16000000u, 20000000u, 25000000u,
                               30000000u, 32000000u, 33000000u, 40000000u, 50000000u, 60000000u};
    uint32_t const rates[] = {10000u, 50000u, 100000u, 400000u};
    for (uint32_t pclkb : clocks)
    {
        for (uint32_t hz : rates)
        {
            SCOPED_TRACE(std::to_string(hz) + " Hz at PCLKB " + std::to_string(pclkb));
            bench.power_on();
            g_host->clock_hz = pclkb;
            model().pclkb_hz = pclkb;
            add_device(0x50u);
            ASSERT_EQ(bench.open(&bus), 0);
            ASSERT_GT(open_device(&device, 0x50u, hz), 0);
            ASSERT_EQ(write(&device, 1u), 1);

            EXPECT_LE(device.hz, hz);
            EXPECT_GE(static_cast<uint64_t>(device.hz) * 100u, static_cast<uint64_t>(hz) * 95u)
                << "the fastest setting under the request";
            EXPECT_LE(model().phi_hz(), static_cast<uint64_t>(device.hz) * model().counts())
                << "the counted rate, a bus with no rise or fall time, is over the reported one";
            EXPECT_GT(static_cast<uint64_t>(model().phi_hz()) + model().counts(),
                      static_cast<uint64_t>(device.hz) * model().counts())
                << "the reported rate is the counted one, not a looser bound";
            int64_t low_min = 1300;
            int64_t high_min = 600;
            if (hz <= 100000u)
            {
                low_min = 4700;
                high_min = 4000;
            }
            EXPECT_GE(model().low_ns(), low_min) << "tLOW";
            EXPECT_GE(model().high_ns(), high_min) << "tHIGH";
            EXPECT_GE(model().low_ns(), model().high_ns()) << "Table 43.5: low is the longer side";
        }
    }
}

TEST_F(Riic, a_transfer_programs_its_device_s_rate_first_and_keeps_the_channel_enabled)
{
    bring_up();
    add_device(0x51u);
    struct kos_i2c_device fast;
    ASSERT_GT(open_device(&fast, 0x51u, 400000u), 0);
    uint32_t const resets = model().riic_resets;

    EXPECT_EQ(write(&device, 1u), 1);
    int64_t const standard = model().period_ns();
    EXPECT_EQ(write(&fast, 1u), 1);
    int64_t const quick = model().period_ns();
    EXPECT_LT(quick * 3, standard);
    EXPECT_EQ(write(&device, 1u), 1);
    EXPECT_EQ(model().period_ns(), standard);
    EXPECT_EQ(model().riic_resets, resets) << "sec.43.2.1: no ICE 0 with the pins on the channel";
}

TEST_F(Riic, a_rate_change_on_a_bus_another_master_holds_is_ebusy)
{
    bring_up();
    add_device(0x51u);
    struct kos_i2c_device fast;
    ASSERT_GT(open_device(&fast, 0x51u, 400000u), 0);
    EXPECT_EQ(write(&device, 1u), 1);

    model().wire.lose_at = 1u;
    EXPECT_EQ(write(&device, 2u), -KOS_EAGAIN);
    model().wire.lose_at = i2c::NO_LIMIT;
    model().wire.log.clear();
    EXPECT_EQ(write(&fast, 1u), -KOS_EBUSY) << "BBSY: the winner still has the bus";
    EXPECT_EQ(model().wire.log, "");
    model().bus_freed();
    EXPECT_EQ(write(&fast, 1u), 1);
}

TEST_F(Riic, every_return_leaves_no_interrupt_request_enabled)
{
    bring_up();
    EXPECT_EQ(write(&device, 3u), 3);
    EXPECT_EQ(model().interrupt_enables(), 0u);

    model().wire.targets[0].acks = 1u;
    EXPECT_EQ(write(&device, 3u), -KOS_EIO);
    EXPECT_EQ(model().interrupt_enables(), 0u);

    model().wire.targets[0].acks = i2c::NO_LIMIT;
    model().wire.targets[0].stretch_at = 0u;
    model().wire.targets[0].stretch_ns = i2c::FOREVER_NS;
    EXPECT_EQ(write(&device, 3u), -KOS_ETIMEDOUT);
    EXPECT_EQ(model().interrupt_enables(), 0u);
}

TEST_F(Riic, a_transfer_parks_between_events_and_polls_the_clock_for_the_bus_free_time_alone)
{
    bring_up();
    uint32_t const parks = model().parks;
    uint32_t const reads = model().clock_reads;
    EXPECT_EQ(write(&device, 4u), 4);
    EXPECT_GE(model().parks - parks, 4u);
    EXPECT_EQ(model().owned_clock_reads, 0u) << "no clock is read from the START to the STOP";
    int64_t const polled = (model().clock_reads - reads) * model().tick_ns;
    EXPECT_LE(polled, model().period_ns()) << "the bus free time is under one SCL period";
}

// The driver sleeps through its write segment, and a STOP another node drove ends its hold.
TEST_F(Riic, a_restart_with_the_mastership_gone_is_eio_and_counts_the_segment_before_it)
{
    bring_up();
    model().wire.targets[0].reply = {0x01u};
    model().preempt_after = 3u;
    model().preempt_ns = 4 * 9 * model().period_ns();
    model().preempt_drops_mastership = true;
    unsigned char buf[3] = {0x0Du, 0x0Eu, 0u};
    struct kos_bus_seg seg[2] = {};
    seg[0].len = 2u;
    seg[1].len = 1u;
    seg[1].flags = KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP;
    uint32_t const cycles = model().wire.cycles;
    EXPECT_EQ(transfer(seg, 2u, buf, 3u), -KOS_EIO);
    EXPECT_EQ(xferred, 2u) << "the write segment was acknowledged whole";
    EXPECT_EQ(model().wire.cycles, cycles) << "no line recovery";
}

TEST_F(Riic, a_wait_the_kernel_refuses_still_ends_the_transaction_in_a_stop)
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
            int64_t const before = model().now;
            EXPECT_EQ(write(&device, 6u), refusal);
            EXPECT_LE(xferred, model().wire.targets[0].received.size());
            if (served == 0u)
            {
                EXPECT_EQ(model().wire.log, "") << "refused before the START was on the wire";
            }
            else
            {
                EXPECT_EQ(model().wire.log.back(), 'P') << model().wire.log;
            }
            EXPECT_LE(model().now - before,
                      (served + 1u) * bench.byte_ns(device) + bench.cleanup_ns(device) + i2c::SAMPLE_NS);
            EXPECT_EQ(model().interrupt_enables(), 0u);

            g_host->waits_left = i2c::NO_LIMIT;
            EXPECT_EQ(write(&device, 1u), 1) << "the bus is left usable";
        }
    }
}

TEST_F(Riic, a_wait_refused_during_the_cleanup_does_not_cut_the_stop_short)
{
    bool reached_cleanup = false;
    for (uint32_t served = 0u; served <= 8u; served++)
    {
        SCOPED_TRACE(served);
        bring_up(i2c::HERE, 1u);
        g_host->waits_left = served;
        int32_t const rc = write(&device, 4u);
        if (rc == -KOS_EIO and g_host->waits_left == 0u)
        {
            reached_cleanup = true;
        }
        EXPECT_TRUE(rc == -KOS_EIO or rc == -KOS_ECANCELED) << rc;
        if (served != 0u)
        {
            EXPECT_EQ(model().wire.log.back(), 'P') << model().wire.log;
        }
        EXPECT_EQ(model().riic_resets, 1u) << "the STOP ended it, not the reset";
    }
    EXPECT_TRUE(reached_cleanup) << "no case refused a wait of the cleanup itself";
}

// SCL rise and fall at the Standard-mode maxima, which lengthen every period past the counted
// one.
TEST_F(Riic, the_cleanup_bound_holds_on_the_slowest_edges_the_bus_specification_allows)
{
    bring_up();
    model().edge_ns = kickos::i2c::timing::EDGES_STANDARD_NS;
    for (int forever = 0; forever < 2; forever++)
    {
        SCOPED_TRACE(forever);
        if (forever == 1)
        {
            model().wire.targets[0].stretch_at = 2u;
            model().wire.targets[0].stretch_ns = i2c::FOREVER_NS;
        }
        unsigned char buf[8] = {1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u};
        struct kos_bus_seg seg = {};
        seg.len = 8u;
        seg.flags = KOS_BUS_SEG_STOP;
        int64_t const until = model().now + 7 * 9 * model().period_ns() / 2;
        model().wire.log.clear();
        EXPECT_EQ(kos_i2c_transfer(&device, &seg, 1u, buf, 8u, kos_monotonic_t{until}, &xferred), -KOS_ETIMEDOUT);
        EXPECT_LE(model().now, until + bench.cleanup_ns(device) + i2c::SAMPLE_NS);
        if (forever == 0)
        {
            EXPECT_EQ(model().wire.log.back(), 'P') << "a healthy bus is ended by a STOP, not a reset";
            EXPECT_EQ(model().riic_resets, 1u);
        }
    }
}
