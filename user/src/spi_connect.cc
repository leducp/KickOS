// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The connect of <kickos/driver/spi.h> and the calls of a bus another task serves, as messages of
// <kickos/sys/bus.h> to its endpoint, the `ep` of the bus, or in a transaction to its `hold`. The connect and
// the close send nothing.
//
// A new call on the class is a new op here and a new op in the service, together or not at all.
//
// kos_call is IN-PLACE, the reply overwriting the request buffer, so recv_cap is the full
// buffer size and the reply is read back from the same buffer.

#include <kickos/driver/served.h>
#include <kickos/driver/spi_calls.h>

#include <kickos/sys.h>       // kos_call, KOS_EP_MSG_MAX
#include <kickos/sys/bus.h>   // kos_bus_req/seg/rsp wire ABI
#include <kickos/sys/bytes.h> // mem_copy
#include <kickos/sys/errno.h>

#include <stdint.h>
#include <stddef.h>

namespace kickos::spi::proxy
{
namespace
{
    // kos_spi_device.prog: the rate the device was opened with, which each request carries.
    constexpr unsigned PROG_HZ = 0u;

    struct kos_bus_req request(uint8_t op, struct kos_spi_device const* d, uint8_t nseg)
    {
        struct kos_bus_req req;
        req.proto = KOS_BUS_SPI;
        req.op = op;
        req.device = d->cs;
        req.nseg = nseg;
        req.hz = d->prog[PROG_HZ];
        req.addr = 0u;
        req.mode = d->mode;
        req.word_bits = d->word_bits;
        return req;
    }

    // TWO statuses to split: the kernel-level one is kos_call's own return, the service-level
    // one is kos_bus_rsp.status. Returns the payload byte count, or a negative kos_errno.
    int32_t reply_payload(unsigned char const* buf, int32_t rc, size_t* off)
    {
        if (rc < 0)
        {
            return rc;
        }
        if (static_cast<size_t>(rc) < sizeof(struct kos_bus_rsp))
        {
            return -KOS_EIO; // reply too short to carry a status header
        }
        struct kos_bus_rsp rsp;
        mem_copy(&rsp, buf, sizeof(rsp));
        if (rsp.status < 0)
        {
            return rsp.status;
        }
        size_t got = rsp.len;
        size_t const avail = static_cast<size_t>(rc) - sizeof(struct kos_bus_rsp);
        if (got > avail)
        {
            got = avail; // reply clamped in transit
        }
        *off = sizeof(struct kos_bus_rsp);
        return static_cast<int32_t>(got);
    }

    // The answer to a request on the hold endpoint. -KOS_EPERM says that another client holds the bus. One that
    // came past the deadline of this transaction is late, and one before it is from a new service, which
    // never had it.
    int32_t held_answer(struct kos_spi_bus const* b, int32_t rc)
    {
        if (rc != -KOS_EPERM)
        {
            return rc;
        }
        if (b->held_until.ns <= kos_monotonic_now().ns)
        {
            return -KOS_ETIMEDOUT;
        }
        return -KOS_EPIPE;
    }

    // A request with no segment, to be answered by `until`, which a BEGIN carries too. Returns the bytes
    // answered, at `payload` as far as `size`.
    int32_t ask(kos_cap_t ep, struct kos_bus_req const& req, kos_monotonic_t until, void* payload, size_t size)
    {
        unsigned char buf[sizeof(req) + sizeof(struct kos_bus_deadline)];
        mem_copy(buf, &req, sizeof(req));
        size_t len = sizeof(req);
        if (req.op == KOS_BUS_OP_BEGIN)
        {
            struct kos_bus_deadline deadline;
            deadline.lo = static_cast<uint32_t>(until.ns);
            deadline.hi = static_cast<uint32_t>(static_cast<uint64_t>(until.ns) >> 32);
            mem_copy(buf + len, &deadline, sizeof(deadline));
            len += sizeof(deadline);
        }
        size_t off = 0u;
        int32_t const got = reply_payload(buf, kos_call(ep, buf, len, sizeof(buf), until), &off);
        if (got >= 0 and static_cast<size_t>(got) >= size)
        {
            mem_copy(payload, buf + off, size);
        }
        return got;
    }

    int32_t device_open(struct kos_spi_device* d, struct kos_spi_bus* b, struct kos_spi_device_config const* cfg)
    {
        if (cfg->rsv != 0u)
        {
            return -KOS_EINVAL; // no field of the wire carries it to the service
        }

        struct kos_spi_device made = {};
        made.bus = b;
        made.prog[PROG_HZ] = cfg->hz;
        made.cs = cfg->cs;
        made.mode = cfg->mode;
        made.word_bits = cfg->word_bits;

        uint32_t hz = 0u;
        int32_t const got =
            ask(b->ep, request(KOS_BUS_OP_CONFIG, &made, 0u), KOS_NEVER, &hz, sizeof(hz));
        if (got < 0)
        {
            return got;
        }
        if (static_cast<size_t>(got) < sizeof(hz))
        {
            return -KOS_EIO; // a CONFIG reply without an achieved rate is not an answer
        }
        if (hz == 0u or hz > static_cast<uint32_t>(INT32_MAX))
        {
            return -KOS_EIO; // the far side reported no rate: never echo the request
        }
        made.hz = hz;
        *d = made;
        return static_cast<int32_t>(hz);
    }

    int32_t transfer(struct kos_spi_device* d, struct kos_bus_seg const* seg, uint8_t nseg, unsigned char* buf,
                     uint32_t len)
    {
        unsigned char msg[KOS_EP_MSG_MAX];
        struct kos_bus_req const req = request(KOS_BUS_OP_XFER, d, nseg);
        size_t const segs = static_cast<size_t>(nseg) * sizeof(struct kos_bus_seg);
        size_t const framing = sizeof(req) + segs;
        mem_copy(msg, &req, sizeof(req));
        mem_copy(msg + sizeof(req), seg, segs);
        mem_copy(msg + framing, buf, len);

        kos_cap_t ep = d->bus->ep;
        kos_monotonic_t until = KOS_NEVER;
        if (d->bus->held != nullptr)
        {
            // A service that died and was started again does not receive here for this client's transaction.
            ep = d->bus->hold;
            until = d->bus->held_until;
        }
        size_t off = 0u;
        int32_t const got = reply_payload(msg, kos_call(ep, msg, framing + len, sizeof(msg), until), &off);
        if (got < 0 and d->bus->held != nullptr)
        {
            return held_answer(d->bus, got);
        }
        if (got < 0)
        {
            return got;
        }
        if (static_cast<uint32_t>(got) != len)
        {
            // Full duplex: a transfer that clocked returns exactly as many bytes as it sent, so
            // anything else is a truncated transaction the caller cannot resume.
            return -KOS_EIO;
        }
        mem_copy(buf, msg + off, len);
        return static_cast<int32_t>(len);
    }

    int32_t begin(struct kos_spi_device* d, kos_monotonic_t until)
    {
        if (d->bus->hold == KOS_CAP_NONE)
        {
            return -KOS_ENOTSUP;
        }
        return ask(d->bus->ep, request(KOS_BUS_OP_BEGIN, d, 0u), until, nullptr, 0u);
    }

    int32_t end(struct kos_spi_device* d, kos_monotonic_t until)
    {
        return held_answer(d->bus, ask(d->bus->hold, request(KOS_BUS_OP_END, d, 0u), until, nullptr, 0u));
    }

    int32_t bus_close(struct kos_spi_bus*)
    {
        return 0;
    }

    constexpr struct kos_spi_calls SERVICE = {
        .device_open = device_open,
        .transfer = transfer,
        .begin = begin,
        .end = end,
        .bus_close = bus_close,
    };
}
}

extern "C" int32_t kos_spi_bus_connect(struct kos_spi_bus* b, char const* path)
{
    if (b == nullptr or path == nullptr)
    {
        return -KOS_EINVAL;
    }
    *b = {};
    int32_t const ep = kickos::driver::served_endpoint(path);
    if (ep < 0)
    {
        return ep;
    }
    b->ep = static_cast<kos_cap_t>(ep);
    b->hold = kickos::driver::hold_endpoint(path);
    b->calls = &kickos::spi::proxy::SERVICE;
    return 0;
}
