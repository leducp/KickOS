// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What an open UART runs its calls on: the chip's engine, stored by an open
// (system/driver/front/uart_front.cc), or the messages to a service, stored by a connect
// (user/src/uart_connect.cc). Each function owes what <kickos/driver/uart.h> states of the kos_uart_*
// call of its name, and is reached with an open handle alone. `close` leaves the handle to its
// caller, which clears it on 0.

#ifndef KICKOS_DRIVER_UART_CALLS_H
#define KICKOS_DRIVER_UART_CALLS_H

#include <kickos/driver/uart.h>

#include <stdint.h>

struct kos_uart_calls
{
    int32_t (*read)(struct kos_uart* u, unsigned char* dst, uint32_t n);
    int32_t (*write)(struct kos_uart* u, unsigned char const* src, uint32_t n);
    int32_t (*flush)(struct kos_uart* u);
    int32_t (*drained)(struct kos_uart* u);
    int32_t (*close)(struct kos_uart* u);
};

#endif
