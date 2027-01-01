// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Opens /dev/uart1 by name and writes one line to it. The verdict goes to stdout.

#include <kickos/driver/uart.h>
#include <kickos/kos.h>
#include <kickos/libc/fmt.h>
#include <kickos/sys/uart.h>

#include <stdint.h>
#include <stdlib.h>

namespace
{
    constexpr unsigned char LINE[] = "uartname: by name\n";
    constexpr uint32_t LINE_LEN = sizeof(LINE) - 1u;
}

int main(int, char**)
{
    char m[64];
    struct kos_uart_stats stats = {};
    struct kos_uart_config cfg = {};
    cfg.stats = &stats;
    cfg.baud = 115200u;
    cfg.data_bits = 8u;
    cfg.parity = KOS_UART_PARITY_NONE;
    cfg.stop_bits = 1u;
    struct kos_uart uart = {};

    int32_t const opened = kos_uart_open(&uart, "/dev/uart1", &cfg);
    if (opened != 0)
    {
        ksnprintf(m, sizeof(m), "[uartname] FAIL: open rc %d\n", static_cast<int>(opened));
        kos::print(m);
        exit(1);
    }
    int32_t const sent = kos_uart_write(&uart, LINE, LINE_LEN, KOS_POLL);
    int32_t const flushed = kos_uart_flush(&uart, kos_after(kos_monotonic_now(), kos_s(1)));
    if (sent != static_cast<int32_t>(LINE_LEN) or flushed != 0)
    {
        ksnprintf(m, sizeof(m), "[uartname] FAIL: sent %d flush rc %d\n",
                  static_cast<int>(sent), static_cast<int>(flushed));
        kos::print(m);
        exit(1);
    }
    kos::print("[uartname] PASS\n");
    return 0;
}
