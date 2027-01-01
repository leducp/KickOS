// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A client of a served UART that never polls: it waits for its bytes, for room after a short write and
// for the driver's end on the one bit its composition's `watches` gives it. loopuart sends back what it
// is sent. It is ended once, and its restarted instance is connected again.

#include <kickos/driver/uart.h>
#include <kickos/kos.h>
#include <kickos/libc/fmt.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <stdint.h>
#include <stdlib.h>

namespace
{
    constexpr char NAME[] = "/svc/loop";
    constexpr std::chrono::seconds LONGEST{10};
    constexpr int32_t BAUD = 115200;
    // Several times what the driver queues, each way.
    constexpr uint32_t TOTAL = 4000u;
    constexpr uint8_t END = 0x18u;

    // The driver's deaths before this task starts, which leave it no restart.
#ifndef UARTWATCH_DEATHS
#define UARTWATCH_DEATHS 0u
#endif

    // The most bytes on their way at once. A driver with a line to receive from loses what comes past its
    // queue, where loopuart leaves it waiting.
#ifndef UARTWATCH_AHEAD
#define UARTWATCH_AHEAD TOTAL
#endif

    struct kos_uart_stats g_stats = {};
    struct kos_uart g_uart = {};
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
        ksnprintf(m, sizeof(m), "[uartwatch] %s %s (%d)\n", word, what, got);
        kos::print(m);
    }

    int32_t connect()
    {
        struct kos_uart_config cfg = {};
        cfg.stats = &g_stats;
        cfg.baud = BAUD;
        cfg.data_bits = 8u;
        cfg.parity = KOS_UART_PARITY_NONE;
        cfg.stop_bits = 1u;
        int32_t const rc = kos_uart_connect(&g_uart, NAME, &cfg, kos::after(LONGEST));
        if (rc != 0)
        {
            return rc;
        }
        return static_cast<int32_t>(g_uart.baud);
    }

    int wait_event()
    {
        return kos_event_wait(g_uart.event, kos::after(LONGEST), nullptr);
    }

    // The bytes a call moved, 0 for none now, or its refusal.
    int32_t moved(int32_t rc)
    {
        if (rc == -KOS_EAGAIN)
        {
            return 0;
        }
        return rc;
    }

    unsigned char byte_at(uint32_t i)
    {
        return static_cast<unsigned char>('a' + i % 26u);
    }

    // Sends `total` bytes and takes them back in order, waiting wherever neither moves. Returns the
    // bytes that came back, or a refusal.
    int32_t round_trip(uint32_t total)
    {
        uint32_t sent = 0u;
        uint32_t back = 0u;
        while (back < total)
        {
            unsigned char out[300];
            uint32_t n = 0u;
            while (n < sizeof(out) and sent + n < total and sent + n - back < UARTWATCH_AHEAD)
            {
                out[n] = byte_at(sent + n);
                n++;
            }
            int32_t const took = moved(kos_uart_write(&g_uart, out, n, KOS_POLL));
            if (took < 0)
            {
                return took;
            }
            sent += static_cast<uint32_t>(took);
            bool const cut = static_cast<uint32_t>(took) < n;
            unsigned char in[300];
            int32_t const got = moved(kos_uart_read(&g_uart, in, sizeof(in), KOS_POLL));
            if (got < 0)
            {
                return got;
            }
            for (int32_t i = 0; i < got; i++)
            {
                if (in[i] != byte_at(back))
                {
                    return -KOS_EIO;
                }
                back++;
            }
            if (got == 0 and (cut or n == 0u))
            {
                int const rc = wait_event();
                if (rc != 0)
                {
                    return rc;
                }
            }
        }
        return static_cast<int32_t>(back);
    }

    // Sends without reading, and waits after each write cut short. loopuart sends no zero byte back, so
    // over it nothing but room ends a wait. A loopback UART sends all of them back, and those end one too.
    // Returns the bytes sent, or a refusal.
    int32_t send_only(uint32_t total)
    {
        unsigned char const out[300] = {};
        uint32_t sent = 0u;
        while (sent < total)
        {
            uint32_t n = total - sent;
            if (n > sizeof(out))
            {
                n = sizeof(out);
            }
            int32_t const took = moved(kos_uart_write(&g_uart, out, n, KOS_POLL));
            if (took < 0)
            {
                return took;
            }
            sent += static_cast<uint32_t>(took);
            if (static_cast<uint32_t>(took) < n)
            {
                int const rc = wait_event();
                if (rc != 0)
                {
                    return rc;
                }
            }
        }
        return static_cast<int32_t>(sent);
    }
}

int main(int, char**)
{
    int32_t rc = connect();
    verdict("open", rc == BAUD, rc);
    rc = round_trip(TOTAL);
    verdict("sent and received", rc == static_cast<int32_t>(TOTAL), rc);
    rc = send_only(TOTAL);
    verdict("sent, waiting after each short write", rc == static_cast<int32_t>(TOTAL), rc);

    struct kos_task_status st = {};
    rc = kos_task_status(0, &st);
    verdict("status", rc == 0 and st.deaths == UARTWATCH_DEATHS, rc);
    if (st.restarts_left != 0u)
    {
        rc = kos_uart_write(&g_uart, &END, 1u, KOS_POLL);
        // Where the driver ends before it answers, the call is told so.
        verdict("end sent", rc == 1 or rc == -KOS_EPIPE, rc);
        rc = 0;
        while (rc == 0 and st.deaths == 0u)
        {
            rc = wait_event();
            (void)kos_task_status(0, &st);
        }
        verdict("told of the driver's end", rc == 0 and st.deaths == 1u, rc);
        rc = connect();
        verdict("open again", rc == BAUD, rc);
        rc = round_trip(TOTAL);
        verdict("sent and received again", rc == static_cast<int32_t>(TOTAL), rc);
    }
    if (g_fails != 0)
    {
        kos::print("[uartwatch] FAIL\n");
        exit(1);
    }
    kos::print("[uartwatch] PASS\n");
    return 0;
}
