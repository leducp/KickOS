// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Witness of the two device interrupts behind an IRQ-driven UART console: the transmit-empty
// one, which alone moves a burst past the driver's first pass, and the receive one, which alone
// moves a byte the host sends. Each burst is ONE write and so one doorbell, and the witness then
// sleeps: a write or a flush would ring the doorbell again and drain the ring by itself.

#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/uart.h>
#include <kickos/sys/console_ring.h> // stats_unpack
#include <kickos/libc/fmt.h>

#include <stdint.h>
#include <stdio.h>

namespace
{
    // The task's use of the console endpoint: `read` for the receive side and the wake counts,
    // which this thread's stdout capability does not carry.
    kos_cap_t g_ep = KOS_CAP_NONE;

    constexpr uint32_t BURSTS = 3;
    constexpr uint32_t BURST = 240;
    constexpr uint32_t RX_WANT = 64;
    constexpr uint32_t RX_WAIT_MS = 5000;

    void say(char const* s)
    {
        fputs(s, stdout);
        fflush(stdout);
    }

    bool stats(struct kos_uart_stats* out)
    {
        uint8_t st[sizeof(struct kos_uart_stats)];
        if (kos_uart_call(g_ep, KOS_UART_STATS, 0, 0, nullptr, st, sizeof(st))
            != static_cast<int>(sizeof(st)))
        {
            return false;
        }
        kickos::console::stats_unpack(out, st);
        return true;
    }
}

int main(int, char**)
{
    g_ep = kos_grant_endpoint("/svc/console");
    say("[uartirqwit] start\n");
    // The start line has left the ring and the driver has disarmed its transmit interrupt.
    kos_sleep_for(kos_ms(50));

    int took[BURSTS] = {};
    uint32_t wakes[BURSTS] = {};
    bool counted = true;
    for (uint32_t b = 0; b < BURSTS; b++)
    {
        uint8_t line[BURST];
        for (uint32_t i = 0; i < BURST - 1u; i++)
        {
            line[i] = static_cast<uint8_t>('A' + b);
        }
        line[BURST - 1u] = '\n';
        struct kos_uart_stats before = {};
        struct kos_uart_stats after = {};
        counted = stats(&before) and counted;
        took[b] = kos_uart_call(g_ep, KOS_UART_WRITE, 0, static_cast<uint16_t>(BURST), line,
                                nullptr, 0);
        kos_sleep_for(kos_ms(50));
        counted = stats(&after) and counted;
        wakes[b] = kos_counter_load(&after.irq_wakes) - kos_counter_load(&before.irq_wakes);
    }

    char out[96];
    bool ok = counted;
    for (uint32_t b = 0; b < BURSTS; b++)
    {
        ksnprintf(out, sizeof(out), "[uartirqwit] burst %u took=%d wakes=%u\n",
                  static_cast<unsigned>(b), took[b], static_cast<unsigned>(wakes[b]));
        say(out);
        ok = ok and took[b] == static_cast<int>(BURST);
    }

    say("[uartirqwit] rx ready\n");
    uint32_t got = 0;
    uint32_t sum = 0;
    int rx_err = 0;
    for (uint32_t waited = 0; got < RX_WANT and waited < RX_WAIT_MS; waited++)
    {
        uint8_t rx[RX_WANT];
        int const n = kos_uart_call(g_ep, KOS_UART_READ, 0, static_cast<uint16_t>(RX_WANT - got),
                                    nullptr, rx, sizeof(rx));
        if (n < 0)
        {
            rx_err = n;
            break;
        }
        for (int i = 0; i < n; i++)
        {
            sum += rx[i];
        }
        got += static_cast<uint32_t>(n);
        if (n == 0)
        {
            kos_sleep_for(kos_ms(1));
        }
    }
    struct kos_uart_stats end = {};
    ok = stats(&end) and ok;
    ksnprintf(out, sizeof(out), "[uartirqwit] rx=%u sum=%u err=%d rx_bytes=%u rx_dropped=%u\n",
              static_cast<unsigned>(got), static_cast<unsigned>(sum), rx_err,
              static_cast<unsigned>(kos_counter_load(&end.rx_bytes)),
              static_cast<unsigned>(kos_counter_load(&end.rx_dropped)));
    say(out);
    ok = ok and got == RX_WANT and rx_err == 0;

    if (not ok)
    {
        say("[uartirqwit] FAIL\n");
        return 1;
    }
    say("[uartirqwit] done\n");
    return 0;
}
