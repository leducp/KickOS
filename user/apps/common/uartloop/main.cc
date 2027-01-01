// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// End-to-end exercise of a served UART: the task sends and receives through the calls of
// <kickos/driver/uart.h> against the uart program its composition runs over a loopback UART of the
// sim. The service's own counters are asked for with a message of <kickos/sys/uart.h>, which no call of
// the class sends.

#include <kickos/driver/uart.h>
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
    constexpr char NAME[] = "/svc/loop";
    constexpr int32_t RATE = 115200; // the one rate of the sim's UARTs
    struct kos_uart_stats g_stats = {};
    kos_cap_t g_ep = KOS_CAP_NONE; // the same service, for the messages the class does not send
    struct kos_uart g_uart = {};
    int g_wrote = -99;
    int g_read = -99;
    int g_match = -99;
    int g_wakes = -99;
    uint32_t g_measured = 0;
    // bytes accepted by the SUSTAINED arm, or a negative error
    int g_sustained = -99;
    int g_raw = -99;
    constexpr uint32_t RAW_SENDS = 8;

    // Several laps of the 512-byte TX ring, so it reaches FULL repeatedly and the client
    // is forced onto the short-accept retry path.
    constexpr uint32_t SUSTAIN_TOTAL = 4096;
    // More than one message carries, and more than the TX ring holds.
    constexpr uint32_t SUSTAIN_CHUNK = 600;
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
            int const took = kos_uart_write(&g_uart, chunk, want, KOS_POLL);
            if (took < 0 and took != -KOS_EAGAIN)
            {
                g_sustained = took;
                return;
            }
            if (took > 0)
            {
                sent += static_cast<uint32_t>(took);
                zeros = 0;
                // Drain the loopback's RX ring so that IT is never what saturates.
                unsigned char sink[240];
                (void)kos_uart_read(&g_uart, sink, sizeof(sink), KOS_POLL);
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

    kos_monotonic_t soon()
    {
        return kos::after(std::chrono::seconds{5});
    }

    bool service_stats(struct kos_uart_stats* out)
    {
        unsigned char st[sizeof(struct kos_uart_stats)];
        if (kos_uart_call(g_ep, KOS_UART_STATS, 0, 0, nullptr, st, sizeof(st))
            != static_cast<int>(sizeof(st)))
        {
            return false;
        }
        kickos::console::stats_unpack(out, st);
        return true;
    }

    // The counters once every byte sent has come back: a drain is answered before the interrupt that brings
    // the last ones.
    bool stats_after_all(struct kos_uart_stats* s)
    {
        for (uint32_t i = 0; i < SUSTAIN_STALL_MAX; i++)
        {
            if (not service_stats(s))
            {
                return false;
            }
            if (kos_counter_load(&s->rx_bytes) == kos_counter_load(&s->tx_bytes))
            {
                return true;
            }
            kos::sleep_for(std::chrono::milliseconds{1});
        }
        return false;
    }

    // Plain sends of several times what the service queues, none waiting for the one before to leave.
    // Returns the bytes that came back, or a refusal.
    int raw()
    {
        unsigned char bytes[KOS_EP_MSG_MAX];
        for (uint32_t i = 0; i < sizeof(bytes); i++)
        {
            bytes[i] = 'r';
        }
        struct kos_uart_stats before = {};
        struct kos_uart_stats after = {};
        if (kos_uart_flush(&g_uart, soon()) != 0 or not stats_after_all(&before))
        {
            return -KOS_EIO;
        }
        for (uint32_t i = 0; i < RAW_SENDS; i++)
        {
            int32_t const rc = kos_send(g_ep, bytes, sizeof(bytes), KOS_NEVER);
            if (rc < 0)
            {
                return rc;
            }
        }
        int32_t const left = kos_uart_flush(&g_uart, soon());
        if (left != 0)
        {
            return left;
        }
        if (not stats_after_all(&after)
            or kos_counter_load(&after.tx_dropped) != kos_counter_load(&before.tx_dropped))
        {
            return -KOS_EIO;
        }
        return static_cast<int>(kos_counter_load(&after.rx_bytes) - kos_counter_load(&before.rx_bytes));
    }

    void client()
    {
        int const n = payload_len();
        g_wrote = kos_uart_write(&g_uart, reinterpret_cast<unsigned char const*>(PAYLOAD),
                                 static_cast<uint32_t>(n), KOS_POLL);

        // The write returns when the service has queued the bytes, so the read must be polled.
        // Bounded, so a genuine failure fails the gate instead of hanging it.
        unsigned char back[64];
        int got = 0;
        for (int spin = 0; spin < 100 and got < n; spin++)
        {
            int const r = kos_uart_read(&g_uart, back + got, static_cast<uint32_t>(n - got), KOS_POLL);
            if (r == -KOS_EAGAIN)
            {
                kos_sleep_for(kos_ms(1));
                continue;
            }
            if (r < 0)
            {
                got = r;
                break;
            }
            got += r;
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

        struct kos_uart_stats s = {};
        if (service_stats(&s))
        {
            g_wakes = static_cast<int>(kos_counter_load(&s.irq_wakes));
            g_measured = kos_counter_load(&s.measured);
        }
        g_raw = raw();
    }
}

int main(int, char**)
{
    char line[96];
    struct kos_uart_config cfg = {};
    cfg.stats = &g_stats;
    cfg.baud = RATE;
    cfg.data_bits = 8u;
    cfg.parity = KOS_UART_PARITY_NONE;
    cfg.stop_bits = 1u;
    if (kos_find_endpoint(NAME, &g_ep) != 0)
    {
        kos_print("[uartloop] ERROR: no use of the served UART\n");
        exit(1);
    }
    int32_t const reached = kos_uart_connect(&g_uart, NAME, &cfg, soon());
    if (reached != 0 or g_uart.baud != RATE)
    {
        ksnprintf(line, sizeof(line), "[uartloop] ERROR: connect to the served UART rc %d\n", static_cast<int>(reached));
        kos_print(line);
        exit(1);
    }
    // This task holds no `config`, so no connect of its own moves the line under its other clients.
    struct kos_uart other = {};
    cfg.baud = 9600u;
    int32_t const moved = kos_uart_connect(&other, NAME, &cfg, soon());
    if (moved != -KOS_EACCES)
    {
        ksnprintf(line, sizeof(line), "[uartloop] FAIL (another rate answered %d)\n", static_cast<int>(moved));
        kos_print(line);
        exit(1);
    }
    client();

    int const n = payload_len();
    int const n_wrote = g_wrote;
    int const n_read = g_read;
    int const matched = g_match;
    int const sustained = g_sustained;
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
    ksnprintf(line, sizeof(line), "[uartloop] raw=%d of %u\n", g_raw,
              static_cast<unsigned>(RAW_SENDS * KOS_EP_MSG_MAX));
    kos_print(line);
    // What the sim's UART and its service count: no framing, parity or noise on a loopback.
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
    if (g_raw != static_cast<int>(RAW_SENDS * KOS_EP_MSG_MAX))
    {
        kos_print("[uartloop] FAIL (raw: a plain send was lost or never left)\n");
        exit(1);
    }
    if (kos_uart_flush(&g_uart, soon()) != 0 or kos_uart_close(&g_uart) != 0)
    {
        kos_print("[uartloop] FAIL (flush or close)\n");
        exit(1);
    }
    kos_print("[uartloop] PASS (loopback in order; sustained and raw output past a full queue)\n");
    exit(0);
}
