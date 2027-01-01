// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A host for one SPI engine: a fake clock, controllers that clock frames as it runs, and the kernel calls the
// engine makes. Frames move only while the clock does, in the sleeps, kos_notify_wait, and where the model of a
// polled controller moves it. The device answers each frame with its complement. It defines public kos_* names and the accessors of
// drvbringup/seam and gpio/model, so one source of a test program includes it.

#ifndef KICKOS_TESTS_UNIT_COMMON_SPI_HOST_H
#define KICKOS_TESTS_UNIT_COMMON_SPI_HOST_H

#include <kickos/driver/spi.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <deque>
#include <functional>
#include <utility>
#include <vector>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

namespace kickos::test::spi
{
    // One frame as it went out.
    struct Frame
    {
        uint32_t data;
        bool selected;
        bool cpol;
        bool cpha;
        uint32_t bits;
        uint32_t divider;
        bool whole;  // its last clock edge went out
        bool second; // the second chip select was asserted
    };

    inline int64_t g_now = 0;
    inline bool g_selected = false; // the board's own chip select
    inline bool g_second = false;   // and the second, where a case wires one

    // One controller, of which a model adds the registers.
    struct Part
    {
        virtual ~Part() = default;

        // The registers' say.
        virtual bool enabled() const = 0;
        virtual bool stopped() const // what an engine owes after a refusal
        {
            return not enabled();
        }
        virtual bool interrupts() const = 0; // a source is unmasked
        virtual bool raises() const = 0;     // and stands
        virtual bool cpol() const = 0;
        virtual bool cpha() const = 0;
        virtual uint32_t bits() const = 0;
        virtual uint32_t divider() const = 0; // 0 for no bit clock
        virtual bool selects() const          // a frame may start
        {
            return true;
        }
        virtual uint32_t read(uintptr_t offset) = 0;
        virtual void write(uintptr_t offset, uint32_t value) = 0;
        virtual void write_privileged(uintptr_t offset, uint32_t) // kos_periph_reg_write
        {
            ADD_FAILURE() << "no register of this part needs the kernel, 0x" << std::hex << offset;
        }
        virtual void power(bool on) = 0;
        virtual void frame_starts() {} // ahead of its first edge
        virtual void frame_received() {}
        virtual void frame_ends() {}

        uintptr_t base = 0u;
        uint32_t extent = 0u;
        uint32_t line_bit = 0u;
        uint32_t clock_hz = 0u;
        size_t depth = 0u;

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
        uint32_t misuses = 0u; // an access the part does not take in that state

        bool running() const
        {
            return enabled() and not clock_dead and divider() != 0u;
        }

        int64_t bit_ns() const
        {
            return (static_cast<int64_t>(divider()) * 1000000000 + clock_hz - 1) / clock_hz;
        }

        bool busy() const
        {
            return shifting or not tx.empty();
        }

        bool line() const
        {
            return not line_dead and raises();
        }

        uint32_t frame_mask() const
        {
            return (1u << bits()) - 1u;
        }

        void start()
        {
            if (shifting or tx.empty() or not running() or not selects())
            {
                return;
            }
            shifter = tx.front();
            tx.pop_front();
            frame_starts();
            shifting = true;
            received = false;
            received_at = g_now + bit_ns() * (bits() + 1);
            idle_at = received_at + bit_ns() * 2;
            wire.push_back({shifter, g_selected, cpol(), cpha(), bits(), divider(), false, g_second});
        }

        void push(uint32_t value)
        {
            misuses += tx.size() == depth;
            tx.push_back(value & frame_mask());
            start();
            size_t n = tx.size() + rx.size();
            if (shifting and not received)
            {
                n++;
            }
            in_flight_max = std::max(in_flight_max, n);
        }

        uint32_t pop()
        {
            if (rx.empty())
            {
                misuses++;
                return 0u;
            }
            uint32_t const oldest = rx.front();
            rx.pop_front();
            return oldest;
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
                if (rx.size() == depth)
                {
                    overruns++;
                }
                else
                {
                    rx.push_back(~shifter & frame_mask());
                }
                frame_received();
            }
            if (received and g_now >= idle_at)
            {
                shifting = false;
                if (not wire.empty())
                {
                    wire.back().whole = true;
                }
                frame_ends();
                start();
            }
        }
    };

    // What of the board the engine reaches beside its controller.
    struct Board
    {
        virtual ~Board() = default;
        virtual uint32_t port_read(uintptr_t at) = 0;
        virtual void port_write(uintptr_t at, uint32_t value) = 0; // moves the chip select through select()
        virtual void pad_write(kos_pin_t pin, uint32_t word) = 0;
    };

    // A move of a chip select, and the first controller at that moment.
    struct Edge
    {
        bool asserted;
        bool busy;
        bool cpol;
        bool cpha;
        bool enabled;
        bool second;
    };

    struct Death
    {
    };

    // How a case ends the thread. A cancelled one is told by the wait it is in, which ends early or in its own time,
    // and ends at its next system call, as one cancelled outside a wait does. SLAIN, it ends ahead of any store too.
    enum class End
    {
        NEVER,
        SLAIN,
        CANCELLED,
        CANCELLED_LATE
    };

    // How far into its wait a thread is cancelled: in the middle of a byte at 1 MHz.
    constexpr int64_t CANCEL_NS = 2000;

    constexpr kos_pin_t NO_PIN = 0xFFFFu;

    inline std::vector<Part*> g_parts;
    inline Board* g_board = nullptr;
    inline std::vector<Edge> g_edges;
    inline std::vector<kos_pin_t> g_muxed;
    inline std::vector<uint32_t> g_disabled;
    inline std::vector<std::pair<uint32_t, Part*>> g_places; // a window's place, and what is there
    inline int g_enable_rc = 0;
    inline uint32_t g_clock_hz = 0u;
    inline kos_pin_t g_refused_pin = NO_PIN;
    inline int64_t g_wake_latency = 0;
    inline int64_t g_clock_cost = 0; // what the thread spends around a read of the clock
    inline uint32_t g_late_events = 0u; // waits that expire just before their interrupt
    constexpr kos_cap_t NOTE = 0x51; // the notification a test's bus names
    inline uint32_t g_banked = 0u;
    inline uint32_t g_waits = 0u;
    inline int64_t g_dies_at = 0; // when the thread is killed, 0 for never
    inline uint32_t g_spurious = 0u;
    inline std::function<void()> g_during_wait;
    inline End g_end = End::NEVER;
    inline uint32_t g_calls_left = 0u; // what it goes through ahead of that
    inline bool g_cancelled = false;
    inline bool g_told = false; // a wait answered -KOS_ECANCELED
    inline bool g_clock_is_a_call = true; // KICKOS_CLOCK_USER is not set
    inline bool g_cancel_a_poll = false; // the next one is where the thread is told
    inline bool g_both_selected = false;

    inline void reset_host()
    {
        g_now = 1000000;
        g_selected = false;
        g_second = false;
        g_parts.clear();
        g_board = nullptr;
        g_edges.clear();
        g_muxed.clear();
        g_disabled.clear();
        g_places.clear();
        g_enable_rc = 0;
        g_refused_pin = NO_PIN;
        g_wake_latency = 0;
        g_clock_cost = 0;
        g_late_events = 0u;
        g_banked = 0u;
        g_waits = 0u;
        g_dies_at = 0;
        g_spurious = 0u;
        g_during_wait = nullptr;
        g_end = End::NEVER;
        g_calls_left = 0u;
        g_cancelled = false;
        g_told = false;
        g_cancel_a_poll = false;
        g_clock_is_a_call = true;
        g_both_selected = false;
    }

    // The level a chip select's pin now drives.
    inline void select(bool asserted, bool second = false)
    {
        bool* line = &g_selected;
        if (second)
        {
            line = &g_second;
        }
        if (asserted == *line)
        {
            return;
        }
        Part const& p = *g_parts[0];
        *line = asserted;
        g_both_selected = g_both_selected or (g_selected and g_second);
        g_edges.push_back({asserted, p.busy(), p.cpol(), p.cpha(), p.enabled(), second});
    }

    enum class Call
    {
        PARKS,
        RETURNS,
        READS_THE_CLOCK,
        STORES // no call: where a slain thread may end too
    };

    // Each system call, each read of the clock and each store to a register. True where the thread is cancelled in
    // this one.
    inline bool enter(Call call)
    {
        if (call == Call::STORES and g_end != End::SLAIN)
        {
            return false;
        }
        bool const is_a_call = call != Call::STORES and (call != Call::READS_THE_CLOCK or g_clock_is_a_call);
        if (is_a_call and g_cancelled)
        {
            EXPECT_FALSE(g_told) << "a system call after a wait that answered -KOS_ECANCELED";
            throw Death{};
        }
        if (g_end == End::NEVER)
        {
            return false;
        }
        if (g_calls_left != 0u)
        {
            g_calls_left--;
            return false;
        }
        bool const slain = g_end == End::SLAIN;
        g_cancelled = not slain;
        if (slain or (is_a_call and call != Call::PARKS))
        {
            g_end = End::NEVER;
            throw Death{};
        }
        return true;
    }

    // The calls to come are another thread's.
    inline void next_thread()
    {
        g_end = End::NEVER;
        g_cancelled = false;
        g_told = false;
    }

    inline void advance(int64_t to)
    {
        if (g_dies_at != 0 and to >= g_dies_at)
        {
            int64_t const at = g_dies_at;
            g_dies_at = 0;
            advance(at);
            throw Death{};
        }
        while (true)
        {
            int64_t at = to;
            for (Part const* p : g_parts)
            {
                at = std::min(at, p->next());
            }
            g_now = std::max(g_now, at);
            for (Part* p : g_parts)
            {
                p->settle_at_now();
            }
            if (g_now >= to)
            {
                return;
            }
        }
    }

    inline uint32_t raised()
    {
        uint32_t bits = g_banked;
        for (Part const* p : g_parts)
        {
            if (p->line())
            {
                bits |= p->line_bit;
            }
        }
        return bits;
    }

    inline Part* part_at(uintptr_t addr)
    {
        for (Part* p : g_parts)
        {
            if (addr >= p->base and addr < p->base + p->extent)
            {
                return p;
            }
        }
        return nullptr;
    }

    inline Part* part_of(uint32_t window)
    {
        for (std::pair<uint32_t, Part*> const& place : g_places)
        {
            if (place.first == window)
            {
                return place.second;
            }
        }
        ADD_FAILURE() << "no controller has its window at place " << window;
        return nullptr;
    }

    inline int wait_line(uint32_t mask, kos_monotonic_t until)
    {
        if (until.ns <= g_now)
        {
            // A line that is up already ends a wait whose deadline passed.
            if (until.ns != KOS_POLL.ns and (raised() & mask & ~g_banked) != 0u)
            {
                advance(g_now + g_wake_latency);
                return 0;
            }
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
            for (Part const* p : g_parts)
            {
                at = std::min(at, p->next());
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
}

uint32_t mmio_read(uintptr_t addr, uint32_t width)
{
    EXPECT_EQ(width, 4u);
    kickos::test::spi::Part* const p = kickos::test::spi::part_at(addr);
    if (p == nullptr)
    {
        ADD_FAILURE() << "a read of 0x" << std::hex << addr;
        return 0u;
    }
    return p->read(addr - p->base);
}

void mmio_write(uintptr_t addr, uint32_t width, uint32_t value)
{
    (void)kickos::test::spi::enter(kickos::test::spi::Call::STORES);
    EXPECT_EQ(width, 4u);
    kickos::test::spi::Part* const p = kickos::test::spi::part_at(addr);
    if (p == nullptr)
    {
        ADD_FAILURE() << "a write of 0x" << std::hex << addr;
        return;
    }
    p->write(addr - p->base, value);
}

extern "C"
{
    void gpio_test_write(uintptr_t at, uint32_t value, uint32_t width)
    {
        (void)kickos::test::spi::enter(kickos::test::spi::Call::STORES);
        EXPECT_EQ(width, 4u);
        kickos::test::spi::g_board->port_write(at, value);
    }

    uint32_t gpio_test_read(uintptr_t at, uint32_t width)
    {
        EXPECT_EQ(width, 4u);
        return kickos::test::spi::g_board->port_read(at);
    }

    int64_t kickos_monotonic_now(void)
    {
        (void)kickos::test::spi::enter(kickos::test::spi::Call::READS_THE_CLOCK);
        kickos::test::spi::advance(kickos::test::spi::g_now + kickos::test::spi::g_clock_cost);
        return kickos::test::spi::g_now;
    }

    void kos_sleep_for(kos_duration_t d)
    {
        kos_sleep_until({kickos::test::spi::g_now + d.ns});
    }

    void kos_sleep_until(kos_monotonic_t until)
    {
        using namespace kickos::test::spi;
        if (enter(Call::PARKS) and g_end == End::CANCELLED)
        {
            until.ns = std::min(until.ns, g_now + CANCEL_NS);
        }
        advance(until.ns);
    }

    int kos_notify_wait(kos_cap_t notify, uint32_t mask, kos_monotonic_t until, uint32_t*)
    {
        using namespace kickos::test::spi;
        if (notify != NOTE)
        {
            return -KOS_EBADF;
        }
        Call call = Call::PARKS;
        if (until.ns <= g_now)
        {
            call = Call::RETURNS;
        }
        bool const ends = enter(call);
        if (g_cancel_a_poll and until.ns == KOS_POLL.ns)
        {
            g_cancel_a_poll = false;
            g_cancelled = true;
            g_told = true;
            return -KOS_ECANCELED;
        }
        if (not ends)
        {
            return wait_line(mask, until);
        }
        if (g_end == End::CANCELLED)
        {
            advance(std::min(until.ns, g_now + CANCEL_NS));
        }
        else if (wait_line(mask, until) == 0)
        {
            g_banked |= mask; // a cancelled wait takes nothing
        }
        g_told = true;
        return -KOS_ECANCELED;
    }

    int kos_irq_ack(kos_cap_t)
    {
        return 0;
    }

    uint32_t kos_periph_clock_hz(uint32_t window)
    {
        (void)kickos::test::spi::enter(kickos::test::spi::Call::RETURNS);
        (void)kickos::test::spi::part_of(window);
        return kickos::test::spi::g_clock_hz;
    }

    int kos_periph_enable(uint32_t window)
    {
        (void)kickos::test::spi::enter(kickos::test::spi::Call::RETURNS);
        kickos::test::spi::Part* const p = kickos::test::spi::part_of(window);
        if (p != nullptr and kickos::test::spi::g_enable_rc == 0)
        {
            p->power(true);
        }
        return kickos::test::spi::g_enable_rc;
    }

    int kos_periph_disable(uint32_t window)
    {
        (void)kickos::test::spi::enter(kickos::test::spi::Call::RETURNS);
        kickos::test::spi::Part* const p = kickos::test::spi::part_of(window);
        if (p != nullptr)
        {
            p->power(false);
        }
        kickos::test::spi::g_disabled.push_back(window);
        return 0;
    }

    int kos_periph_reg_write(uint32_t window, uint32_t offset, uint32_t value)
    {
        (void)kickos::test::spi::enter(kickos::test::spi::Call::RETURNS);
        kickos::test::spi::Part* const p = kickos::test::spi::part_of(window);
        if (p != nullptr)
        {
            p->write_privileged(offset, value);
        }
        return 0;
    }

    int kos_pinmux_set(kos_pin_t pin, uint32_t word)
    {
        (void)kickos::test::spi::enter(kickos::test::spi::Call::RETURNS);
        kickos::test::spi::g_muxed.push_back(pin);
        if (pin == kickos::test::spi::g_refused_pin)
        {
            return -KOS_EACCES;
        }
        kickos::test::spi::g_board->pad_write(pin, word);
        return 0;
    }

    int kos_pin_trigger_set(kos_pin_t, uint32_t)
    {
        return -KOS_ENXIO;
    }

    int kos_notify_badge(kos_cap_t, uint32_t, kos_cap_t*)
    {
        ADD_FAILURE() << "no engine watches a pin";
        return -KOS_ENOSYS;
    }

    int kos_handle_close(kos_cap_t)
    {
        ADD_FAILURE() << "no engine watches a pin";
        return -KOS_ENOSYS;
    }

    int kos_watch(enum kos_watch_kind, uint32_t, uintptr_t, kos_cap_t, kos_cap_t*)
    {
        ADD_FAILURE() << "a chip select is not watched";
        return -KOS_EINVAL;
    }
}

#endif
