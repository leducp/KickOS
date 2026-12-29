// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// /dev/uart1 opened by name and heard on its own TXD pad, with no wire: a word that also routes that
// pad's level to RXD's input signal. The pad has that word before the open, which must take it back by
// routing the row's pins, so the line does not come back. The app then gives it the word again and hears
// the line, and takes it back and hears it no more. The RXD pin's own routing shows on a wire alone.
// It hears by waiting on what it watches, its own UART, whose line raises the bit.
//
// Such a word exists where a GPIO matrix sits between the pads and the UART, on the ESP parts alone
// (arch/common/esp_pinmux.h). On a wire from TXD to RXD the first arm would hear the line, so it needs
// none.

#include <kickos/driver/board_lookup.h>
#include <kickos/driver/uart.h>
#include <kickos/kos.h>
#include <kickos/libc/fmt.h>
#include <kickos/sys.h>
#include <kickos/sys/uart.h>

#include <board_devices.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace
{
    namespace board = KICKOS_CHIP_NAMESPACE::board;

    // esp_pinmux.h: route the pad to the input signal in [23:16], with the pad's input buffer on.
    constexpr uint32_t IN_ROUTE = 1u << 1;
    constexpr uint32_t IN_SIGNAL = 0xFFu << 16;
    constexpr uint32_t FUN_IE = 1u << 9;
#if KICKOS_UARTECHO_C6
    constexpr uint32_t OUT_ARM = 1u << 23; // the C6's input signal is seven bits, and this is the eighth
#else
    constexpr uint32_t OUT_ARM = 0u;
#endif

    constexpr board::device const* ROW =
        kickos::driver::board_device_named(board::devices, board::device_count, "/dev/uart1");
    constexpr board::device_pin TX = *kickos::driver::board_pin_of(*ROW, "tx");
    constexpr uint32_t RX_INPUT = kickos::driver::board_pin_of(*ROW, "rx")->select & (IN_ROUTE | (IN_SIGNAL & ~OUT_ARM));
    static_assert((RX_INPUT & IN_ROUTE) != 0u, "RXD reaches the UART past the matrix");
    constexpr uint32_t HEARS_ITSELF = TX.select | FUN_IE | RX_INPUT;

    constexpr unsigned char LINE[] = "uartecho: heard on its own pad\n";
    constexpr uint32_t LINE_LEN = sizeof(LINE) - 1u;
    constexpr int64_t SETTLE_NS = 5000000; // longer than the line takes at 115200 baud
    constexpr uint32_t UART_EVENT = 1u << 0; // /dev/uart1 is the first thing the task watches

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
        ksnprintf(m, sizeof(m), "[uartecho] %s %s (%d)\n", word, what, got);
        kos::print(m);
    }

    // The bytes that came back of one LINE sent, or -1 where they are not LINE's. Each wait is for the
    // UART's own line, so a line heard is one its receive interrupt told of.
    int echo(struct kos_uart* uart)
    {
        int32_t const sent = kos_uart_write(uart, LINE, LINE_LEN);
        if (sent != static_cast<int32_t>(LINE_LEN) or kos_uart_flush(uart) != 0)
        {
            return -1;
        }
        unsigned char got[2u * LINE_LEN];
        uint32_t n = 0u;
        while (n < sizeof(got)
               and kos_notify_wait(UART_EVENT, kos_after(kos_monotonic_now(), kos_ns(SETTLE_NS)), nullptr) == 0)
        {
            int32_t const more = kos_uart_read(uart, got + n, static_cast<uint32_t>(sizeof(got)) - n);
            if (more < 0)
            {
                return -1;
            }
            n += static_cast<uint32_t>(more);
        }
        if (n > LINE_LEN or memcmp(got, LINE, n) != 0)
        {
            return -1;
        }
        return static_cast<int>(n);
    }
}

int main(int, char**)
{
    int rc = kos_notify_bind(kos_grant_notify("/init/events"));
    verdict("bind", rc == 0, rc);
    rc = kos_pinmux_set(TX.pin, HEARS_ITSELF);
    verdict("RXD on the TXD pad before the open", rc == 0, rc);

    struct kos_uart_stats stats = {};
    struct kos_uart_config cfg = {};
    cfg.stats = &stats;
    cfg.baud = 115200u;
    cfg.data_bits = 8u;
    cfg.parity = KOS_UART_PARITY_NONE;
    cfg.stop_bits = 1u;
    struct kos_uart uart = {};
    (void)kos_notify_wait(UART_EVENT, KOS_POLL, nullptr); // arms the line, ahead of the open
    int32_t const opened = kos_uart_open(&uart, "/dev/uart1", &cfg);
    verdict("open", opened > 0, static_cast<int>(opened));
    if (opened <= 0)
    {
        exit(1);
    }

    int heard = echo(&uart);
    verdict("the open gave the TXD pad its row's word", heard == 0, heard);

    rc = kos_pinmux_set(TX.pin, HEARS_ITSELF);
    verdict("RXD on the TXD pad", rc == 0, rc);
    heard = echo(&uart);
    verdict("the line heard on its own pad", heard == static_cast<int>(LINE_LEN), heard);

    rc = kos_pinmux_set(TX.pin, TX.select);
    verdict("the TXD pad alone", rc == 0, rc);
    heard = echo(&uart);
    verdict("the line heard no more", heard == 0, heard);

    uint32_t const errors = kos_counter_load(&stats.rx_framing) + kos_counter_load(&stats.rx_dropped);
    verdict("receive errors", errors == 0u, static_cast<int>(errors));
    if (g_fails != 0)
    {
        kos::print("[uartecho] FAIL\n");
        exit(1);
    }
    kos::print("[uartecho] PASS\n");
    return 0;
}
