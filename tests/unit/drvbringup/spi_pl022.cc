// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The PL022 engine (system/driver/pl022spi/spi_pl022.cc) with the RP2040's Pico board rows, over a
// model of two of the parts on a fake clock (RP2040 datasheet RP-008371-DS-1, 4.4). Frames move only
// while the clock does, in kos_sleep_until and kos_notify_wait. The device answers each byte with its
// complement.
//
// What this cannot witness: a real part's timing (picopi and pizero2350).

#include <kickos/driver/spi.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <kickos/chip_mmap.h>

#include "pl022_regs.h"
#include "window_fake.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <deque>
#include <functional>
#include <vector>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

namespace pl022 = kickos::pl022;
namespace mmap = kickos::rp2040::mmap;

namespace
{
    constexpr uint32_t CLOCK_HZ = 125000000u;
    constexpr kos_pin_t CS_PIN = 17u;
    constexpr uint32_t CS_BIT = 1u << CS_PIN;
    constexpr uint32_t WORD_HIGH = 0x80000u; // platform/rp2040/chip.yaml, `gpio` output
    constexpr uintptr_t SIO_SET = mmap::SIO_BASE + 0x14u;
    constexpr uintptr_t SIO_CLEAR = mmap::SIO_BASE + 0x18u;
    constexpr uint32_t SPI0_PLACE = 1u;
    constexpr uint32_t SPI1_PLACE = 2u;
    constexpr uint32_t SIO_PLACE = 3u;
    constexpr char DEVICE[] = "/raw/spi0";

    int64_t g_now = 0;
    bool g_selected = false;

    struct Frame
    {
        uint32_t data;
        bool selected;
        uint32_t cr0;
        uint32_t cpsr;
    };

    struct Part
    {
        uintptr_t base = 0u;
        uint32_t line_bit = 0u;

        uint32_t cr0 = 0u;
        uint32_t cr1 = 0u;
        uint32_t cpsr = 0u;
        uint32_t imsc = 0u;
        uint32_t dmacr = 0u;
        std::deque<uint32_t> tx;
        std::deque<uint32_t> rx;
        bool shifting = false;
        uint32_t shifter = 0u;
        int64_t received_at = 0; // the frame in the shifter reaches the receive FIFO
        bool received = false;
        int64_t idle_at = 0; // and its last edge is out

        // What a case plants.
        bool clock_dead = false;
        bool line_dead = false;

        std::vector<Frame> wire;
        size_t in_flight_max = 0u;
        uint32_t overruns = 0u;
        uint32_t misuses = 0u; // a store the part does not take in that state

        bool running() const
        {
            return (cr1 & pl022::CR1_SSE) != 0u and not clock_dead and cpsr != 0u;
        }

        int64_t bit_ns() const
        {
            int64_t const divider = static_cast<int64_t>(cpsr) * (1 + ((cr0 >> 8) & 0xFFu));
            return (divider * 1000000000 + CLOCK_HZ - 1) / CLOCK_HZ;
        }

        bool busy() const
        {
            return shifting or not tx.empty();
        }

        uint32_t ris() const
        {
            uint32_t bits = 0u;
            if (rx.size() >= pl022::RX_LEVEL)
            {
                bits |= pl022::INT_RX;
            }
            return bits;
        }

        bool line() const
        {
            return not line_dead and (ris() & imsc) != 0u;
        }

        void start()
        {
            if (shifting or tx.empty() or not running())
            {
                return;
            }
            shifter = tx.front();
            tx.pop_front();
            shifting = true;
            received = false;
            int64_t const bits = (cr0 & 0xFu) + 1;
            received_at = g_now + bit_ns() * (bits + 1);
            idle_at = received_at + bit_ns() * 2;
            wire.push_back({shifter, g_selected, cr0, cpsr});
        }

        // The next moment something changes, or INT64_MAX.
        int64_t next() const
        {
            if (not shifting or not running())
            {
                return INT64_MAX;
            }
            if (not received)
            {
                return received_at;
            }
            return idle_at;
        }

        void settle_at_now()
        {
            if (not shifting or not running())
            {
                return;
            }
            if (not received and g_now >= received_at)
            {
                received = true;
                if (rx.size() == pl022::FIFO_DEPTH)
                {
                    overruns++;
                }
                else
                {
                    uint32_t const mask = (2u << (cr0 & 0xFu)) - 1u;
                    rx.push_back(~shifter & mask);
                }
            }
            if (received and g_now >= idle_at)
            {
                shifting = false;
                start();
            }
        }

        size_t in_flight() const
        {
            size_t n = tx.size() + rx.size();
            if (shifting and not received)
            {
                n++;
            }
            return n;
        }
    };

    Part g_part[2];

    struct Edge
    {
        bool asserted;
        bool busy; // SPI0 at that moment
        uint32_t cr0;
        uint32_t cr1;
    };
    std::vector<Edge> g_edges;

    std::vector<kos_pin_t> g_muxed;
    std::vector<uint32_t> g_enabled;
    std::vector<uint32_t> g_disabled;
    int g_enable_rc = 0;
    kos_pin_t g_refused_pin = 0xFFFFu;
    int64_t g_wake_latency = 0;
    uint32_t g_late_events = 0u; // waits that expire just before their interrupt
    uint32_t g_banked = 0u;
    uint32_t g_waits = 0u;
    uint32_t g_dies_at_wait = 0u;
    uint32_t g_spurious = 0u;
    std::function<void()> g_during_wait;

    struct Death
    {
    };

    void advance(int64_t to)
    {
        while (true)
        {
            int64_t at = to;
            for (Part const& p : g_part)
            {
                at = std::min(at, p.next());
            }
            g_now = std::max(g_now, at);
            for (Part& p : g_part)
            {
                p.settle_at_now();
            }
            if (g_now >= to)
            {
                return;
            }
        }
    }

    uint32_t raised()
    {
        uint32_t bits = g_banked;
        for (Part const& p : g_part)
        {
            if (p.line())
            {
                bits |= p.line_bit;
            }
        }
        return bits;
    }

    Part* part_at(uintptr_t addr)
    {
        for (Part& p : g_part)
        {
            if (addr >= p.base and addr < p.base + pl022::EXTENT)
            {
                return &p;
            }
        }
        return nullptr;
    }

    struct kos_spi_device_config config_of(uint32_t hz, uint8_t mode = 0u, uint8_t cs = 0u)
    {
        struct kos_spi_device_config cfg = {};
        cfg.hz = hz;
        cfg.mode = mode;
        cfg.cs = cs;
        return cfg;
    }

    struct kos_spi_bus_config bus_config(uint32_t bit)
    {
        struct kos_spi_bus_config cfg = {};
        cfg.irq = 3;
        cfg.notify = 4;
        cfg.notify_bit = bit;
        return cfg;
    }

    kos_monotonic_t in_ms(int64_t ms)
    {
        return kos_after(kos_monotonic_now(), kos_ms(ms));
    }

    int32_t send_by(struct kos_spi_device* d, std::vector<uint8_t>& buf, kos_monotonic_t until)
    {
        struct kos_bus_seg const seg = {static_cast<uint16_t>(buf.size()), 0u, 0u};
        return kos_spi_transfer(d, &seg, 1u, buf.data(), static_cast<uint32_t>(buf.size()), until);
    }

    int32_t send(struct kos_spi_device* d, std::vector<uint8_t>& buf)
    {
        return send_by(d, buf, in_ms(KOS_SPI_DEADLINE_MAX_MS));
    }

    std::vector<uint8_t> pattern(size_t n, uint8_t first)
    {
        std::vector<uint8_t> out(n);
        for (size_t i = 0; i < n; i++)
        {
            out[i] = static_cast<uint8_t>(first + 7u * i);
        }
        return out;
    }

    std::vector<uint8_t> complement(std::vector<uint8_t> bytes)
    {
        for (uint8_t& b : bytes)
        {
            b = static_cast<uint8_t>(~b);
        }
        return bytes;
    }

    class SpiPl022 : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            g_now = 1000000;
            g_selected = false;
            g_part[0] = {};
            g_part[0].base = mmap::SPI0_BASE;
            g_part[0].line_bit = 1u << 0;
            g_part[1] = {};
            g_part[1].base = mmap::SPI1_BASE;
            g_part[1].line_bit = 1u << 1;
            g_edges.clear();
            g_muxed.clear();
            g_enabled.clear();
            g_disabled.clear();
            g_enable_rc = 0;
            g_refused_pin = 0xFFFFu;
            g_wake_latency = 0;
            g_late_events = 0u;
            g_banked = 0u;
            g_waits = 0u;
            g_dies_at_wait = 0u;
            g_spurious = 0u;
            g_during_wait = nullptr;
            kickos::test::g_window = {SPI0_PLACE, mmap::SPI0_BASE, 0x4000u, KOS_WINDOW_DEVICE, DEVICE};
            kickos::test::g_second = {SPI1_PLACE, mmap::SPI1_BASE, 0x4000u, KOS_WINDOW_DEVICE, nullptr};
            // kos_window_get answers for the places from 0 on without a gap.
            kickos::test::g_added = {{0u, 0x20000000u, 0x100u, KOS_WINDOW_DEVICE, nullptr},
                                     {SIO_PLACE, mmap::SIO_BASE, 0x40u, KOS_WINDOW_DEVICE, nullptr}};
            ASSERT_EQ(open_spi0(), 0);
            ASSERT_EQ(open_device(1000000u), 992063);
            g_edges.clear();
        }

        void TearDown() override
        {
            for (Part const& p : g_part)
            {
                EXPECT_LE(p.in_flight_max, pl022::FIFO_DEPTH);
                EXPECT_EQ(p.overruns, 0u);
                EXPECT_EQ(p.misuses, 0u);
            }
        }

        int32_t open_spi0()
        {
            struct kos_spi_bus_config const cfg = bus_config(0u);
            return kos_spi_bus_open(&bus_, "/dev/spi0", &cfg);
        }

        int32_t open_device(uint32_t hz, uint8_t mode = 0u)
        {
            struct kos_spi_device_config const cfg = config_of(hz, mode);
            return kos_spi_device_open(&dev_, &bus_, &cfg);
        }

        int32_t device_rc(struct kos_spi_device_config const& cfg)
        {
            struct kos_spi_device d;
            return kos_spi_device_open(&d, &bus_, &cfg);
        }

        // A transfer of `n` bytes that must succeed, whole and in order.
        void exchange(size_t n, uint8_t first)
        {
            std::vector<uint8_t> buf = pattern(n, first);
            std::vector<uint8_t> const sent = buf;
            g_part[0].wire.clear();
            ASSERT_EQ(send(&dev_, buf), static_cast<int32_t>(n));
            EXPECT_EQ(buf, complement(sent));
            ASSERT_EQ(g_part[0].wire.size(), n);
            for (size_t i = 0; i < n; i++)
            {
                EXPECT_EQ(g_part[0].wire[i].data, sent[i]) << "byte " << i;
            }
        }

        struct kos_spi_bus bus_;
        struct kos_spi_device dev_;
    };
}

uint32_t mmio_read(uintptr_t addr, uint32_t width)
{
    EXPECT_EQ(width, 4u);
    Part* const p = part_at(addr);
    if (p == nullptr)
    {
        ADD_FAILURE() << "a read of 0x" << std::hex << addr;
        return 0u;
    }
    switch (addr - p->base)
    {
        case pl022::CR0:
        {
            return p->cr0;
        }
        case pl022::CR1:
        {
            return p->cr1;
        }
        case pl022::CPSR:
        {
            return p->cpsr;
        }
        case pl022::RIS:
        {
            return p->ris();
        }
        case pl022::SR:
        {
            uint32_t bits = 0u;
            if (p->busy())
            {
                bits |= pl022::SR_BSY;
            }
            if (not p->rx.empty())
            {
                bits |= pl022::SR_RNE;
            }
            return bits;
        }
        case pl022::DR:
        {
            if (p->rx.empty())
            {
                p->misuses++;
                return 0u;
            }
            uint32_t const oldest = p->rx.front();
            p->rx.pop_front();
            return oldest;
        }
        default:
        {
            ADD_FAILURE() << "a read of register 0x" << std::hex << addr - p->base;
            return 0u;
        }
    }
}

void mmio_write(uintptr_t addr, uint32_t width, uint32_t value)
{
    EXPECT_EQ(width, 4u);
    if (addr == SIO_SET or addr == SIO_CLEAR)
    {
        EXPECT_EQ(value, CS_BIT);
        g_selected = addr == SIO_CLEAR;
        g_edges.push_back({g_selected, g_part[0].busy(), g_part[0].cr0, g_part[0].cr1});
        return;
    }
    Part* const p = part_at(addr);
    if (p == nullptr)
    {
        ADD_FAILURE() << "a write of 0x" << std::hex << addr;
        return;
    }
    bool const enabled = (p->cr1 & pl022::CR1_SSE) != 0u;
    switch (addr - p->base)
    {
        case pl022::CR0:
        {
            p->misuses += enabled; // 4.4.3.2
            p->cr0 = value;
            break;
        }
        case pl022::CPSR:
        {
            p->misuses += enabled or (value & 1u) != 0u or value < 2u or value > 254u;
            p->cpsr = value;
            break;
        }
        case pl022::CR1:
        {
            p->cr1 = value;
            p->start();
            break;
        }
        case pl022::DR:
        {
            p->misuses += p->tx.size() == pl022::FIFO_DEPTH;
            p->tx.push_back(value & ((2u << (p->cr0 & 0xFu)) - 1u));
            p->start();
            p->in_flight_max = std::max(p->in_flight_max, p->in_flight());
            break;
        }
        case pl022::IMSC:
        {
            p->imsc = value;
            break;
        }
        case pl022::ICR:
        {
            break;
        }
        case pl022::DMACR:
        {
            p->dmacr = value;
            break;
        }
        default:
        {
            ADD_FAILURE() << "a write of register 0x" << std::hex << addr - p->base;
            break;
        }
    }
}

extern "C"
{
    void gpio_test_write(uintptr_t at, uint32_t value, uint32_t width)
    {
        mmio_write(at, width, value);
    }

    uint32_t gpio_test_read(uintptr_t at, uint32_t width)
    {
        return mmio_read(at, width);
    }

    int kos_notify_bind(kos_cap_t)
    {
        return 0;
    }

    int64_t kickos_monotonic_now(void)
    {
        return g_now;
    }

    void kos_sleep_until(kos_monotonic_t until)
    {
        EXPECT_GE(until.ns, g_now);
        advance(until.ns);
    }

    int kos_notify_wait(uint32_t mask, kos_monotonic_t until, uint32_t*)
    {
        if (until.ns <= g_now)
        {
            if ((g_banked & mask) != 0u)
            {
                g_banked &= ~mask;
                return 0;
            }
            if (until.ns == KOS_POLL.ns)
            {
                return -KOS_EAGAIN;
            }
            return -KOS_ETIMEDOUT;
        }
        if (until.ns == KOS_NEVER.ns)
        {
            fprintf(stderr, "a wait with no bound on a silent line never returns\n");
            fflush(stderr);
            _Exit(1);
        }
        g_waits++;
        if (g_waits == g_dies_at_wait)
        {
            throw Death{};
        }
        if (g_during_wait)
        {
            std::function<void()> const other = std::move(g_during_wait);
            g_during_wait = nullptr;
            other();
        }
        if (g_spurious != 0u)
        {
            g_spurious--;
            advance(g_now + 1000);
            return 0;
        }
        while ((raised() & mask) == 0u)
        {
            int64_t at = until.ns;
            for (Part const& p : g_part)
            {
                at = std::min(at, p.next());
            }
            advance(at);
            if (g_now >= until.ns and (raised() & mask) == 0u)
            {
                return -KOS_ETIMEDOUT;
            }
        }
        g_banked &= ~mask;
        advance(g_now + g_wake_latency);
        if (g_late_events != 0u)
        {
            g_late_events--;
            g_banked |= mask;
            advance(until.ns);
            return -KOS_ETIMEDOUT;
        }
        return 0;
    }

    int kos_irq_ack(kos_cap_t)
    {
        return 0;
    }

    uint32_t kos_periph_clock_hz(uint32_t window)
    {
        EXPECT_TRUE(window == SPI0_PLACE or window == SPI1_PLACE);
        return CLOCK_HZ;
    }

    int kos_periph_enable(uint32_t window)
    {
        g_enabled.push_back(window);
        return g_enable_rc;
    }

    int kos_periph_disable(uint32_t window)
    {
        g_disabled.push_back(window);
        return 0;
    }

    int kos_pinmux_set(kos_pin_t pin, uint32_t word)
    {
        g_muxed.push_back(pin);
        if (pin == CS_PIN)
        {
            g_selected = (word & WORD_HIGH) == 0u;
        }
        if (pin == g_refused_pin)
        {
            return -KOS_EACCES;
        }
        return 0;
    }

    int kos_pin_trigger_set(kos_pin_t, uint32_t)
    {
        return -KOS_ENXIO;
    }

    int kos_watch(enum kos_watch_kind, uint32_t, uintptr_t, kos_cap_t, kos_cap_t*)
    {
        ADD_FAILURE() << "a chip select is not watched";
        return -KOS_EINVAL;
    }
}

TEST_F(SpiPl022, the_rate_is_the_fastest_the_divider_reaches_at_or_under_the_request)
{
    struct Case
    {
        uint32_t asked;
        int32_t rate;
    };
    Case const edges[] = {
        {UINT32_MAX, 62500000}, {62500000u, 62500000}, {62499999u, 31250000}, {31250000u, 31250000},
        {31249999u, 20833333},  {20833333u, 20833333}, {1000000u, 992063},    {992063u, 992063},
        {1923u, 1922},          {1922u, 1922},         {1921u, -KOS_ENOTSUP}, {1u, -KOS_ENOTSUP},
        {0u, -KOS_EINVAL},
    };
    for (Case const& c : edges)
    {
        EXPECT_EQ(device_rc(config_of(c.asked)), c.rate) << c.asked;
    }
    for (uint64_t asked = 1900u; asked < 70000000u; asked += asked / 97u + 1u)
    {
        int32_t best = -KOS_ENOTSUP;
        for (uint32_t cpsr = 2u; cpsr <= 254u; cpsr += 2u)
        {
            for (uint32_t scr = 0u; scr <= 255u; scr++)
            {
                uint32_t const rate = CLOCK_HZ / (cpsr * (scr + 1u));
                if (rate <= asked)
                {
                    best = std::max(best, static_cast<int32_t>(rate));
                    break;
                }
            }
        }
        ASSERT_EQ(device_rc(config_of(static_cast<uint32_t>(asked))), best) << asked;
    }
}

TEST_F(SpiPl022, a_transfer_runs_at_the_rate_its_open_reported)
{
    for (uint32_t asked : {50000000u, 3000000u, 400000u, 2000u})
    {
        int32_t const rate = open_device(asked);
        ASSERT_GT(rate, 0);
        exchange(1u, 0x11u);
        Frame const& f = g_part[0].wire[0];
        EXPECT_EQ(static_cast<int32_t>(CLOCK_HZ / (f.cpsr * (1u + (f.cr0 >> 8)))), rate) << asked;
    }
}

TEST_F(SpiPl022, each_mode_and_frame_size_has_its_own_cr0)
{
    struct Case
    {
        uint8_t mode;
        uint32_t bits;
    };
    Case const modes[] = {{0u, 0u},
                          {KOS_BUS_MODE_CPOL, 1u << 6},
                          {KOS_BUS_MODE_CPHA, 1u << 7},
                          {KOS_BUS_MODE_CPOL | KOS_BUS_MODE_CPHA, (1u << 6) | (1u << 7)}};
    for (Case const& c : modes)
    {
        ASSERT_GT(open_device(1000000u, c.mode), 0);
        exchange(5u, 0x21u);
        EXPECT_EQ(g_part[0].wire[0].cr0 & 0xFFu, c.bits | 7u) << "mode " << int{c.mode};
    }
    for (uint8_t bits = 0u; bits <= 17u; bits++)
    {
        struct kos_spi_device_config cfg = config_of(1000000u);
        cfg.word_bits = bits;
        struct kos_spi_device d;
        int32_t const rc = kos_spi_device_open(&d, &bus_, &cfg);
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
        g_part[0].wire.clear();
        std::vector<uint8_t> buf = {0x05u};
        ASSERT_EQ(send(&d, buf), 1);
        EXPECT_EQ(g_part[0].wire[0].cr0 & 0xFu, width - 1u);
        EXPECT_EQ(buf[0], static_cast<uint8_t>(~0x05u & ((1u << width) - 1u)));
    }
}

TEST_F(SpiPl022, what_the_part_or_the_board_lacks_is_refused)
{
    struct kos_spi_device_config cfg = config_of(1000000u, KOS_BUS_MODE_LSB_FIRST);
    EXPECT_EQ(device_rc(cfg), -KOS_ENOTSUP) << "least significant bit first";
    EXPECT_EQ(device_rc(config_of(1000000u, 0u, 1u)), -KOS_ENOTSUP) << "a chip select the board does not wire";
    EXPECT_EQ(device_rc(config_of(1000000u, 0x08u)), -KOS_EINVAL) << "no mode bit";
    cfg = config_of(1000000u);
    cfg.rsv = 1u;
    EXPECT_EQ(device_rc(cfg), -KOS_EINVAL) << "a reserved byte";
}

TEST_F(SpiPl022, every_length_arrives_whole_in_order_in_one_chip_select_bracket)
{
    for (uint32_t hz : {62500000u, 1000000u, 20000u})
    {
        ASSERT_GT(open_device(hz), 0);
        // How long after its interrupt the thread runs: at once, or once every FIFO is full.
        for (int64_t latency : {int64_t{0}, int64_t{10000000}})
        {
            g_wake_latency = latency;
            for (size_t n = 1u; n <= static_cast<size_t>(KOS_SPI_XFER_MAX); n++)
            {
                g_edges.clear();
                exchange(n, static_cast<uint8_t>(n));
                ASSERT_EQ(g_edges.size(), 2u) << n;
                EXPECT_TRUE(g_edges[0].asserted);
                EXPECT_FALSE(g_edges[1].asserted);
                EXPECT_FALSE(g_edges[1].busy) << "released before the last clock edge, " << n << " bytes";
                for (Frame const& f : g_part[0].wire)
                {
                    ASSERT_TRUE(f.selected) << n;
                }
            }
        }
    }
    EXPECT_EQ(g_part[0].in_flight_max, pl022::FIFO_DEPTH) << "the FIFO is used whole";
}

TEST_F(SpiPl022, the_clock_idles_at_the_device_s_level_before_its_chip_select_falls)
{
    ASSERT_GT(open_device(1000000u, 0u), 0);
    exchange(5u, 1u);
    for (uint8_t mode : {3u, 0u, 2u, 1u})
    {
        ASSERT_GT(open_device(1000000u, mode), 0);
        g_edges.clear();
        exchange(5u, 1u);
        ASSERT_EQ(g_edges.size(), 2u);
        EXPECT_EQ((g_edges[0].cr0 & pl022::CR0_SPO) != 0u, (mode & KOS_BUS_MODE_CPOL) != 0u) << "mode " << int{mode};
        EXPECT_EQ((g_edges[0].cr0 & pl022::CR0_SPH) != 0u, (mode & KOS_BUS_MODE_CPHA) != 0u) << "mode " << int{mode};
        EXPECT_EQ(g_edges[0].cr1, pl022::CR1_SSE) << "mode " << int{mode};
    }
}

TEST_F(SpiPl022, two_segments_share_one_bracket)
{
    std::vector<uint8_t> buf = pattern(13u, 3u);
    std::vector<uint8_t> const sent = buf;
    struct kos_bus_seg const seg[2] = {{3u, 0u, 0u}, {10u, 0u, 0u}};
    ASSERT_EQ(kos_spi_transfer(&dev_, seg, 2u, buf.data(), 13u, in_ms(100)), 13);
    EXPECT_EQ(buf, complement(sent));
    EXPECT_EQ(g_edges.size(), 2u);
}

TEST_F(SpiPl022, a_silent_line_ends_the_transfer_with_eio_and_the_next_one_works)
{
    for (size_t n : {4u, 8u, 9u, uint32_t{KOS_SPI_XFER_MAX}})
    {
        g_edges.clear();
        g_part[0].line_dead = true;
        int64_t const began = g_now;
        std::vector<uint8_t> buf = pattern(n, 1u);
        EXPECT_EQ(send(&dev_, buf), -KOS_EIO) << n;
        // Eight frames of twelve clocks at 992063 Hz, and 10 ms.
        EXPECT_LE(g_now - began, 10097000) << n;
        EXPECT_EQ(g_part[0].cr1, 0u) << "the block is stopped";
        EXPECT_EQ(g_part[0].imsc, 0u);
        ASSERT_EQ(g_edges.size(), 2u);
        EXPECT_FALSE(g_selected) << "and the chip select released";

        g_part[0].line_dead = false;
        exchange(n, 0x40u);
    }
}

TEST_F(SpiPl022, a_block_whose_clock_stops_is_eio_and_what_it_kept_reaches_no_device)
{
    for (size_t n : {1u, 3u, 8u, 40u})
    {
        g_part[0].clock_dead = true;
        std::vector<uint8_t> buf = pattern(n, 0x80u);
        EXPECT_EQ(send(&dev_, buf), -KOS_EIO) << n;
        EXPECT_FALSE(g_selected);
        buf = pattern(n, 0x90u);
        EXPECT_EQ(send(&dev_, buf), -KOS_EIO) << "still stopped, " << n;
        EXPECT_FALSE(g_selected);
        EXPECT_EQ(g_part[0].cr1, 0u);

        g_part[0].clock_dead = false;
        g_part[0].wire.clear();
        std::vector<uint8_t> next = pattern(6u, 0x20u);
        std::vector<uint8_t> const sent = next;
        ASSERT_EQ(send(&dev_, next), 6) << n;
        EXPECT_EQ(next, complement(sent)) << "the transfer reads its own bytes, " << n;
        std::vector<uint8_t> selected;
        for (Frame const& f : g_part[0].wire)
        {
            if (f.selected)
            {
                selected.push_back(static_cast<uint8_t>(f.data));
            }
        }
        EXPECT_EQ(selected, sent) << "the device saw its own bytes, " << n;
    }
}

TEST_F(SpiPl022, a_driver_opened_after_one_that_died_in_a_transfer_reads_its_own_bytes)
{
    std::vector<uint8_t> lost = pattern(60u, 0x80u);
    g_dies_at_wait = 3u;
    EXPECT_THROW((void)send(&dev_, lost), Death);
    g_dies_at_wait = 0u;
    ASSERT_TRUE(g_selected);

    ASSERT_EQ(open_spi0(), 0);
    EXPECT_FALSE(g_selected);
    EXPECT_FALSE(g_part[0].busy()) << "the frames it left are out";
    ASSERT_GT(open_device(1000000u), 0);
    exchange(9u, 1u);
}

// At 2000 Hz a frame of 8 bits takes 4 ms and more.
TEST_F(SpiPl022, a_deadline_inside_a_transfer_stops_the_block_and_frees_the_bus)
{
    ASSERT_GT(open_device(2000u), 0);
    for (size_t n : {3u, 8u, 60u})
    {
        g_edges.clear();
        g_part[0].wire.clear();
        kos_monotonic_t const until = in_ms(7);
        std::vector<uint8_t> buf = pattern(n, 0x80u);
        EXPECT_EQ(send_by(&dev_, buf, until), -KOS_ETIMEDOUT) << n;
        EXPECT_EQ(g_now, until.ns) << "at the deadline, " << n;
        EXPECT_EQ(g_part[0].cr1, 0u);
        EXPECT_EQ(g_part[0].imsc, 0u);
        ASSERT_EQ(g_edges.size(), 2u);
        EXPECT_FALSE(g_selected);

        std::vector<uint8_t> next = pattern(6u, 0x20u);
        std::vector<uint8_t> const sent = next;
        ASSERT_EQ(send(&dev_, next), 6) << n;
        EXPECT_EQ(next, complement(sent)) << "the transfer reads its own bytes, " << n;
        size_t selected = 0u;
        for (Frame const& f : g_part[0].wire)
        {
            if (f.selected)
            {
                selected++;
            }
        }
        EXPECT_LE(selected, n + 6u) << "what the block kept reaches no device";
    }
}

// At 2000 Hz the frames a cut transfer left take 48 ms to go, which the next one waits for.
TEST_F(SpiPl022, a_deadline_that_passes_while_old_frames_go_out_clocks_nothing)
{
    ASSERT_GT(open_device(2000u), 0);
    std::vector<uint8_t> buf = pattern(60u, 0x80u);
    ASSERT_EQ(send_by(&dev_, buf, in_ms(7)), -KOS_ETIMEDOUT);
    for (bool const begins : {false, true})
    {
        g_part[0].wire.clear();
        std::vector<uint8_t> next = pattern(6u, 0x20u);
        if (begins)
        {
            buf = pattern(60u, 0x80u);
            ASSERT_EQ(send_by(&dev_, buf, in_ms(7)), -KOS_ETIMEDOUT);
            g_part[0].wire.clear();
            EXPECT_EQ(kos_spi_begin(&dev_, in_ms(5)), -KOS_ETIMEDOUT);
        }
        else
        {
            EXPECT_EQ(send_by(&dev_, next, in_ms(5)), -KOS_ETIMEDOUT);
        }
        EXPECT_FALSE(g_selected);
        for (Frame const& f : g_part[0].wire)
        {
            EXPECT_FALSE(f.selected) << "a byte reached the device";
        }
        std::vector<uint8_t> const sent = next = pattern(6u, 0x20u);
        EXPECT_EQ(send(&dev_, next), 6) << "the control";
        EXPECT_EQ(next, complement(sent));
    }
}

TEST_F(SpiPl022, a_transaction_is_one_chip_select_bracket_around_its_transfers)
{
    ASSERT_EQ(kos_spi_begin(&dev_, in_ms(500)), 0);
    EXPECT_TRUE(g_selected);
    for (size_t n : {1u, 4u, 40u, 3u})
    {
        advance(g_now + 20000000);
        exchange(n, static_cast<uint8_t>(n));
        for (Frame const& f : g_part[0].wire)
        {
            EXPECT_TRUE(f.selected);
        }
        EXPECT_TRUE(g_selected) << "held after " << n;
    }
    EXPECT_EQ(kos_spi_end(&dev_), 0);
    EXPECT_FALSE(g_selected);
    ASSERT_EQ(g_edges.size(), 2u);
    EXPECT_FALSE(g_edges[1].busy);
    exchange(5u, 9u);
    EXPECT_EQ(g_edges.size(), 4u) << "a transfer after it has a bracket of its own";
}

TEST_F(SpiPl022, a_transaction_s_deadline_between_two_transfers_clocks_nothing_more)
{
    ASSERT_EQ(kos_spi_begin(&dev_, in_ms(5)), 0);
    exchange(4u, 1u);
    advance(g_now + 6000000);
    g_part[0].wire.clear();
    std::vector<uint8_t> buf = pattern(4u, 1u);
    EXPECT_EQ(send(&dev_, buf), -KOS_ETIMEDOUT);
    EXPECT_FALSE(g_selected);
    EXPECT_EQ(send(&dev_, buf), -KOS_ETIMEDOUT) << "to the end of it";
    EXPECT_TRUE(g_part[0].wire.empty());
    EXPECT_EQ(kos_spi_end(&dev_), -KOS_ETIMEDOUT);
    exchange(4u, 2u);
}

TEST_F(SpiPl022, a_transaction_s_deadline_cuts_a_transfer_that_asks_for_more)
{
    ASSERT_GT(open_device(2000u), 0);
    kos_monotonic_t const until = in_ms(30);
    ASSERT_EQ(kos_spi_begin(&dev_, until), 0);
    std::vector<uint8_t> buf = pattern(40u, 1u);
    EXPECT_EQ(send_by(&dev_, buf, in_ms(900)), -KOS_ETIMEDOUT);
    EXPECT_EQ(g_now, until.ns);
    EXPECT_FALSE(g_selected);
    EXPECT_EQ(kos_spi_end(&dev_), -KOS_ETIMEDOUT);
}

TEST_F(SpiPl022, a_stall_inside_a_transaction_ends_it)
{
    ASSERT_EQ(kos_spi_begin(&dev_, in_ms(500)), 0);
    g_part[0].clock_dead = true;
    std::vector<uint8_t> buf = pattern(9u, 1u);
    EXPECT_EQ(send(&dev_, buf), -KOS_EIO);
    EXPECT_FALSE(g_selected);
    g_part[0].clock_dead = false;
    g_part[0].wire.clear();
    EXPECT_EQ(send(&dev_, buf), -KOS_EIO) << "the rest of a command is not sent as a new one";
    EXPECT_TRUE(g_part[0].wire.empty());
    EXPECT_EQ(kos_spi_end(&dev_), -KOS_EIO);
    std::vector<uint8_t> const sent = buf = pattern(9u, 2u);
    EXPECT_EQ(send(&dev_, buf), 9);
    EXPECT_EQ(buf, complement(sent));
}

TEST_F(SpiPl022, the_guard_releases_at_the_end_of_its_scope_and_once)
{
    {
        kos::SpiTransaction const held(dev_, in_ms(100));
        ASSERT_EQ(held.status(), 0);
        EXPECT_TRUE(g_selected);
        kos::SpiTransaction const second(dev_, in_ms(100));
        EXPECT_EQ(second.status(), -KOS_EDEADLK);
    }
    EXPECT_FALSE(g_selected);
    EXPECT_EQ(g_edges.size(), 2u) << "the one that took nothing released nothing";
    exchange(4u, 1u);
    {
        kos::SpiTransaction const late(dev_, in_ms(1));
        advance(g_now + 2000000);
        std::vector<uint8_t> buf = pattern(4u, 1u);
        EXPECT_EQ(send(&dev_, buf), -KOS_ETIMEDOUT);
        g_edges.clear();
    }
    EXPECT_TRUE(g_edges.empty()) << "the deadline had released it";
    exchange(4u, 1u);
}

TEST_F(SpiPl022, an_interrupt_that_races_the_expiry_is_progress)
{
    g_late_events = 2u;
    exchange(30u, 5u);
    EXPECT_EQ(g_late_events, 0u);
    EXPECT_EQ(g_banked, 0u) << "no late bit is left";
}

TEST_F(SpiPl022, a_wake_with_nothing_received_is_waited_out)
{
    g_spurious = 5u;
    exchange(30u, 9u);
    g_spurious = 5u;
    exchange(4u, 9u);
}

TEST_F(SpiPl022, wakes_with_nothing_received_do_not_put_the_bound_off)
{
    g_part[0].line_dead = true;
    g_spurious = 1000000u;
    int64_t const began = g_now;
    std::vector<uint8_t> buf = pattern(4u, 1u);
    g_part[0].clock_dead = true;
    EXPECT_EQ(send(&dev_, buf), -KOS_EIO);
    EXPECT_LE(g_now - began, 10098000);
}

TEST_F(SpiPl022, two_buses_run_at_once_each_on_its_own_profile)
{
    struct kos_spi_bus second;
    struct kos_spi_bus_config const cfg = bus_config(1u);
    ASSERT_EQ(kos_spi_bus_open_window(&second, SPI1_PLACE, nullptr, &cfg), 0);
    struct kos_spi_device_config const dcfg =
        config_of(4000000u, KOS_BUS_MODE_CPOL | KOS_BUS_MODE_CPHA, KOS_SPI_CS_NONE);
    struct kos_spi_device other;
    ASSERT_EQ(kos_spi_device_open(&other, &second, &dcfg), 3906250);

    std::vector<uint8_t> inner = pattern(50u, 0xA0u);
    std::vector<uint8_t> const inner_sent = inner;
    g_during_wait = [&]() { EXPECT_EQ(send(&other, inner), 50); };
    exchange(100u, 0x30u);
    EXPECT_EQ(inner, complement(inner_sent));
    ASSERT_EQ(g_part[1].wire.size(), 50u);
    EXPECT_EQ(g_part[1].wire[0].cr0 & 0xFFu, 0xC7u);
    EXPECT_EQ(g_part[0].wire[99].cr0 & 0xFFu, 0x07u);

    ASSERT_EQ(kos_spi_bus_close(&second), 0);
    exchange(10u, 0x31u);
    struct kos_spi_device_config const wired = config_of(4000000u);
    EXPECT_EQ(kos_spi_device_open(&other, &second, &wired), -KOS_EINVAL) << "closed";
}

TEST_F(SpiPl022, a_bus_no_board_row_wires_has_no_chip_select)
{
    struct kos_spi_bus second;
    struct kos_spi_bus_config const cfg = bus_config(1u);
    ASSERT_EQ(kos_spi_bus_open_window(&second, SPI1_PLACE, nullptr, &cfg), 0);
    struct kos_spi_device_config const dcfg = config_of(4000000u);
    struct kos_spi_device other;
    EXPECT_EQ(kos_spi_device_open(&other, &second, &dcfg), -KOS_ENOTSUP);
}

TEST_F(SpiPl022, close_stops_the_block_releases_the_chip_select_and_is_idempotent)
{
    exchange(9u, 1u);
    g_edges.clear();
    ASSERT_EQ(kos_spi_bus_close(&bus_), 0);
    EXPECT_EQ(g_part[0].cr1, 0u);
    EXPECT_EQ(g_part[0].imsc, 0u);
    ASSERT_EQ(g_edges.size(), 1u);
    EXPECT_FALSE(g_edges[0].asserted);
    EXPECT_EQ(g_disabled, std::vector<uint32_t>{SPI0_PLACE});

    EXPECT_EQ(kos_spi_bus_close(&bus_), 0);
    EXPECT_EQ(g_disabled.size(), 1u);
    std::vector<uint8_t> buf = {1u};
    EXPECT_EQ(send(&dev_, buf), -KOS_EINVAL);

    ASSERT_EQ(open_spi0(), 0);
    ASSERT_GT(open_device(1000000u), 0);
    exchange(9u, 2u);
}

TEST_F(SpiPl022, the_open_routes_the_board_s_pins_once_the_block_answers)
{
    g_muxed.clear();
    g_part[0].dmacr = 3u;
    ASSERT_EQ(open_spi0(), 0);
    EXPECT_EQ(g_muxed, (std::vector<kos_pin_t>{17u, 18u, 19u, 16u})) << "the chip select, SCK, MOSI, MISO";
    EXPECT_EQ(g_part[0].dmacr, 0u);
}

TEST_F(SpiPl022, a_refused_open_leaves_the_bus_closed)
{
    struct kos_spi_bus_config const good = bus_config(0u);
    struct kos_spi_bus_config cfg = good;
    cfg.irq = KOS_CAP_NONE;
    EXPECT_EQ(kos_spi_bus_open(&bus_, "/dev/spi0", &cfg), -KOS_EINVAL) << "no line";
    cfg = good;
    cfg.notify = KOS_CAP_NONE;
    EXPECT_EQ(kos_spi_bus_open(&bus_, "/dev/spi0", &cfg), -KOS_EINVAL) << "no notification";
    EXPECT_EQ(bus_.regs, 0u);

    EXPECT_EQ(kos_spi_bus_open(&bus_, "/dev/spi1", &good), -KOS_ENOENT) << "no such row";
    EXPECT_EQ(kos_spi_bus_open_window(&bus_, SPI1_PLACE, "/raw/spi1", &good), -KOS_ENOENT) << "no row over it";
    EXPECT_EQ(kos_spi_bus_open_window(&bus_, 9u, DEVICE, &good), -KOS_EBADF) << "no such window";
    kickos::test::g_window.size = 0x20u;
    EXPECT_EQ(open_spi0(), -KOS_EBADF) << "a window shorter than the registers";
    kickos::test::g_window.size = 0x4000u;

    g_enable_rc = -KOS_EIO;
    EXPECT_EQ(open_spi0(), -KOS_EIO) << "held in reset";
    g_enable_rc = 0;
    g_refused_pin = 19u;
    EXPECT_EQ(open_spi0(), -KOS_EACCES) << "a pin another task holds";
    g_refused_pin = 0xFFFFu;
    kickos::test::g_added.pop_back();
    EXPECT_EQ(open_spi0(), -KOS_EACCES) << "no window over the chip select's port";
    EXPECT_EQ(bus_.regs, 0u);
}

TEST_F(SpiPl022, a_block_that_never_goes_idle_is_not_opened)
{
    g_part[0].clock_dead = true;
    std::vector<uint8_t> buf = pattern(9u, 1u);
    ASSERT_EQ(send(&dev_, buf), -KOS_EIO);
    EXPECT_EQ(open_spi0(), -KOS_EIO);
    EXPECT_EQ(bus_.regs, 0u);
}
