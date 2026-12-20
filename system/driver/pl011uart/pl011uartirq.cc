// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// PL011 buffered IRQ-driven userspace UART driver. An IRQ thread owns the register window and a
// service thread owns the request endpoint.
//
// The line is level: UARTINTR is the OR of every enabled source (PL011 TRM DDI 0183G, 2.8.6), so
// it stays asserted until the window holder clears the latch.

#include <kickos/kos.h>
#include <kickos/sys.h>

#include <kickos/driver/declared/pl011uart.h>
#include <kickos/sys/uart_console_desc.h>
#include <kickos/sys/uart_service.h>

#include <stdint.h>

namespace uart = kickos::uart;

namespace
{
    constexpr uart::UartParams k_uart = {
        .announce = "[pl011uart] device up (IRQ TX/RX)\n",
        .prime = false
    };
}

// Not 0: a board may boot with no divisor to adopt, as QEMU virt does.
KICKOS_UART_CONSOLE_SERVICE(pl011uart, k_uart, /*fallback_baud=*/115200u);
