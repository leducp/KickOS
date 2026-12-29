// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// One task that drives two UARTs itself: it opens both by name and waits for both in one kos_notify_wait,
// whose bits say which one to serve. Each UART sends back what it is sent, so each must return its own
// bytes, in order, and nothing of the other's.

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

    // A UART and the run of letters it carries. `event` is its place in the composition's `watches`.
    struct Port
    {
        char const* name;
        uint32_t event;
        char first;
        uint32_t total;
        struct kos_uart uart;
        struct kos_uart_stats stats;
        uint32_t sent;
        uint32_t back;
        uint32_t wakes;
    };
    Port g_one = {"/dev/uart1", 1u << 0, 'a', 1000u, {}, {}, 0u, 0u, 0u};
    Port g_two = {"/dev/uart2", 1u << 1, 'A', 1500u, {}, {}, 0u, 0u, 0u};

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
            n = kos_uart_read(&p.uart, bytes, sizeof(bytes));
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
            took = static_cast<uint32_t>(kos_uart_write(&p.uart, bytes, have));
            p.sent += took;
        } while (took != 0u and took == have);
    }

    // Serves the UARTs `events` names until each has all its bytes back. `before_wait` past the time they
    // take to interrupt has them all do so ahead of each wait.
    void run(uint32_t events, std::chrono::milliseconds before_wait)
    {
        Port* const ports[] = {&g_one, &g_two};
        for (Port* p : ports)
        {
            if ((events & p->event) != 0u)
            {
                p->sent = 0u;
                p->back = 0u;
                p->wakes = 0u;
                serve(*p);
            }
        }
        while (((events & g_one.event) != 0u and g_one.back < g_one.total)
               or ((events & g_two.event) != 0u and g_two.back < g_two.total))
        {
            kos::sleep_for(before_wait);
            uint32_t bits = 0u;
            int const rc = kos_notify_wait(g_one.event | g_two.event, kos::after(LONGEST), &bits);
            if (rc != 0 or (bits & ~events) != 0u)
            {
                verdict("a wait ended by a UART in use", false, rc);
            }
            for (Port* p : ports)
            {
                if ((bits & p->event) != 0u)
                {
                    p->wakes++;
                    serve(*p);
                }
            }
        }
    }
}

int main(int, char**)
{
    int32_t rc = kos_notify_bind(kos_grant_notify("/init/events"));
    verdict("bind", rc == 0, rc);
    (void)kos_notify_wait(g_one.event | g_two.event, KOS_POLL, nullptr); // arms both lines, ahead of the opens
    rc = open(g_one);
    verdict("the first UART open", rc == 115200, rc);
    rc = open(g_two);
    verdict("the second UART open", rc == 115200, rc);
    struct kos_uart console = {};
    struct kos_uart_config cfg = {};
    cfg.stats = &g_one.stats;
    rc = kos_uart_open(&console, "/dev/uart0", &cfg);
    verdict("a UART it does not hold refused", rc == -KOS_EACCES, rc);

    // Both hold more than one interrupt's worth, so both raise their bits while the other works.
    constexpr std::chrono::milliseconds NONE{0};
    run(g_one.event | g_two.event, NONE);
    verdict("both at once", g_one.wakes > 1u and g_two.wakes > 1u, static_cast<int>(g_one.wakes));
    // This wait arms both lines, so that both bits come in one wait from here on.
    rc = kos_notify_wait(g_one.event | g_two.event, kos::after(std::chrono::milliseconds{3}), nullptr);
    verdict("nothing from idle UARTs", rc == -KOS_ETIMEDOUT, rc);
    run(g_one.event | g_two.event, std::chrono::milliseconds{3});
    verdict("both before each wait", g_one.wakes > 1u and g_two.wakes > 1u, static_cast<int>(g_one.wakes));
    // A bit of the idle one would end the run.
    run(g_two.event, NONE);
    verdict("the second alone", g_two.back == g_two.total, static_cast<int>(g_two.back));
    kos::print("[uartpair] PASS\n");
    return 0;
}
