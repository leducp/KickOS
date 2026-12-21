// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// QEMU virt RV64 IRQ-driven buffered UART console driver on the NS16550A (see
// <kickos/driver/ns16550irq.h>).

#include <kickos/kos.h>
#include <kickos/sys.h>

#include <kickos/driver/ns16550irq.h>

#include <kickos/driver/declared/ns16550irq.h>
#include <kickos/sys/uart_console_desc.h>
#include <kickos/sys/uart_service.h>

#include <stdint.h>

namespace uart = kickos::uart;

namespace
{
    constexpr uart::UartParams k_uart = {
        .announce = "[ns16550irq] device up (IRQ TX/RX)\n",
        .prime = true
    };
}

KICKOS_UART_CONSOLE_SERVICE(ns16550irq, k_uart, /*fallback_baud=*/0u);
