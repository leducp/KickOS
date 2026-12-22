// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The two-thread buffered UART console service as one construct: the IRQ thunk, the block
// initialiser, the descriptor its declaration generates, its static_asserts, and the driver's
// START.
//
// SPAWN ORDER IS LOAD-BEARING: the IRQ thread opens the channel and publishes readiness before
// the service thread, which starts on that latch, queues a byte. A byte queued and rung earlier
// would still leave, the doorbell's raise being latched; a pass run earlier would not be safe:
// the line's FIRST irq_wait DISCARDS any pend latched before it, so a transmit interrupt that
// pass armed is lost on a line that does not raise it again.
//
// The service thread holds the endpoint (WAIT) then the line it rings (SIGNAL), in that
// order, which is the layout <kickos/sys/uart_service.h> reads and desc_ok checks.

#ifndef KICKOS_SYS_UART_CONSOLE_DESC_H
#define KICKOS_SYS_UART_CONSOLE_DESC_H

#include <kickos/kos.h>
#include <kickos/sys.h>

#include <kickos/driver/uart.h>
#include <kickos/sys/driver_service.h>
#include <kickos/sys/uart_service.h>

// The including file includes its generated <kickos/driver/declared/svc_name.h> first, whose
// THREADs name irq_entry and uart::console_thread, INIT block_init, and START
// svc_name_console_start.
//
// THE INVOCATION TAKES A TRAILING SEMICOLON. Without one, tests/static/check_syscall_return_codes.sh
// reads the whole file as one unfinished statement and reports its tail unread.
//
// `announce` is the line the service writes first. `fallback_baud` 0 asks to keep the divisor
// the boot console left, not for 0 baud.
#define KICKOS_UART_CONSOLE_SERVICE(svc_name, announce, fallback_baud)                     \
    namespace                                                                               \
    {                                                                                       \
        void irq_entry(void* arg)                                                           \
        {                                                                                   \
            ::kickos::uart::irq_thread<struct kos_uart>(                                    \
                static_cast< ::kickos::uart::Ctx*>(arg));                                   \
        }                                                                                   \
                                                                                            \
        int block_init(void* blk, struct kos_driver_instance const* in)                     \
        {                                                                                   \
            return ::kickos::uart::ctx_init(static_cast< ::kickos::uart::Ctx*>(blk), in,    \
                                            fallback_baud, announce);                       \
        }                                                                                   \
                                                                                            \
        constexpr ::kickos::driver::Descriptor k_desc = KICKOS_DRIVER_DESCRIPTOR;           \
                                                                                            \
        static_assert(::kickos::driver::valid(k_desc),                                      \
                      "the " #svc_name " descriptor is not a well-formed driver shape");    \
        static_assert(::kickos::uart::desc_ok(k_desc),                                      \
                      "the " #svc_name " cap positions do not match KOS_UART_CAP_*");       \
    }                                                                                       \
                                                                                            \
    extern "C" int svc_name##_console_start(struct kos_driver_start const* start)           \
    {                                                                                       \
        return ::kickos::driver::bring_up(k_desc, start);                                   \
    }

#endif
