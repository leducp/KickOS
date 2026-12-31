// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// /dev/uart1 opened by name and heard through a loop inside the chip, with no wire. The loop is on before
// the open, which must take it off, so the line does not come back. The app then puts it on again and
// hears the line, and takes it off and hears it no more. It hears by waiting on what it watches, its own
// UART, whose line raises the bit.
//
// On the ESP parts the loop is a word of the TXD pad that also routes the pad's level to RXD's input signal
// (arch/common/esp_pinmux.h), and the open takes it off by routing the row's pins. On the CV1800B it is the
// UART's own loopback, which leaves the pads out. The pins' routing to the RXD input shows on a wire alone,
// and a wire from TXD to RXD would bring the line back in the arms that expect none.

#include <kickos/driver/board_lookup.h>
#include <kickos/driver/uart.h>
#include <kickos/kos.h>
#include <kickos/libc/fmt.h>
#include <kickos/sys.h>
#include <kickos/sys/uart.h>

#if KICKOS_UARTECHO_MCR
#include <kickos/chip_limits.h> // KICKOS_PIN_*
#include <kickos/io/mmio.h>
#include <regs/ns16550.h>
#else
#include <board_devices.h>
#endif

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace
{
#if KICKOS_UARTECHO_MCR
    // The wires of i2cloop may be on: GP9, the far end of TXD's, is a chip select from power-up, an output.
    int let_go_of_the_wires()
    {
        constexpr uint32_t GPIO_PULLED_UP = 0x3014u; // platform/cv1800b/chip.yaml, `pad`
        int const rc = kos_pinmux_set(KICKOS_PIN_SD1_D3, GPIO_PULLED_UP);
        if (rc != 0)
        {
            return rc;
        }
        return kos_pinmux_set(KICKOS_PIN_SD1_D0, GPIO_PULLED_UP);
    }

    int loop(bool on)
    {
        namespace ns = kickos::ns16550;
        uintptr_t const mcr = reinterpret_cast<uintptr_t>(kos_window_addr(kos_grant_mmio("/raw/uart1"))) + ns::REG_MCR;
        uint32_t value = ns::MCR_DTR | ns::MCR_RTS;
        if (on)
        {
            value |= ns::MCR_LOOP;
        }
        r32(mcr) = value;
        return 0;
    }
#else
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

    int loop(bool on)
    {
        if (on)
        {
            return kos_pinmux_set(TX.pin, HEARS_ITSELF);
        }
        return kos_pinmux_set(TX.pin, TX.select);
    }
#endif

    constexpr unsigned char LINE[] = "uartecho: heard through a loop\n";
    constexpr uint32_t LINE_LEN = sizeof(LINE) - 1u;
    constexpr int64_t SETTLE_NS = 5000000; // longer than the line takes at 115200 baud

    int g_fails = 0;
    kos_cap_t g_events = KOS_CAP_NONE;
    uint32_t g_event = 0; // what /dev/uart1 raises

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
               and kos_notify_wait(g_events, g_event,
                                   kos_after(kos_monotonic_now(), kos_ns(SETTLE_NS)), nullptr) == 0)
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
    g_events = kos_grant_notify("/self/events");
    g_event = kos_grant_watch("/dev/uart1");
    int rc = 0;
#if KICKOS_UARTECHO_MCR
    rc = let_go_of_the_wires();
    verdict("GP8 and GP9 are inputs", rc == 0, rc);
    if (rc != 0)
    {
        exit(1);
    }
#endif
    rc = loop(true);
    verdict("the loop on before the open", rc == 0, rc);

    struct kos_uart_stats stats = {};
    struct kos_uart_config cfg = {};
    cfg.stats = &stats;
    cfg.baud = 115200u;
    cfg.data_bits = 8u;
    cfg.parity = KOS_UART_PARITY_NONE;
    cfg.stop_bits = 1u;
    struct kos_uart uart = {};
    (void)kos_notify_wait(g_events, g_event, KOS_POLL, nullptr); // arms the line, ahead of the open
    int32_t const opened = kos_uart_open(&uart, "/dev/uart1", &cfg);
    verdict("open", opened > 0, static_cast<int>(opened));
    if (opened <= 0)
    {
        exit(1);
    }

    int heard = echo(&uart);
    verdict("the open took the loop off", heard == 0, heard);

    rc = loop(true);
    verdict("the loop on", rc == 0, rc);
    heard = echo(&uart);
    verdict("the line heard through the loop", heard == static_cast<int>(LINE_LEN), heard);

    rc = loop(false);
    verdict("the loop off", rc == 0, rc);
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
