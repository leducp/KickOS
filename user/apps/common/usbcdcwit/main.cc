// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Sustained-output witness for a USB CDC console. Pushes several times the TX ring's
// depth through the published console endpoint and reports what the driver accepted, so
// a channel that wedges on a full ring is a NUMBER rather than a hang.
//
// The request path must stay a kos_call carrying a <kickos/sys/uart.h> frame: only the call
// reports a SHORT ACCEPT. A plain send's overflow is silently counted as tx_dropped.

#include <kickos/apps/given.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/uart.h>
#include <kickos/sys/console_ring.h> // stats_unpack
#include <kickos/libc/fmt.h>

#include <stdint.h>
#include <stdio.h>

namespace
{
    // This thread's stdout: the console endpoint the driver published, `write` alone; a
    // READ and the STATS go through the task's use: its `read` is what shows the driver's own counters.
    constexpr kos_cap_t CH_EP = KOS_CAP_STDOUT;

    // Eight laps of the 1024-byte TX ring, so it reaches FULL repeatedly and the client is
    // forced onto the short-accept retry path.
    constexpr uint32_t TOTAL = 8192;
    constexpr uint32_t CHUNK = 200;
    constexpr uint32_t PHASES = 26;
    // A zero accept is ordinary back-pressure; only a RUN of them with no progress is a
    // stall. The bound is set by the HOST, not the wire: no IN token is issued until
    // something OPENS the tty, which a host may take seconds to do after the boot, so a
    // budget under that reports an idle reader as a stalled channel.
    constexpr uint64_t RETRY_SLEEP_NS = 200000;  // 0.2 ms, well under a USB frame
    constexpr uint32_t STALL_BUDGET_MS = 10000;
    constexpr uint32_t STALL_MAX =
        static_cast<uint32_t>((STALL_BUDGET_MS * 1000000ull) / RETRY_SLEEP_NS);

    constexpr int64_t FLUSH_MS = 1000;

    // Flushed per line: the run ends in a reboot that takes the USB device away, and a
    // stdio buffer would go with it.
    void say(char const* s)
    {
        fputs(s, stdout);
        fflush(stdout);
    }

}

int main(int, char**)
{
    say("\n[usbcdcwit] start\n");

    // Byte i of the stream is 'a' + i % 26 however the writes split, so the judge can find
    // a lost or repeated byte on the host: a write starts at the phase `sent` left.
    uint8_t pattern[CHUNK + PHASES - 1];
    for (uint32_t i = 0; i < sizeof(pattern); i++)
    {
        pattern[i] = static_cast<uint8_t>('a' + (i % PHASES));
    }

    // A refused cap must be reported as itself, not counted as a stalled channel.
    int const probe = kos_uart_call(CH_EP, KOS_UART_STATS, 0, 0, nullptr, nullptr, 0);
    if (probe < 0)
    {
        char b[80];
        ksnprintf(b, sizeof(b), "[usbcdcwit] FAIL stdout refused the call: %d\n", probe);
        say(b);
        return 1;
    }

    uint32_t sent = 0;
    uint32_t zeros = 0;
    uint32_t max_zero_run = 0;
    int err = 0;
    while (sent < TOTAL)
    {
        uint32_t want = TOTAL - sent;
        if (want > CHUNK)
        {
            want = CHUNK;
        }
        int const took = kos_uart_call(CH_EP, KOS_UART_WRITE, 0, static_cast<uint16_t>(want),
                                       pattern + (sent % PHASES), nullptr, 0);
        if (took < 0)
        {
            err = took;
            break;
        }
        sent += static_cast<uint32_t>(took);
        if (took > 0)
        {
            zeros = 0;
            continue;
        }
        zeros++;
        if (zeros > max_zero_run)
        {
            max_zero_run = zeros;
        }
        if (zeros >= STALL_MAX)
        {
            break;
        }
        kos_sleep_for(kos_ns(RETRY_SLEEP_NS));
    }

    // Before the counters are read, so tx_dropped has stopped moving. A host that stopped reading ends it.
    (void)kos_console_flush(kos_after(kos_monotonic_now(), kos_ms(FLUSH_MS)));

    uint8_t st[sizeof(struct kos_uart_stats)];
    struct kos_uart_stats stats = {};
    if (kos_uart_call(kickos::apps::endpoint("/svc/console"), KOS_UART_STATS, 0, 0, nullptr, st, sizeof(st))
        == static_cast<int>(sizeof(st)))
    {
        kickos::console::stats_unpack(&stats, st);
    }

    char b[128];
    // The stream carries no newline of its own, and the judge reads this line at line start.
    ksnprintf(b, sizeof(b), "\n[usbcdcwit] accepted=%u of %u err=%d maxzero=%u\n",
              static_cast<unsigned>(sent), static_cast<unsigned>(TOTAL), err,
              static_cast<unsigned>(max_zero_run));
    say(b);
    // `queued` is bytes the ring TOOK and did not lose, NOT ring occupancy: the wire ABI
    // carries no field for that. Delivery is the HOST's byte count against `queued`.
    uint32_t const tx = kos_counter_load(&stats.tx_bytes);
    uint32_t const drop = kos_counter_load(&stats.tx_dropped);
    // rx counts what the host WROTE to the device: a reader in raw mode with no echo writes
    // nothing, so a nonzero rx is a tty echo or another program probing the port.
    ksnprintf(b, sizeof(b),
              "[usbcdcwit] tx=%u drop=%u queued=%u wakes=%u spurious=%u rx=%u\n",
              static_cast<unsigned>(tx), static_cast<unsigned>(drop),
              static_cast<unsigned>(tx - drop),
              static_cast<unsigned>(kos_counter_load(&stats.irq_wakes)),
              static_cast<unsigned>(kos_counter_load(&stats.irq_spurious)),
              static_cast<unsigned>(kos_counter_load(&stats.rx_bytes)
                                    + kos_counter_load(&stats.rx_dropped)));
    say(b);

    // What the host wrote, escaped, so an echo or a probe names itself.
    uint8_t rx[24];
    int const got = kos_uart_call(kickos::apps::endpoint("/svc/console"), KOS_UART_READ, 0, sizeof(rx), nullptr, rx,
                                  sizeof(rx));
    if (got > 0)
    {
        char line[sizeof(rx) * 4 + 32];
        size_t at = static_cast<size_t>(ksnprintf(line, sizeof(line), "[usbcdcwit] rx bytes:"));
        for (int i = 0; i < got; i++)
        {
            static char const hex[] = "0123456789abcdef";
            line[at++] = ' ';
            line[at++] = hex[rx[i] >> 4];
            line[at++] = hex[rx[i] & 0xFu];
        }
        ksnprintf(line + at, sizeof(line) - at, "\n");
        say(line);
    }

    if (err != 0 or sent != TOTAL)
    {
        say("[usbcdcwit] FAIL (the channel stopped and did not recover)\n");
        return 1;
    }
    say("[usbcdcwit] PASS (sustained output past a full ring)\n");
    return 0;
}
