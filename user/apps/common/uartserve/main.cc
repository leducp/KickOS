// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// /dev/uart1 beside the console: served by a UART driver, or, with UARTSERVE_OWN, driven by
// this task itself. What the program says goes to stdout, and what it sends to the UART's own wire.
// How many bytes it receives is for whoever holds the other end to judge: on a board with nothing wired
// it receives none.

#include <kickos/driver/uart.h>
#include <kickos/kos.h>
#include <kickos/libc/fmt.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/uart.h>

#include <stdint.h>
#include <stdlib.h>

namespace
{
    constexpr uint32_t BAUD = 57600u;
    constexpr uint32_t BAUD_OFF_BY = BAUD / 100u;
    constexpr uint32_t TOO_SLOW = 1u; // past the divider of every UART with one
    constexpr uint8_t FRAMED[] = "framed\n";
    constexpr uint8_t RAW[] = "raw\n";
    constexpr uint32_t WANT = 16u;
    constexpr uint32_t UART_EVENT = 1u << 0; // /dev/uart1 is the first thing the task watches

    int g_fails = 0;

    int32_t reach(struct kos_uart* uart, struct kos_uart_config const* cfg)
    {
#if UARTSERVE_OWN
        return kos_uart_open(uart, "/dev/uart1", cfg);
#else
        return kos_uart_connect(uart, "/dev/uart1", cfg);
#endif
    }

    void verdict(char const* what, bool ok, int got)
    {
        char const* word = "PASS";
        if (not ok)
        {
            word = "FAIL";
            g_fails++;
        }
        char m[96];
        ksnprintf(m, sizeof(m), "[uartserve] %s %s (%d)\n", word, what, got);
        kos::print(m);
    }
}

int main(int, char**)
{
    struct kos_uart_stats stats = {};
    struct kos_uart_config cfg = {};
    cfg.stats = &stats;
    cfg.baud = BAUD;
    cfg.data_bits = 8u;
    cfg.parity = KOS_UART_PARITY_NONE;
    cfg.stop_bits = 1u;
    struct kos_uart uart = {};

    int32_t rc = kos_notify_bind(kos_grant_notify("/init/events"));
    verdict("bind", rc == 0, rc);
#if UARTSERVE_CONSOLE
    // -KOS_EBADF from the kernel's console.
    rc = kos_console_flush(kos::after(std::chrono::seconds{5}));
    verdict("the console served by its task", rc == 0, rc);
#endif
#if UARTSERVE_OWN
    (void)kos_notify_wait(UART_EVENT, KOS_POLL, nullptr); // arms the line, ahead of the open
#endif
    rc = reach(&uart, &cfg);
    verdict("open", rc >= static_cast<int32_t>(BAUD - BAUD_OFF_BY) and rc <= static_cast<int32_t>(BAUD + BAUD_OFF_BY), rc);
    if (rc <= 0)
    {
        exit(1);
    }
    rc = kos_uart_write(&uart, FRAMED, sizeof(FRAMED) - 1u);
    verdict("write", rc == static_cast<int32_t>(sizeof(FRAMED) - 1u), rc);
    struct kos_uart slow = {};
    cfg.baud = TOO_SLOW;
    rc = reach(&slow, &cfg);
    verdict("a rate past the divider refused", rc == -KOS_ENOTSUP, rc);
#if UARTSERVE_OWN
    rc = kos_uart_write(&uart, RAW, sizeof(RAW) - 1u);
    verdict("second write", rc == static_cast<int32_t>(sizeof(RAW) - 1u), rc);
#else
    rc = kos_send(kos_grant_endpoint("/dev/uart1"), RAW, sizeof(RAW) - 1u, KOS_NEVER);
    verdict("plain send", rc >= 0, rc);
#endif
    rc = kos_uart_flush(&uart);
    verdict("flush", rc == 0, rc);
    kos::print("[uartserve] rx ready\n");
    uint8_t got[WANT] = {};
    uint32_t n = 0u;
    kos_monotonic_t const until = kos::after(std::chrono::seconds{5});
    int waited = 0;
    while (waited == 0 and n < WANT)
    {
        rc = kos_uart_read(&uart, got + n, WANT - n);
        if (rc < 0)
        {
            break;
        }
        n += static_cast<uint32_t>(rc);
        if (n < WANT)
        {
            waited = kos_notify_wait(UART_EVENT, until, nullptr);
        }
    }
    verdict("read", rc >= 0, rc);
    // Sent back on the wire it came from.
    rc = kos_uart_write(&uart, got, n);
    verdict("received and sent back", rc == static_cast<int32_t>(n), rc);
    rc = kos_uart_flush(&uart);
    verdict("last flush", rc == 0, rc);
    rc = kos_uart_close(&uart);
    verdict("close", rc == 0, rc);
    if (g_fails != 0)
    {
        kos::print("[uartserve] FAIL\n");
        exit(1);
    }
    kos::print("[uartserve] PASS\n");
    return 0;
}
