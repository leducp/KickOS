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

namespace kickos::uart
{
    // A KOS_UART_DRAIN on the service of `ep`, sent again until `until` where it holds too many of them. Its
    // status, or what kos_call answered.
    int32_t served_drain(kos_cap_t ep, kos_monotonic_t until);

    // Waits a little ahead of the next try, or to `until`.
    void served_retry_wait(kos_monotonic_t until);
}

struct kos_uart_calls
{
    // The most bytes of one try. user/src/uart_calls.cc makes the next try, and waits between two.
    uint32_t piece;
    // One try each, of `piece` bytes at most, which waits for no byte and for no room. `until` bounds the answer of a
    // service, KOS_POLL for no bound, and an engine has no use of it.
    int32_t (*read)(struct kos_uart* u, unsigned char* dst, uint32_t n, kos_monotonic_t until);
    int32_t (*write)(struct kos_uart* u, unsigned char const* src, uint32_t n, kos_monotonic_t until);
    int32_t (*flush)(struct kos_uart* u, kos_monotonic_t until);
    int32_t (*close)(struct kos_uart* u);
};

#endif
