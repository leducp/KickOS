// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// One task that drives two UARTs itself: it opens both by name and waits for both in one kos_notify_wait,
// whose bits say which one to serve. Each UART sends back what it is sent, so each must return its own
// bytes, in order, and nothing of the other's.

#include <kickos/apps/given.h>
#include <kickos/driver/uart.h>
#include <kickos/kos.h>
#include <kickos/libc/fmt.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <chrono>

#include <stdint.h>
#include <stdlib.h>

namespace
{
    constexpr std::chrono::seconds LONGEST{10};
    constexpr uint32_t OTHER = 9u; // a bit of the notification no UART raises

    // A UART and the run of letters it carries.
    struct Port
    {
        char const* name;
        char first;
        uint32_t total;
        struct kos_uart uart;
        struct kos_uart_stats stats;
        uint32_t sent;
        uint32_t back;
        uint32_t wakes;

        uint32_t bit() const
        {
            return uart.event.bits;
        }
    };
    constexpr int32_t RECEIVE_FIFO = 256; // of the sim's loopback UARTs
    Port g_one = {"/dev/uart1", 'a', 1000u, {}, {}, 0u, 0u, 0u};
    Port g_two = {"/dev/uart2", 'A', 1500u, {}, {}, 0u, 0u, 0u};

    void verdict(char const* what, bool ok, int got)
    {
        char m[96];
        if (not ok)
        {
            ksnprintf(m, sizeof(m), "\n[uartpair] FAIL %s (%d)\n", what, got);
            kos::print(m);
            exit(1);
        }
        ksnprintf(m, sizeof(m), "\n[uartpair] ok - %s\n", what);
        kos::print(m);
    }

    unsigned char byte_at(Port const& p, uint32_t i)
    {
        return static_cast<unsigned char>(p.first + i % 26u);
    }

    int32_t open(Port& p)
    {
        struct kos_uart_config cfg = {};
        cfg.stats = &p.stats;
        cfg.baud = 115200u;
        cfg.data_bits = 8u;
        cfg.parity = KOS_UART_PARITY_NONE;
        cfg.stop_bits = 1u;
        return kos_uart_open(&p.uart, p.name, &cfg);
    }

    // Takes what came, then sends until the UART takes no more.
    void serve(Port& p)
    {
        unsigned char bytes[64];
        int32_t n = 0;
        do
        {
            n = kos_uart_read(&p.uart, bytes, sizeof(bytes), KOS_POLL);
            for (int32_t i = 0; i < n; i++)
            {
                if (bytes[i] != byte_at(p, p.back))
                {
                    verdict("its own bytes in order", false, static_cast<int>(p.back));
                }
                p.back++;
            }
        } while (n == static_cast<int32_t>(sizeof(bytes)));
        uint32_t have = 0u;
        uint32_t took = 0u;
        do
        {
            have = 0u;
            while (have < sizeof(bytes) and p.sent + have < p.total)
            {
                bytes[have] = byte_at(p, p.sent + have);
                have++;
            }
            took = 0u;
            int32_t const rc = kos_uart_write(&p.uart, bytes, have, KOS_POLL);
            if (rc > 0)
            {
                took = static_cast<uint32_t>(rc);
            }
            p.sent += took;
        } while (took != 0u and took == have);
    }

    // What either UART raises: one wait for both.
    struct kos_event both()
    {
        return {g_one.uart.event.notification, g_one.bit() | g_two.bit()};
    }

    // Serves the UARTs `events` names until each has all its bytes back. `before_wait` past the time they
    // take to interrupt has them all do so ahead of each wait.
    void run(uint32_t events, std::chrono::milliseconds before_wait)
    {
        Port* const ports[] = {&g_one, &g_two};
        for (Port* p : ports)
        {
            if ((events & p->bit()) != 0u)
            {
                p->sent = 0u;
                p->back = 0u;
                p->wakes = 0u;
                serve(*p);
            }
        }
        while (((events & g_one.bit()) != 0u and g_one.back < g_one.total)
               or ((events & g_two.bit()) != 0u and g_two.back < g_two.total))
        {
            kos::sleep_for(before_wait);
            uint32_t bits = 0u;
            int const rc =
                kos_event_wait(both(), kos::after(LONGEST), &bits);
            if (rc != 0 or (bits & ~events) != 0u)
            {
                verdict("a wait ended by a UART in use", false, rc);
            }
            for (Port* p : ports)
            {
                if ((bits & p->bit()) != 0u)
                {
                    p->wakes++;
                    serve(*p);
                }
            }
        }
    }

    // Sends `total` bytes and reads none of what comes back. Returns the bytes sent, or a wait's refusal.
    int32_t send_only(Port& p, int32_t total)
    {
        int32_t sent = 0;
        while (sent < total)
        {
            unsigned char const bytes[32] = {};
            int32_t n = total - sent;
            if (n > static_cast<int32_t>(sizeof(bytes)))
            {
                n = sizeof(bytes);
            }
            int32_t const took = kos_uart_write(&p.uart, bytes, static_cast<uint32_t>(n), KOS_POLL);
            if (took > 0)
            {
                sent += took;
            }
            if (took < n)
            {
                int const rc = kos_event_wait(p.uart.event, kos::after(LONGEST), nullptr);
                if (rc != 0)
                {
                    return rc;
                }
            }
        }
        return sent;
    }

    int32_t read_all(Port& p)
    {
        unsigned char bytes[64];
        int32_t back = 0;
        int32_t n = 0;
        do
        {
            n = kos_uart_read(&p.uart, bytes, sizeof(bytes), KOS_POLL);
            if (n > 0)
            {
                back += n;
            }
        } while (n == static_cast<int32_t>(sizeof(bytes)));
        return back;
    }
}

int main(int, char**)
{
    int32_t rc = open(g_one);
    verdict("the first UART open", rc == 0 and g_one.uart.baud == 115200u, rc);
    (void)send_only(g_one, 1);
    kos::sleep_for(std::chrono::milliseconds{20}); // the byte is back ahead of the first wait
    rc = kos_event_wait(g_one.uart.event, kos::after(std::chrono::seconds{1}), nullptr);
    verdict("told of a byte that came before the first wait", rc == 0 and read_all(g_one) == 1, rc);

    struct kos_event const second = kickos::apps::event("/dev/uart2");
    kos_cap_t other = KOS_CAP_NONE;
    kos_cap_t own = KOS_CAP_NONE;
    rc = kos_notify_badge(second.notification, OTHER, &other);
    if (rc == 0)
    {
        rc = kos_notify_badge(second.notification, static_cast<uint32_t>(__builtin_ctz(second.bits)), &own);
    }
    verdict("two bits raised", rc == 0 and kos_notify(other) == 0 and kos_notify(own) == 0, rc);
    rc = open(g_two);
    verdict("the second UART open", rc == 0 and g_two.uart.baud == 115200u, rc);
    uint32_t const raised = second.bits | 1u << OTHER;
    uint32_t bits = 0u;
    rc = kos_notify_wait(second.notification, raised, KOS_POLL, &bits);
    verdict("the open took neither", rc == 0 and bits == raised, static_cast<int>(bits));
    rc = kos_event_wait(both(), KOS_POLL, nullptr);
    verdict("nothing raised yet", rc == -KOS_EAGAIN, rc);
    struct kos_uart console = {};
    struct kos_uart_config cfg = {};
    cfg.stats = &g_one.stats;
    rc = kos_uart_open(&console, "/dev/uart0", &cfg);
    verdict("a UART it does not hold refused", rc == -KOS_EACCES, rc);

    // Both hold more than one interrupt's worth, so both raise their bits while the other works.
    constexpr std::chrono::milliseconds NONE{0};
    run(both().bits, NONE);
    verdict("both at once", g_one.wakes > 1u and g_two.wakes > 1u, static_cast<int>(g_one.wakes));
    rc = kos_event_wait(both(), kos::after(std::chrono::milliseconds{3}), nullptr);
    verdict("nothing from idle UARTs", rc == -KOS_ETIMEDOUT, rc);
    run(both().bits, std::chrono::milliseconds{3});
    verdict("both before each wait", g_one.wakes > 1u and g_two.wakes > 1u, static_cast<int>(g_one.wakes));
    // A bit of the idle one would end the run.
    run(g_two.bit(), NONE);
    verdict("the second alone", g_two.back == g_two.total, static_cast<int>(g_two.back));
    constexpr int32_t LOST = 44;
    rc = send_only(g_one, RECEIVE_FIFO + LOST);
    verdict("sent with nothing read", rc == RECEIVE_FIFO + LOST, rc);
    rc = read_all(g_one);
    verdict("the first of them received", rc == RECEIVE_FIFO, rc);
    rc = static_cast<int32_t>(kos_counter_load(&g_one.stats.rx_dropped));
    verdict("the others counted lost", rc == LOST, rc);
    // A host that stops this process between the two calls gives the byte the time to leave.
    rc = 0;
    for (int i = 0; i < 100 and rc == 0; i++)
    {
        (void)send_only(g_one, 1);
        rc = kos_uart_flush(&g_one.uart, KOS_POLL);
    }
    verdict("busy after a write", rc == -KOS_EAGAIN, rc);
    rc = kos_uart_flush(&g_one.uart, kos::after(std::chrono::seconds{1}));
    verdict("flushed", rc == 0 and kos_uart_flush(&g_one.uart, KOS_POLL) == 0, rc);
    kos::print("[uartpair] PASS\n");
    return 0;
}
