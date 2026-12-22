// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// End-to-end exercise of the buffered userspace UART: the task drives the
// <kickos/sys/uart.h> wire ABI against the REAL two-thread packaged simuart its composition
// names, over the sim's loopback "device".

#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/uart.h>
#include <kickos/sys/console_ring.h> // stats_unpack
#include <kickos/libc/fmt.h>

#include <stdint.h>
#include <stdlib.h>

namespace
{
    kos_cap_t g_ep = KOS_CAP_NONE;
    int g_wrote = -99;
    int g_read = -99;
    int g_match = -99;
    int g_wakes = -99;
    uint32_t g_measured = 0;
    // bytes accepted by the SUSTAINED arm, or a negative error
    int g_sustained = -99;

    // Several laps of the 512-byte TX ring, so it reaches FULL repeatedly and the client
    // is forced onto the short-accept retry path.
    constexpr uint32_t SUSTAIN_TOTAL = 4096;
    constexpr uint32_t SUSTAIN_CHUNK = 200;
    // A zero accept is normal back-pressure; only a RUN of them with no progress between
    // is a stall. Each carries a 1 ms sleep, so this bound is ~400 ms, far past the
    // modelled device's drain time for a full ring.
    constexpr uint32_t SUSTAIN_STALL_MAX = 400;

    char const* PAYLOAD = "KickOS UART loopback\n";

    int payload_len()
    {
        int n = 0;
        while (PAYLOAD[n] != '\0')
        {
            n++;
        }
        return n;
    }

    // The consumer is parked and the producer is the only thing that can wake it, so a
    // producer that stops ringing the doorbell on a full ring ends the stream for good.
    // Reported as bytes ACCEPTED, so a wedged channel fails the gate as a number rather
    // than as a timeout.
    void sustain()
    {
        unsigned char chunk[SUSTAIN_CHUNK];
        for (uint32_t i = 0; i < SUSTAIN_CHUNK; i++)
        {
            chunk[i] = static_cast<unsigned char>('a' + (i % 26));
        }
        uint32_t sent = 0;
        uint32_t zeros = 0;
        while (sent < SUSTAIN_TOTAL)
        {
            uint32_t want = SUSTAIN_TOTAL - sent;
            if (want > SUSTAIN_CHUNK)
            {
                want = SUSTAIN_CHUNK;
            }
            int const took = kos_uart_call(g_ep, KOS_UART_WRITE, 0, static_cast<uint16_t>(want),
                                           chunk, nullptr, 0);
            if (took < 0)
            {
                g_sustained = took;
                return;
            }
            sent += static_cast<uint32_t>(took);
            if (took > 0)
            {
                zeros = 0;
                // Drain the loopback's RX ring so that IT is never what saturates.
                unsigned char sink[240];
                (void)kos_uart_call(g_ep, KOS_UART_READ, 0, 240, nullptr, sink, sizeof(sink));
                continue;
            }
            zeros++;
            if (zeros >= SUSTAIN_STALL_MAX)
            {
                g_sustained = static_cast<int>(sent);
                return;
            }
            kos_sleep_for(kos_ms(1));
        }
        g_sustained = static_cast<int>(sent);
    }

    void client()
    {
        int const n = payload_len();
        g_wrote = kos_uart_call(g_ep, KOS_UART_WRITE, 0, static_cast<uint16_t>(n),
                                reinterpret_cast<unsigned char const*>(PAYLOAD), nullptr, 0);

        // The write returns when the SERVICE thread replies, which can precede the IRQ
        // thread's drain, so the read must be polled. Bounded, so a genuine failure fails
        // the gate instead of hanging it.
        unsigned char back[64];
        int got = 0;
        for (int spin = 0; spin < 100 and got < n; spin++)
        {
            int const r = kos_uart_call(g_ep, KOS_UART_READ, 0, static_cast<uint16_t>(n - got),
                                        nullptr, back + got, static_cast<uint16_t>(64 - got));
            if (r < 0)
            {
                got = r;
                break;
            }
            got += r;
            if (got < n)
            {
                kos_sleep_for(kos_ms(1));
            }
        }
        g_read = got;

        int match = 1;
        if (got == n)
        {
            for (int i = 0; i < n; i++)
            {
                if (back[i] != static_cast<unsigned char>(PAYLOAD[i]))
                {
                    match = 0;
                }
            }
        }
        else
        {
            match = 0;
        }
        g_match = match;

        // AFTER the content check, never before: it leaves the rings backed up, which
        // would make the ordered-loopback check above meaningless.
        sustain();

        unsigned char st[sizeof(struct kos_uart_stats)];
        if (kos_uart_call(g_ep, KOS_UART_STATS, 0, 0, nullptr, st, sizeof(st))
            == static_cast<int>(sizeof(st)))
        {
            struct kos_uart_stats s;
            kickos::console::stats_unpack(&s, st);
            g_wakes = static_cast<int>(kos_counter_load(&s.irq_wakes));
            g_measured = kos_counter_load(&s.measured);
        }
    }
}

int main(int, char**)
{
    g_ep = kos_grant_endpoint("/svc/simuart");
    if (g_ep == KOS_CAP_NONE)
    {
        kos_print("[uartloop] ERROR: no UART service endpoint in this task's grants\n");
        exit(1);
    }
    client();

    int const n = payload_len();
    int const n_wrote = g_wrote;
    int const n_read = g_read;
    int const matched = g_match;
    int const sustained = g_sustained;
    char line[96];
    ksnprintf(line, sizeof(line), "[uartloop] wrote=%d read=%d match=%d wakes=%d\n",
              n_wrote, n_read, matched, g_wakes);
    kos_print(line);
    ksnprintf(line, sizeof(line), "[uartloop] sustained=%d of %u\n", sustained,
              static_cast<unsigned>(SUSTAIN_TOTAL));
    kos_print(line);
    if (n_wrote != n or n_read != n or matched != 1)
    {
        kos_print("[uartloop] FAIL (loopback)\n");
        exit(1);
    }
    // What simuart and its service count: no framing, parity or noise on a loopback.
    constexpr uint32_t MEASURED = KOS_UART_STAT_TX_BYTES | KOS_UART_STAT_RX_BYTES
                                  | KOS_UART_STAT_TX_DROPPED | KOS_UART_STAT_RX_DROPPED
                                  | KOS_UART_STAT_IRQ_WAKES | KOS_UART_STAT_IRQ_SPURIOUS;
    if (g_measured != MEASURED)
    {
        ksnprintf(line, sizeof(line), "[uartloop] FAIL (measured=0x%x, not 0x%x)\n",
                  static_cast<unsigned>(g_measured), static_cast<unsigned>(MEASURED));
        kos_print(line);
        exit(1);
    }
    if (sustained != static_cast<int>(SUSTAIN_TOTAL))
    {
        kos_print("[uartloop] FAIL (sustained: the channel stopped and did not recover)\n");
        exit(1);
    }
    kos_print("[uartloop] PASS (loopback in order; sustained output past a full ring)\n");
    exit(0);
}
