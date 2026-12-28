// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A client of the packaged UART driver serving /dev/uart1 beside the console. What it says goes to
// stdout, and what it sends through the driver to the UART's own wire. How many bytes it receives is
// for whoever holds the other end to judge: on a board with nothing wired it receives none.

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
    constexpr uint16_t WANT = 16u;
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
    kos_cap_t const uart = kos_grant_endpoint("/dev/uart1");

    int32_t rc = kos_uart_call(uart, KOS_UART_WRITE, 0, sizeof(FRAMED) - 1u, FRAMED, nullptr, 0);
    verdict("framed write", rc == static_cast<int32_t>(sizeof(FRAMED) - 1u), rc);
    rc = kos_uart_configure(uart, BAUD, 8u, KOS_UART_PARITY_NONE, 1u);
    verdict("configure", rc >= static_cast<int32_t>(BAUD - BAUD_OFF_BY) and rc <= static_cast<int32_t>(BAUD + BAUD_OFF_BY),
            rc);
    rc = kos_uart_configure(uart, TOO_SLOW, 8u, KOS_UART_PARITY_NONE, 1u);
    verdict("a rate past the divider refused", rc == -KOS_ENOTSUP, rc);
    rc = kos_send(uart, RAW, sizeof(RAW) - 1u, KOS_NEVER);
    verdict("plain send", rc >= 0, rc);
    rc = kos_uart_call(uart, KOS_UART_DRAIN, 0, 0, nullptr, nullptr, 0);
    verdict("drain", rc == 0, rc);

    kos::print("[uartserve] rx ready\n");
    uint8_t got[WANT] = {};
    uint16_t n = 0u;
    for (uint32_t i = 0; i < POLLS and n < WANT; i++)
    {
        rc = kos_uart_call(uart, KOS_UART_READ, 0, static_cast<uint16_t>(WANT - n), nullptr, got + n,
                           static_cast<uint16_t>(WANT - n));
        if (rc < 0)
        {
            break;
        }
        n = static_cast<uint16_t>(n + rc);
        kos_sleep_for(kos_ms(5));
    }
    verdict("read", rc >= 0, rc);
    // Sent back on the wire it came from.
    rc = kos_uart_call(uart, KOS_UART_WRITE, 0, n, got, nullptr, 0);
    verdict("received and sent back", rc == static_cast<int32_t>(n), rc);
    rc = kos_uart_call(uart, KOS_UART_DRAIN, 0, 0, nullptr, nullptr, 0);
    verdict("last drain", rc == 0, rc);
    if (g_fails != 0)
    {
        kos::print("[uartserve] FAIL\n");
        exit(1);
    }
    kos::print("[uartserve] PASS\n");
    return 0;
}
