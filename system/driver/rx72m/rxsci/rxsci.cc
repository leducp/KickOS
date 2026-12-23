// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// See <rxsci.h> for the interrupt sources and the ordering rules.

#include "rxsci.h"

#include <kickos/kos.h>
#include <kickos/sys.h>

#include <kickos/driver/declared/rxsci.h>
#include <kickos/sys/uart_console_desc.h>
#include <kickos/sys/uart_service.h>

#include <kickos/chip_mmap.h>

#include <stdint.h>

namespace uart = kickos::uart;
namespace mmap = kickos::rx::mmap;

// The baud 0 below keeps the divisor the kernel console left.
KICKOS_UART_CONSOLE_SERVICE(rxsci, "[rxsci] device up (IRQ TX/RX)\n", /*fallback_baud=*/0u);
