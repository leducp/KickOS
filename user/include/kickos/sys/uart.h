// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The UART service wire ABI: what a client and a buffered userspace UART driver exchange
// over a kos_call endpoint. Same shape and same rules as <kickos/sys/bus.h>: fixed-width
// fields, no pointers, no padding holes, payload inline in the KOS_EP_MSG_MAX buffer, sizes
// pinned by the asserts at the bottom.
//
// The driver replies out of ring state and never parks a client on hardware, but in two cases: a
// KOS_UART_DRAIN and a KOS_UART_CONFIGURE are answered once what was queued has left, and while a plain
// send waits for room in the uart program's queue, that program answers nobody.

#ifndef KICKOS_SYS_UART_H
#define KICKOS_SYS_UART_H

#include <stdint.h>
#include <iso646.h> // and / or / not are macros in C, not keywords

#include <kickos/sys.h>
#include <kickos/sys/request.h>
#include <kickos/sys/static_assert.h>

#ifdef __cplusplus
extern "C"
{
#endif

enum kos_uart_op
{
    // Baud and frame format (kos_uart_configure). The reply carries the rate the channel then runs
    // at. A REQUEST FOR THE SETTING IN PLACE touches nothing and needs no right: baud 0,
    // the rate asked last or the rate the channel runs at, with the same frame, and 115200 on a console
    // the kernel left within 3 % of it. Any other needs `config`. For it the service sends what it holds
    // first, as for a KOS_UART_DRAIN, whose refusals it answers too. The bytes received before are
    // dropped. A refusal keeps the old setting. A byte that arrives while the setting changes, refused or
    // not, is lost. A client has one change waiting at most: a newer request that is not refused at once withdraws
    // it, and it is answered -KOS_ECANCELED. A service whose line has no rate at all answers -KOS_ENOTSUP to every request.
    KOS_UART_CONFIGURE = 0,
    KOS_UART_WRITE = 1,     // queue bytes for TX; may accept fewer than offered
    KOS_UART_READ = 2,      // take up to len bytes from RX; may return 0
    KOS_UART_STATS = 3,     // the driver's counters, including what it dropped
    // Set write policy for the UNFRAMED console arm, from kos_uart_flags. Refused with
    // -KOS_ENOSYS by a service that has no unframed arm, so a mode can never be accepted
    // and then not applied.
    KOS_UART_SET_MODE = 4,
    // Wait until every byte the service took before this request has left the device, as far as
    // the device can tell: 0 once drained, -KOS_EAGAIN at once where too many others wait
    // already. The deadline of the call is the only one: on a line that never moves the answer never
    // comes. With KOS_UART_F_NONBLOCK it tests once and waits for nothing.
    KOS_UART_DRAIN = 5
};

// Frame format for KOS_UART_CONFIGURE. Chip-neutral by SHAPE: the driver maps these onto
// its own register encoding.
enum kos_uart_parity
{
    KOS_UART_PARITY_NONE = 0,
    KOS_UART_PARITY_EVEN = 1,
    KOS_UART_PARITY_ODD = 2,
    KOS_UART_PARITY_MARK = 3, // stick parity: the parity bit is always 1
    KOS_UART_PARITY_SPACE = 4 // stick parity: the parity bit is always 0
};

enum kos_uart_flags
{
    // KOS_UART_READ: a blocking read. A driver that does not implement it MUST refuse the
    // flag with -KOS_ENOSYS rather than silently returning 0 bytes, so a client cannot
    // mistake "not supported" for "no data". kos_uart_read waits in the client and never sets it.
    KOS_UART_F_BLOCK = 1 << 0,
    // KOS_UART_DRAIN: answer -KOS_EAGAIN at once with bytes still in flight. Any other flag there is
    // refused with -KOS_EINVAL.
    //
    // KOS_UART_SET_MODE: O_NONBLOCK for the unframed console arm. Clear, a write waits for
    // ring room and does not give up; set, it takes what fits and returns.
    //
    // The unframed arm reports NO per-call count: every short accept adds its remainder to
    // stats.tx_dropped, read with the framed KOS_UART_STATS. A writer can pace itself on
    // that but cannot learn WHICH bytes went missing, so retry needs KOS_UART_WRITE, which
    // reports a short accept in its result.
    //
    // A transport whose ring may have no consumer at all REQUIRES this flag and refuses a
    // request to clear it with -KOS_ENOTSUP, a blocking write there being unbounded.
    KOS_UART_F_NONBLOCK = 1 << 1
};

struct kos_uart_req
{
    uint8_t op;    // enum kos_uart_op
    uint8_t flags; // enum kos_uart_flags
    uint16_t len;  // WRITE: payload bytes that follow; READ: bytes requested
    uint32_t baud; // CONFIGURE only, as are the three below; 0 keeps the rate asked last
    uint8_t data_bits;
    uint8_t parity; // enum kos_uart_parity
    uint8_t stop_bits;
    uint8_t rsv;
};

// The answer has the form of <kickos/sys/request.h>. Its result is the bytes accepted for a WRITE, the bytes that
// follow for a READ and a STATS, the rate in baud for a CONFIGURE, and 0 for the others.

typedef struct
{
    uint32_t v;
} kos_counter_t;

// EVERY counter below has exactly ONE writer: a second writer of any field loses updates,
// and nothing here can check that. The READER is a different thread, so the access is
// RELAXED-atomic rather than plain. Both helpers must also compile as C, which is what the
// __atomic builtins are doing here in place of <kickos/sys/atomic.h>.
static inline __attribute__((always_inline)) void kos_counter_increment(kos_counter_t* c,
                                                                        uint32_t delta)
{
    __atomic_store_n(&c->v, __atomic_load_n(&c->v, __ATOMIC_RELAXED) + delta,
                     __ATOMIC_RELAXED);
}

static inline __attribute__((always_inline)) uint32_t kos_counter_load(kos_counter_t const* c)
{
    return __atomic_load_n(&c->v, __ATOMIC_RELAXED);
}

// One bit for each counter of kos_uart_stats, in the order of its fields.
enum kos_uart_stat
{
    KOS_UART_STAT_TX_BYTES = 1 << 0,
    KOS_UART_STAT_RX_BYTES = 1 << 1,
    KOS_UART_STAT_TX_DROPPED = 1 << 2,
    KOS_UART_STAT_RX_DROPPED = 1 << 3,
    KOS_UART_STAT_RX_FRAMING = 1 << 4,
    KOS_UART_STAT_RX_PARITY = 1 << 5,
    KOS_UART_STAT_IRQ_WAKES = 1 << 6,
    KOS_UART_STAT_IRQ_SPURIOUS = 1 << 7,
    KOS_UART_STAT_RX_NOISE = 1 << 8
};

// Read by KOS_UART_STATS, and ALSO the driver's own live counters: they are its memory, and a driver
// that died takes them along. A restarted one counts from 0. Bytes still queued at a death reach no wire
// and no counter says so.
struct kos_uart_stats
{
    kos_counter_t tx_bytes;
    kos_counter_t rx_bytes;
    // Of plain sends: the bytes KOS_UART_F_NONBLOCK found no room for, and those a USB console lost.
    kos_counter_t tx_dropped;
    // Bytes lost on receive: those the RX ring had no room for, plus one for each hardware
    // overrun flag seen. A LOWER BOUND: the flag says one byte at least was lost, not how many,
    // and a channel with no such flag counts its ring's refusals alone (a USB CDC console, whose
    // bus holds the host back; the sim's).
    kos_counter_t rx_dropped;
    kos_counter_t rx_framing;   // framing errors seen (FER / FE / FRM_ERR)
    kos_counter_t rx_parity;    // parity errors seen (PER / PF / PARITY_ERR)
    kos_counter_t irq_wakes;    // interrupts served
    kos_counter_t irq_spurious; // of those, the ones that found nothing asserted
    kos_counter_t rx_noise;     // noise flags seen (NF); such a byte is delivered
    // enum kos_uart_stat: the counters this channel can measure. A COUNTER WHOSE BIT IS CLEAR
    // READS 0 AND SAYS NOTHING: its hardware has no such flag, or nothing here counts it.
    kos_counter_t measured;
};

// Add `counters` (enum kos_uart_stat) to what a channel measures. Whoever counts states its own:
// the engine at its open, a service where it counts. ONE WRITER AT A TIME, as for a counter.
static inline __attribute__((always_inline)) void kos_uart_stats_measure(struct kos_uart_stats* st,
                                                                         uint32_t counters)
{
    __atomic_store_n(&st->measured.v, __atomic_load_n(&st->measured.v, __ATOMIC_RELAXED) | counters,
                     __ATOMIC_RELAXED);
}

// 12 B of request framing leaves 244 B of inline payload under KOS_EP_MSG_MAX (256).
//
// kos_counter_t is pinned to the word it wraps: ten of them ARE the 40-byte wire image, and
// stats_pack / stats_unpack copy the struct whole.
KOS_STATIC_ASSERT(sizeof(kos_counter_t) == 4, "kos_counter_t must stay one uint32_t wide");
KOS_STATIC_ASSERT(KOS_ALIGNOF(kos_counter_t) == 4, "kos_counter_t must stay 4-aligned");
KOS_STATIC_ASSERT(sizeof(struct kos_uart_req) == 12, "kos_uart_req must stay 12 bytes (wire ABI)");
KOS_STATIC_ASSERT(sizeof(struct kos_uart_stats) == 40,
                  "kos_uart_stats must stay 40 bytes (wire ABI)");

// One request and its answer over a UART service endpoint. `buf` is the whole message,
// KOS_EP_MSG_MAX bytes, request and answer alike: the caller seats `carried` payload bytes at
// buf + sizeof(struct kos_uart_req) first, and the data of the answer is left at buf + KOS_ANSWER_DATA. `len`
// is sent as given, whatever `carried` is. Returns what kos_request_call does, and -KOS_EIO for a READ or a STATS
// whose result promises more data than came.
static inline int kos_uart_call_in_place(kos_cap_t ep, uint8_t* buf, uint8_t op, uint8_t flags,
                                         uint16_t len, size_t carried)
{
    struct kos_uart_req req;
    memset(&req, 0, sizeof(req));
    req.op = op;
    req.flags = flags;
    req.len = len;
    memcpy(buf, &req, sizeof(req));
    size_t data = 0;
    int32_t const result =
        kos_request_call(ep, buf, sizeof(req) + carried, KOS_EP_MSG_MAX, KOS_NEVER, &data);
    if ((op == KOS_UART_READ or op == KOS_UART_STATS) and result > 0 and (size_t)result > data)
    {
        return -KOS_EIO;
    }
    return result;
}

// The same call on a stack buffer: `payload` (len bytes, or none) is copied in, and up to
// `out_max` bytes of the answer's data are copied to `out`, the count then returned being the
// count copied. A payload over the message limit answers -KOS_EINVAL before any call.
static inline int kos_uart_call(kos_cap_t ep, uint8_t op, uint8_t flags, uint16_t len,
                                uint8_t const* payload, uint8_t* out, uint16_t out_max)
{
    uint8_t buf[KOS_EP_MSG_MAX];
    size_t carried = 0;
    if (payload != NULL)
    {
        if (len > KOS_EP_MSG_MAX - sizeof(struct kos_uart_req))
        {
            return -KOS_EINVAL;
        }
        memcpy(buf + sizeof(struct kos_uart_req), payload, len);
        carried = len;
    }
    int n = kos_uart_call_in_place(ep, buf, op, flags, len, carried);
    if (n > 0 and out != NULL)
    {
        if (n > (int)out_max)
        {
            n = (int)out_max;
        }
        if (n > KOS_EP_MSG_MAX - KOS_ANSWER_DATA)
        {
            n = KOS_EP_MSG_MAX - KOS_ANSWER_DATA;
        }
        memcpy(out, buf + KOS_ANSWER_DATA, (size_t)n);
    }
    return n;
}

// KOS_UART_CONFIGURE, answered by `until`. Returns the rate the channel runs at, or a negative kos_errno: those
// of kos_uart_open (<kickos/driver/uart.h>) for the rate and the frame, -KOS_EACCES for a change asked
// without `config`, which a service with one fixed rate gives nobody, -KOS_EAGAIN at once where too many others
// wait in the service, -KOS_ECANCELED for a change a newer request of the same client withdrew, and those of
// kos_call.
static inline int32_t kos_uart_configure(kos_cap_t ep, uint32_t baud, uint8_t data_bits, uint8_t parity,
                                         uint8_t stop_bits, kos_monotonic_t until)
{
    struct kos_uart_req msg;
    memset(&msg, 0, sizeof(msg));
    msg.op = KOS_UART_CONFIGURE;
    msg.baud = baud;
    msg.data_bits = data_bits;
    msg.parity = parity;
    msg.stop_bits = stop_bits;
    return kos_request_call(ep, &msg, sizeof(msg), sizeof(msg), until, NULL);
}

#ifdef __cplusplus
}
#endif

#endif
