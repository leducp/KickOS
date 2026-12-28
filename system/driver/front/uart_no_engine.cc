// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The engine of a chip that has none: no handle opens on a window here, so the calls past the open
// are reached with a closed one alone. A UART another task serves opens as on any chip.

#include "uart_engine.h"

namespace kickos::uart::engine
{

int32_t open_window(struct kos_uart* u, uint32_t, char const*, struct kos_uart_config const*)
{
    *u = {};
    return -KOS_ENOTSUP;
}

uint32_t read(struct kos_uart*, unsigned char*, uint32_t)
{
    return 0;
}

uint32_t write(struct kos_uart*, unsigned char const*, uint32_t)
{
    return 0;
}

int32_t flush(struct kos_uart*)
{
    return 0;
}

int32_t drained(struct kos_uart*)
{
    return 0;
}

int32_t close(struct kos_uart*)
{
    return 0;
}

}
