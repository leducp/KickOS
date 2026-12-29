// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The ring side of a published console: the TX ring, the doorbell, the CRLF posture and the
// flush protocol. No register and no device class. The uart program takes from it the rules that need no
// second thread: the rights, the mode, the counters' wire image and the CRLF expansion. The ring, the
// doorbell and the flush are for a USB console driver, which has two threads.
//
// There the service thread owns TX `head` and the IRQ thread owns TX `tail`. One writer per index is
// what keeps the ring SPSC with no lock, which <byte_ring.h> requires and cannot check.

#ifndef KICKOS_SYS_CONSOLE_RING_H
#define KICKOS_SYS_CONSOLE_RING_H

#include <kickos/kos.h>
#include <kickos/sys.h>

#include <kickos/sys/atomic.h>
#include <kickos/sys/byte_ring.h>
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

// The BADGED notification copy the service thread rings to wake the consumer. Every
// two-thread console driver's spawn puts it at this index.
enum
{
    KOS_CONSOLE_CAP_DOORBELL = KOS_SPAWN_DELEGATED_CAP0 + 1
};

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
// other thread keeps writing them, so no two fields need belong to the same instant.
//
// `tx_lost` is added into tx_dropped, for a service that counts part of its TX loss in a
// field of its own. A service that does not passes 0. Every receive and IRQ field reads 0 to a
// caller whose `badge` lacks `read`, and `measured` states none of them: their timing is the
// console's input.
void stats_pack(uint8_t* wire, struct kos_uart_stats const* live, uint32_t tx_lost, uint32_t badge);

// The client side of the same reply.
void stats_unpack(struct kos_uart_stats* dst, uint8_t const* wire);

// ---------------------------------------------------------------------------------
// Queue bytes for transmit and ring the doorbell. Returns the bytes ACCEPTED, short of n on
// a full ring; the retry policy for the remainder belongs to the caller. EVERY producer path
// must go through here rather than open-coding push + notify.
//
// Rung on EVERY call, including one that accepted nothing: with the ring full the parked
// consumer has no other wake source, and gating on an idle -> busy edge loses the wake the
// other way (the consumer can drain, disarm and park between the test and the push).
uint32_t tx_write(struct kos_byte_ring* tx, struct kos_uart_stats* stats,
                         uint8_t const* p, uint32_t n);

constexpr std::chrono::microseconds KOS_CONSOLE_FLUSH_SLEEP{100}; // ~1 byte time at 115200 baud
constexpr uint32_t KOS_CONSOLE_FLUSH_MAX = 2000u;        // ~200 ms total

// ---------------------------------------------------------------------------------
// Block until nothing is left to send, or the budget runs out. Returns what is STILL
// outstanding, so 0 means drained.
//
// BOUNDED: it sits on the ORDERED shutdown path, where waiting forever costs the ability to halt at
// all, and losing a tail is the lesser failure.
//
// `inflight` counts bytes the consumer took OUT of the ring and handed to the device without
// seeing them complete: an empty ring is not an empty channel, and what it hides is the tail
// of the stream.
uint32_t flush(struct kos_byte_ring* tx, Atomic<uint32_t, Order::RELAXED> const* inflight);

// Staging window for the CRLF expansion. Any size is correct because the loop chunks.
constexpr uint32_t KOS_CONSOLE_COOK_CHUNK = 64;

// Expand '\n' to "\r\n" from `in` into `out`, stopping at whichever runs out first. Returns
// the cooked length written; `*taken` receives the INPUT bytes it represents.
//
// A '\n' is never split from its '\r': the loop stops before an input byte whose expansion
// would not fit whole, so `*taken` is always a clean resume point.
uint32_t cook_crlf(uint8_t const* in, uint32_t in_n, uint8_t* out,
                          uint32_t out_cap, uint32_t* taken);

// The CONSOLE write: push what fits of p, cooking '\n' to "\r\n" where the board asks for
// it. Returns the INPUT bytes accepted, so a caller's `n - took` stays input-byte
// accounting.
//
// The console arm cooks; a KOS_UART_WRITE op goes through tx_write and stays
// byte-transparent, because a client sending binary over the wire ABI must get its bytes
// back.
//
// EVERY '\n' is expanded, so an app writing "\r\n" gets "\r\r\n". On a short accept the
// input-to-cooked mapping is reported at the last CHUNK boundary, so tx_dropped can
// over-count by up to one chunk.
uint32_t write_console(struct kos_byte_ring* tx, struct kos_uart_stats* stats, uint8_t const* p, uint32_t n);

}

#endif
