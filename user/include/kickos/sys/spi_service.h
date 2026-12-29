// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// SPI endpoint service over the SPI class: each request carries the setting of its device, which
// kos_spi_device_open folds again, and names a chip select its client's badge grants. The driver owns bus
// setup and teardown outside this protocol.

#ifndef KICKOS_SYS_SPI_SERVICE_H
#define KICKOS_SYS_SPI_SERVICE_H

#include <kickos/kos.h>
#include <kickos/sys.h>

#include <kickos/driver/spi.h>
#include <kickos/sys/bus.h>   // kos_bus_req/seg/rsp wire ABI
#include <kickos/sys/bus_rights.h>
#include <kickos/sys/bytes.h> // mem_copy
#include <kickos/sys/driver_service.h>

#include <stdint.h>
#include <stddef.h>

namespace kickos::spi
{

// Child cap indices the driver thread reads. A bus whose engine polls its FIFOs is delegated
// the endpoints alone.
enum
{
    KOS_SPI_CAP_EP = KOS_SPAWN_DELEGATED_CAP0,        // the request endpoint (WAIT)
    KOS_SPI_CAP_HOLD = KOS_SPAWN_DELEGATED_CAP0 + 1,  // the endpoint of the client in a transaction (WAIT)
    // Both present exactly when the bus has a line: the object the engine waits on, and the
    // line cap it acks. The bring-up puts LINE 0 on BIT 0.
    KOS_SPI_CAP_NOTIFY = KOS_SPAWN_DELEGATED_CAP0 + 2,
    KOS_SPI_CAP_LINE = KOS_SPAWN_DELEGATED_CAP0 + 3
};

enum
{
    KOS_SPI_BIT_LINE = 1u << 0
};

// Build an error reply without RX data; return its length for reply-receive.
inline size_t reply_error(unsigned char* buf, int16_t status)
{
    struct kos_bus_rsp rsp;
    rsp.status = status;
    rsp.len = 0;
    mem_copy(buf, &rsp, sizeof(rsp));
    return sizeof(rsp);
}

// Whether the client whose capability carries `badge` may name chip select `cs`: bit `cs` of its badge. An
// unbadged client reaches none.
inline bool select_granted(uint32_t badge, uint8_t cs)
{
    return cs < KOS_BADGE_SELECT_BITS and ((badge >> cs) & 1u) != 0u;
}
static_assert(KOS_SPI_CS_NONE == KOS_BADGE_SELECT_BITS - 1u,
              "the last of a badge's chip selects stands for none");

// The transaction a client holds the bus with.
struct Hold
{
    uint32_t badge = KOS_BADGE_NONE; // the holder's, KOS_BADGE_NONE while the bus is free
    kos_monotonic_t until = {};
    struct kos_spi_device dev = {}; // what kos_spi_begin was called with, so it stays in place

    bool active() const
    {
        return badge != KOS_BADGE_NONE;
    }

    // Releases the chip select where nothing has yet: 0, or what ended the transaction before.
    int32_t end()
    {
        badge = KOS_BADGE_NONE;
        return kos_spi_end(&dev);
    }
};

// The transfer whose framing is in `buf`, on `dev`: the length of the response.
// Gather TX data toward the start of buf; forward copying is safe because
// the reply header is smaller than the request framing (checked below).
static_assert(sizeof(struct kos_bus_req) + sizeof(struct kos_bus_seg) > sizeof(struct kos_bus_rsp),
              "the reply header is wider than the framing the gather skips, so the in-place "
              "move would be an ASCENDING overlapping copy and would read bytes it has "
              "already overwritten");
inline int32_t serve_transfer(struct kos_spi_device* dev, struct kos_bus_req const& req, unsigned char* buf,
                              size_t n)
{
    if (req.nseg < 1u or req.nseg > KOS_BUS_SEG_MAX)
    {
        return -KOS_EINVAL;
    }
    size_t const framing =
        sizeof(struct kos_bus_req) + static_cast<size_t>(req.nseg) * sizeof(struct kos_bus_seg);
    if (n < framing)
    {
        return -KOS_EINVAL;
    }

    struct kos_bus_seg seg[KOS_BUS_SEG_MAX];
    uint32_t total = 0u;
    for (unsigned s = 0; s < req.nseg; s++)
    {
        mem_copy(&seg[s], buf + sizeof(struct kos_bus_req) + s * sizeof(struct kos_bus_seg),
                 sizeof(seg[s]));
        total += seg[s].len;
    }
    if (framing + total > n)
    {
        return -KOS_EINVAL; // segment lengths exceed the message
    }
    // The class's own ceiling, applied BEFORE the gather: the reply buffer below is sized for
    // it, so an oversized total must be refused rather than copied and then refused.
    if (total > static_cast<uint32_t>(KOS_SPI_XFER_MAX))
    {
        return -KOS_EINVAL;
    }

    // RX overwrites the gathered TX data after the reply header.
    unsigned char* work = buf + sizeof(struct kos_bus_rsp);
    mem_copy(work, buf + framing, total);
    return kos_spi_transfer(dev, seg, req.nseg, work, total);
}

// Gives the bus to the client of `badge`, to the deadline after the header in `buf`.
inline int32_t serve_begin(Hold& hold, struct kos_spi_device const& dev, uint32_t badge, unsigned char const* buf,
                           size_t n)
{
    struct kos_bus_deadline deadline;
    if (n < sizeof(struct kos_bus_req) + sizeof(deadline))
    {
        return -KOS_EINVAL;
    }
    mem_copy(&deadline, buf + sizeof(struct kos_bus_req), sizeof(deadline));
    kos_monotonic_t until = {};
    until.ns = static_cast<int64_t>((static_cast<uint64_t>(deadline.hi) << 32) | deadline.lo);
    hold.dev = dev;
    int32_t const rc = kos_spi_begin(&hold.dev, until);
    if (rc == 0)
    {
        hold.badge = badge;
        hold.until = until;
    }
    return rc;
}

// Handle one request in place and return its response length. While `hold` is active, the request came on
// the hold endpoint. A failed request of the holder ends its transaction: the client takes every failure
// as the end of it.
inline size_t serve_one(struct kos_spi_bus* bus, Hold& hold, uint32_t badge, unsigned char* buf, size_t n)
{
    if (hold.active() and badge != hold.badge)
    {
        return reply_error(buf, -KOS_EPERM);
    }
    struct kos_bus_req req = {};
    int32_t rc = 0;
    if (n < sizeof(req))
    {
        rc = -KOS_EINVAL;
    }
    else
    {
        mem_copy(&req, buf, sizeof(req)); // the request may be unaligned for the 32-bit fields
        if (req.proto != KOS_BUS_SPI or req.op > KOS_BUS_OP_END or req.addr != 0u)
        {
            rc = -KOS_EINVAL;
        }
        else if (not select_granted(badge, req.device)
                 or not kos_badge_grants(badge, bus::request_rights(req, nullptr, 0u)))
        {
            rc = -KOS_EACCES;
        }
    }

    if (hold.active())
    {
        // On the device of the begin, whatever setting the request names.
        if (rc == 0 and req.op == KOS_BUS_OP_XFER)
        {
            rc = serve_transfer(&hold.dev, req, buf, n);
        }
        else if (rc == 0 and req.op == KOS_BUS_OP_END)
        {
            rc = hold.end();
        }
        else if (rc == 0)
        {
            rc = -KOS_EINVAL;
        }
        if (rc < 0 and hold.active())
        {
            (void)hold.end();
        }
    }
    else if (rc == 0)
    {
        struct kos_spi_device_config cfg = {};
        cfg.hz = req.hz;
        cfg.cs = req.device;
        cfg.mode = req.mode;
        cfg.word_bits = req.word_bits;
        struct kos_spi_device dev;
        int32_t const hz = kos_spi_device_open(&dev, bus, &cfg);
        if (hz < 0)
        {
            rc = hz;
        }
        else if (req.op == KOS_BUS_OP_XFER)
        {
            rc = serve_transfer(&dev, req, buf, n);
        }
        else if (req.op == KOS_BUS_OP_CONFIG)
        {
            mem_copy(buf + sizeof(struct kos_bus_rsp), &hz, sizeof(hz));
            rc = static_cast<int32_t>(sizeof(hz));
        }
        else if (req.op == KOS_BUS_OP_BEGIN)
        {
            rc = serve_begin(hold, dev, badge, buf, n);
        }
        else
        {
            rc = -KOS_EPERM; // an END of nothing
        }
    }
    if (rc < 0)
    {
        return reply_error(buf, static_cast<int16_t>(rc));
    }
    struct kos_bus_rsp rsp;
    rsp.status = 0;
    rsp.len = static_cast<uint16_t>(rc);
    mem_copy(buf, &rsp, sizeof(rsp));
    return sizeof(rsp) + static_cast<size_t>(rc);
}

// The driver's recv/dispatch loop. Returns the receive's failure, only once an endpoint no
// longer serves.
inline int32_t serve_loop(struct kos_spi_bus* bus)
{
    Hold hold;
    unsigned char msg[KOS_EP_MSG_MAX];
    struct kos_reply_recv_opts opts;
    // Send this reply when receiving the next request.
    kos_reply_t reply_to = KOS_REPLY_NONE;
    size_t reply_len = 0;
    while (true)
    {
        // Checked here and not left to the receive, which takes a message already queued past its deadline.
        if (hold.active() and hold.until.ns <= kos_monotonic_now().ns)
        {
            (void)hold.end();
        }
        kos_reply_recv_opts_init(&opts, KOS_SPI_CAP_EP, 0u, KOS_NEVER);
        if (hold.active())
        {
            // The other clients wait on the first endpoint, in the kernel's queue.
            kos_reply_recv_opts_init(&opts, KOS_SPI_CAP_HOLD, 0u, hold.until);
        }
        opts.info.reply_to = KOS_REPLY_NONE;
        // Never the previous client's: a receive that wrote no info grants nothing.
        opts.info.badge = KOS_BADGE_NONE;
        long const n = kos_reply_recv(reply_to, msg,
                                      kos_call_lens_pack(reply_len, sizeof(msg)), &opts);
        reply_to = KOS_REPLY_NONE;
        reply_len = 0;
        if (n < 0)
        {
            // Continue after a client-buffer fault, and past the end of a transaction.
            if (kos::serve_transaction_failed(static_cast<int32_t>(n))
                or (n == -KOS_ETIMEDOUT and hold.active()))
            {
                continue;
            }
            return static_cast<int32_t>(n);
        }
        if (opts.info.reply_to == KOS_REPLY_NONE)
        {
            continue; // plain send: not part of the bus call/reply protocol
        }
        reply_len = serve_one(bus, hold, opts.info.badge, msg, static_cast<size_t>(n));
        reply_to = opts.info.reply_to;
    }
}

// ---------------------------------------------------------------------------------
// The class-side half of the descriptor check. The generic validator cannot know that
// serve_loop receives on KOS_SPI_CAP_EP and KOS_SPI_CAP_HOLD and that a bus config naming a line names
// KOS_SPI_CAP_NOTIFY and KOS_SPI_CAP_LINE, so a descriptor granting the right caps
// in the wrong ORDER passes
// valid() and stalls silently.
constexpr bool desc_ok(driver::Descriptor const& d)
{
    // The bus handle and its transaction live on the driver thread's own stack, so a second
    // thread would serve against state it cannot reach.
    if (d.thread_count != 1u)
    {
        return false;
    }
    // kos_spi_bus_config carries ONE irq cap and KOS_SPI_CAP_LINE is the only line index this
    // substrate names, so a second line would be claimed and never waited on.
    if (d.line_count > 1u)
    {
        return false;
    }
    // No Shared, no ring, no doorbell: this substrate lays out no block, so there is no latch
    // for a barrier to poll.
    if (d.block_size != 0u or d.ready_offset != driver::KOS_DRV_READY_NONE)
    {
        return false;
    }
    // One cap per resource this bus has, and nothing spare. A line brings TWO: the object
    // the engine waits on and the line cap it acks.
    if (d.threads[0].cap_count != 2u + 2u * d.line_count)
    {
        return false;
    }
    if (d.threads[0].caps[0].resource != driver::KOS_DRV_RES_EP
        or (d.threads[0].caps[0].rights & KOS_CAP_WAIT) == 0u
        or d.threads[0].caps[1].resource != driver::KOS_DRV_RES_HOLD
        or (d.threads[0].caps[1].rights & KOS_CAP_WAIT) == 0u)
    {
        return false;
    }
    if (d.line_count == 0u)
    {
        return true;
    }
    // UNBADGED: this thread binds the whole object rather than signalling one bit of it.
    if (d.threads[0].caps[2].resource != driver::KOS_DRV_RES_NOTIFY
        or d.threads[0].caps[2].badge != 0u
        or (d.threads[0].caps[2].rights & KOS_CAP_WAIT) == 0u)
    {
        return false;
    }
    // WAIT, never SIGNAL: the driver services the line, it does not ring its own doorbell.
    if (d.threads[0].caps[3].resource != driver::KOS_DRV_RES_LINE0
        or (d.threads[0].caps[3].rights & KOS_CAP_WAIT) == 0u)
    {
        return false;
    }
    return true;
}

}

#endif
