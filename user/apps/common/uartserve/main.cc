// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A client of the packaged UART driver serving /dev/uart1 beside the console, through the calls it
// would use on a UART of its own. What it says goes to
// stdout, and what it sends through the driver to the UART's own wire. How many bytes it receives is
// for whoever holds the other end to judge: on a board with nothing wired it receives none.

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
    constexpr char RAW[] = "raw\n";
    constexpr uint32_t WANT = 16u;
    constexpr uint32_t POLLS = 1000u;

    int g_fails = 0;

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

    int32_t rc = kos_uart_open(&uart, "/dev/uart1", &cfg);
    verdict("open", rc >= static_cast<int32_t>(BAUD - BAUD_OFF_BY) and rc <= static_cast<int32_t>(BAUD + BAUD_OFF_BY), rc);
    if (rc <= 0)
    {
        exit(1);
    }
    rc = kos_uart_write(&uart, FRAMED, sizeof(FRAMED) - 1u);
    verdict("write", rc == static_cast<int32_t>(sizeof(FRAMED) - 1u), rc);
    struct kos_uart slow = {};
    cfg.baud = TOO_SLOW;
    rc = kos_uart_open(&slow, "/dev/uart1", &cfg);
    verdict("a rate past the divider refused", rc == -KOS_ENOTSUP, rc);
    rc = kos_send(kos_grant_endpoint("/dev/uart1"), RAW, sizeof(RAW) - 1u, KOS_NEVER);
    verdict("plain send", rc >= 0, rc);
    rc = kos_uart_flush(&uart);
    verdict("flush", rc == 0, rc);

    kos::print("[uartserve] rx ready\n");
    uint8_t got[WANT] = {};
    uint32_t n = 0u;
    for (uint32_t i = 0; i < POLLS and n < WANT; i++)
    {
        rc = kos_uart_read(&uart, got + n, WANT - n);
        if (rc < 0)
        {
            break;
        }
        n += static_cast<uint32_t>(rc);
        kos_sleep_for(kos_ms(5));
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
