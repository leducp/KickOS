// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What a server of <kickos/sys/uart.h> does whatever its device: the rights, the mode, the counters' wire
// image and the CRLF expansion. No register and no queue.

#ifndef KICKOS_SYS_CONSOLE_RING_H
#define KICKOS_SYS_CONSOLE_RING_H

#include <kickos/sys/atomic.h>
#include <kickos/sys/rights.h>
#include <kickos/sys/uart.h>

#include <stdint.h>

// The board's CRLF posture, set by the build. An out-of-tree consumer reaching this header
// through find_package(KickOS) gets no -D, so an undefined knob must mean "raw" rather than
// a compile error.
#ifndef KICKOS_CONSOLE_CRLF
#define KICKOS_CONSOLE_CRLF 0
#endif

namespace kickos::console
{

// The write-policy bits a service stores per endpoint. They ARE the wire flags of
// <kickos/sys/uart.h>, stored verbatim, so there is one definition of each bit.
enum
{
    KOS_CONSOLE_MODE_MASK = KOS_UART_F_NONBLOCK
};

// The right a framed op needs of its caller's badge (<kickos/sys/rights.h>). KOS_UART_CONFIGURE needs
// none here: only a request that changes the setting needs `config`, which the transport checks. An
// unknown op needs none, and is refused as unknown.
uint32_t op_right(uint8_t op);

// Apply a KOS_UART_SET_MODE request. Returns 0, or the negative KOS_E* to reply with.
//
// `required` names mode bits the transport cannot clear. A ring whose consumer may never
// exist cannot honour a blocking write, that being unbounded, so it requires
// KOS_UART_F_NONBLOCK and REFUSES a request to clear it. A caller asking for back-pressure
// it cannot have is told so, instead of being given a hang; the framed KOS_UART_WRITE op is
// where such a caller gets an exact per-call count and can retry.
//
// An unknown bit is refused rather than masked away, so a flag this build does not know
// cannot read back as accepted. Nothing is stored on any refusal.
int32_t mode_apply(Atomic<uint32_t, Order::RELAXED>* mode, uint32_t flags, uint32_t required);

// Build the KOS_UART_STATS payload out of the LIVE counters, field by field: the
// interrupt side may be another thread, so no two fields need belong to the same instant. Every receive
// and IRQ field reads 0 to a caller whose `badge` lacks `read`, and `measured` states none of them: their
// timing is the console's input.
void stats_pack(uint8_t* wire, struct kos_uart_stats const* live, uint32_t badge);

// The client side of the same reply.
void stats_unpack(struct kos_uart_stats* dst, uint8_t const* wire);

// Expand '\n' to "\r\n" from `in` into `out`, stopping at whichever runs out first. Returns
// the cooked length written; `*taken` receives the INPUT bytes it represents.
//
// A '\n' is never split from its '\r': the loop stops before an input byte whose expansion
// would not fit whole, so `*taken` is always a clean resume point.
uint32_t cook_crlf(uint8_t const* in, uint32_t in_n, uint8_t* out,
                          uint32_t out_cap, uint32_t* taken);

}

#endif
