// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Console request dispatch and framed/unframed receive loop.
// See console_ring.h for buffering, budgets, and CRLF handling.
// Transport must provide:
//   MODE_REQUIRED: mode bits that cannot be cleared.
//   flush(Shared*): drain the ring and the device's transmit path, bounded; 0 once drained,
//     -KOS_EBUSY when the bound expired first. KOS_UART_DRAIN answers it.
//   drained(Shared*): flush's test taken once, for a KOS_UART_DRAIN with KOS_UART_F_NONBLOCK.
//   configure(Shared*, kos_uart_req const&, bool granted): KOS_UART_CONFIGURE's rate, or a negative
//     kos_errno, -KOS_EACCES for a change asked without `granted`, the caller's `config` right.
//   tx_lost(Shared const*): transport TX losses added to reported drops.
// Shared must contain tx, rx, stats, mode, events, tx_buf, rx_buf, and the readiness latch `ready`.

#ifndef KICKOS_SYS_CONSOLE_SERVICE_H
#define KICKOS_SYS_CONSOLE_SERVICE_H

#include <kickos/kos.h>
#include <kickos/sys.h>

#include <kickos/sys/atomic.h>
#include <kickos/sys/byte_ring.h>
#include <kickos/sys/bytes.h> // mem_copy, mem_zero
#include <kickos/sys/console_ring.h>
#include <kickos/sys/driver_service.h> // service_publish
#include <kickos/sys/errno.h>
#include <kickos/sys/rights.h>
#include <kickos/sys/uart.h>

#include <stddef.h>
#include <stdint.h>

namespace kickos::console
{

// The request endpoint the service thread receives on. A descriptor granting the right caps
// in the wrong ORDER stalls silently.
enum
{
    KOS_CONSOLE_CAP_EP = KOS_SPAWN_DELEGATED_CAP0
};

// What the tasks that watch the endpoint are told of: bytes received, and room for the rest of a
// framed write that was cut short.
struct Events
{
    // The service thread sets it at a short accept, before it rings the doorbell; the IRQ thread
    // clears it.
    Atomic<uint32_t, Order::RELAXED> tx_short;
    uint32_t first; // the IRQ thread's capability for the first watcher
    // Bit i for watcher i. Receive timing is a reader's to know, as in KOS_UART_STATS.
    uint32_t readers; // told of bytes received
    uint32_t writers; // told of room
};

// For a driver whose thread 0 is its IRQ thread, holding the notification then every line.
void events_init(Events* events, struct kos_driver_instance const* in);

// Raises the bit of each watcher in `told`. The IRQ thread's alone: it holds the capabilities.
void events_raise(Events const* events, uint32_t told);

// The IRQ thread's, after each pass: tells the readers where the pass `received` bytes, and the writers
// where a short one waits and half the TX ring is free.
template <typename Shared>
void events_pass(Shared* sh, bool received)
{
    uint32_t told = 0u;
    if (received)
    {
        told = sh->events.readers;
    }
    if (sh->events.tx_short != 0u
        and kos_byte_ring_used(&sh->tx) <= static_cast<uint32_t>(sizeof(sh->tx_buf)) / 2u)
    {
        sh->events.tx_short = 0u;
        told = told | sh->events.writers;
    }
    events_raise(&sh->events, told);
}

// Build a status reply in buf and return its length for the next reply-receive.
inline size_t reply_status(uint8_t* buf, int32_t status, uint16_t len)
{
    struct kos_uart_rsp rsp;
    rsp.status = status;
    rsp.len = len;
    rsp.rsv = 0;
    mem_copy(buf, &rsp, sizeof(rsp));
    return sizeof(rsp);
}

// Lay out the shared block. Not thread-safe: call it before either thread exists.
template <typename Transport, typename Shared>
void shared_init(Shared* s)
{
    mem_zero(s, sizeof(*s));
    kos_byte_ring_init(&s->tx, s->tx_buf, static_cast<uint32_t>(sizeof(s->tx_buf)));
    kos_byte_ring_init(&s->rx, s->rx_buf, static_cast<uint32_t>(sizeof(s->rx_buf)));
    if (Transport::MODE_REQUIRED != 0u)
    {
        s->mode = Transport::MODE_REQUIRED;
    }
}

// Handle one request in place and return the response length. Read request
// fields before overwriting them. Every path must build a response.
template <typename Transport, typename Shared>
size_t serve_one(Shared* sh, uint32_t badge, uint8_t* buf, size_t n)
{
    if (n < sizeof(struct kos_uart_req))
    {
        return reply_status(buf, -KOS_EINVAL, 0);
    }
    struct kos_uart_req req;
    mem_copy(&req, buf, sizeof(req));
    if (not kos_badge_grants(badge, op_right(req.op)))
    {
        return reply_status(buf, -KOS_EACCES, 0);
    }
    uint8_t const* payload = buf + sizeof(req);
    size_t const payload_len = n - sizeof(req);

    switch (req.op)
    {
    case KOS_UART_WRITE:
    {
        if (req.len > payload_len)
        {
            return reply_status(buf, -KOS_EINVAL, 0);
        }
        // A short accept, zero included, is NOT an error: the client sees `len < req.len`
        // and retries.
        uint32_t const took = tx_write(&sh->tx, &sh->stats, payload, req.len);
        if (took < req.len and sh->events.writers != 0u)
        {
            // Rung again: the pass tx_write rang for may have run before the store.
            sh->events.tx_short = 1u;
            (void)kos_notify(KOS_CONSOLE_CAP_DOORBELL);
        }
        return reply_status(buf, 0, static_cast<uint16_t>(took));
    }
    case KOS_UART_READ:
    {
        if ((req.flags & KOS_UART_F_BLOCK) != 0)
        {
            return reply_status(buf, -KOS_ENOSYS, 0);
        }
        uint32_t want = req.len;
        if (want > KOS_EP_MSG_MAX - sizeof(struct kos_uart_rsp))
        {
            want = KOS_EP_MSG_MAX - sizeof(struct kos_uart_rsp);
        }
        struct kos_uart_rsp rsp;
        rsp.status = 0;
        rsp.rsv = 0;
        uint32_t const got = kos_byte_ring_pop(&sh->rx, buf + sizeof(rsp), want);
        rsp.len = static_cast<uint16_t>(got);
        mem_copy(buf, &rsp, sizeof(rsp));
        return sizeof(rsp) + got;
    }
    case KOS_UART_STATS:
    {
        struct kos_uart_rsp rsp;
        rsp.status = 0;
        rsp.len = static_cast<uint16_t>(sizeof(struct kos_uart_stats));
        rsp.rsv = 0;
        mem_copy(buf, &rsp, sizeof(rsp));
        stats_pack(buf + sizeof(rsp), &sh->stats, Transport::tx_lost(sh), badge);
        return sizeof(rsp) + sizeof(struct kos_uart_stats);
    }
    case KOS_UART_SET_MODE:
    {
        return reply_status(buf, mode_apply(&sh->mode, req.flags, Transport::MODE_REQUIRED), 0);
    }
    case KOS_UART_CONFIGURE:
    {
        int32_t const rate = Transport::configure(sh, req, kos_badge_grants(badge, KOS_RIGHT_CONFIG) != 0);
        if (rate < 0)
        {
            return reply_status(buf, rate, 0);
        }
        size_t const at = reply_status(buf, 0, static_cast<uint16_t>(sizeof(rate)));
        mem_copy(buf + at, &rate, sizeof(rate));
        return at + sizeof(rate);
    }
    case KOS_UART_DRAIN:
    {
        if ((req.flags & ~static_cast<uint32_t>(KOS_UART_F_NONBLOCK)) != 0u)
        {
            return reply_status(buf, -KOS_EINVAL, 0);
        }
        if ((req.flags & KOS_UART_F_NONBLOCK) != 0)
        {
            return reply_status(buf, Transport::drained(sh), 0);
        }
        return reply_status(buf, Transport::flush(sh), 0);
    }
    default:
    {
        return reply_status(buf, -KOS_EINVAL, 0);
    }
    }
}

// Recv/dispatch loop with the CONSOLE arm. This endpoint carries TWO protocols: a kos_call is
// a kos_uart_req frame, a plain send is raw console bytes, and only an info-bearing recv tells
// them apart. Without `console` the raw bytes go out as they came, no '\n' expanded. Returns the
// receive's failure, only once the endpoint dies. Its caller has read the
// device half up on the latch, which this publishes service-ready before the first receive.
template <typename Transport, typename Shared>
int32_t console_serve_loop(Shared* sh, bool console = true)
{
    uint8_t msg[KOS_EP_MSG_MAX];
    struct kos_reply_recv_opts opts;
    kos_reply_recv_opts_init(&opts, KOS_CONSOLE_CAP_EP, 0u, KOS_NEVER);
    // Send this reply when receiving the next request.
    kos_cap_t reply_cap = KOS_CAP_NONE;
    size_t reply_len = 0;
    // Counted by this thread's writes.
    kos_uart_stats_measure(&sh->stats, KOS_UART_STAT_TX_BYTES | KOS_UART_STAT_TX_DROPPED);
    (void)driver::service_publish(&sh->ready);
    while (true)
    {
        // reply_cap SEATED: the kernel writes it only where the copy out succeeds, and a
        // ZEROED one is stdout's reserved index rather than the empty capability.
        opts.info.reply_cap = KOS_CAP_NONE;
        opts.info.badge = KOS_BADGE_NONE;
        int32_t const n = kos_reply_recv(reply_cap, msg,
                                         kos_call_lens_pack(reply_len, sizeof(msg)), &opts);
        reply_cap = KOS_CAP_NONE;
        reply_len = 0;
        if (n < 0)
        {
            // Continue after a client-buffer fault. The syscall has consumed the reply cap.
            if (kos::serve_transaction_failed(n))
            {
                continue;
            }
            return n;
        }
        if (opts.info.reply_cap != KOS_CAP_NONE)
        {
            reply_len = serve_one<Transport>(sh, opts.info.badge, msg, static_cast<size_t>(n));
            reply_cap = opts.info.reply_cap;
            continue;
        }
        // A zero-length plain send is a readiness probe and carries nothing.
        if (n == 0)
        {
            continue;
        }
        if (not kos_badge_grants(opts.info.badge, KOS_RIGHT_WRITE))
        {
            continue;
        }
        uint32_t took = 0;
        if (console)
        {
            took = write_console(&sh->tx, &sh->stats, msg, static_cast<uint32_t>(n), sh->mode);
        }
        else
        {
            took = push_some(&sh->tx, &sh->stats, msg, static_cast<uint32_t>(n), sh->mode);
        }
        // Disjoint from the in-flight loss the transport counts: these bytes never entered
        // tx_bytes.
        kos_counter_increment(&sh->stats.tx_dropped, static_cast<uint32_t>(n) - took);
    }
}

}

#endif
