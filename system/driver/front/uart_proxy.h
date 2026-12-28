// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The calls of <kickos/driver/uart.h> on a UART another task serves, as messages of
// <kickos/sys/uart.h> to its endpoint. Every function but open takes a handle whose `ep` is that
// endpoint.

#ifndef KICKOS_SYSTEM_DRIVER_FRONT_UART_PROXY_H
#define KICKOS_SYSTEM_DRIVER_FRONT_UART_PROXY_H

#include <kickos/driver/uart.h>

#include <stdint.h>

namespace kickos::uart::proxy
{
    // Out of line: each may hold a whole message on its stack, and a packaged driver's interrupt
    // thread calls the front that names them.
    [[gnu::noinline]] int32_t open(struct kos_uart* u, kos_cap_t ep, struct kos_uart_config const* cfg);
    [[gnu::noinline]] int32_t read(struct kos_uart* u, unsigned char* dst, uint32_t n);
    [[gnu::noinline]] int32_t write(struct kos_uart* u, unsigned char const* src, uint32_t n);
    [[gnu::noinline]] int32_t flush(struct kos_uart* u);
    [[gnu::noinline]] int32_t drained(struct kos_uart* u);
}

#endif
