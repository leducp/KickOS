// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The connect of <kickos/driver/i2c.h> and the calls of a bus another task serves, as messages of
// <kickos/sys/bus.h> to its endpoint, the `ep` of the bus. The connect and the close send nothing.
//
// A new call on the class is a new op here and a new op in the service, together or not at all.

#include <kickos/driver/i2c_calls.h>
#include <kickos/driver/served.h>

#include <kickos/sys.h>       // kos_call, KOS_EP_MSG_MAX
#include <kickos/sys/bus.h>   // the messages
#include <kickos/sys/bytes.h> // mem_copy
#include <kickos/sys/errno.h>

#include <stddef.h>
#include <stdint.h>

namespace kickos::i2c::proxy
{
namespace
{
    // kos_i2c_device.prog: the rate the device was opened with, which each request carries.
    constexpr unsigned PROG_HZ = 0u;

    struct kos_bus_req request(uint8_t op, struct kos_i2c_device const* d, uint8_t nseg)
    {
        struct kos_bus_req req;
        req.proto = KOS_BUS_I2C;
        req.op = op;
        req.device = 0u;
        req.nseg = nseg;
        req.hz = d->prog[PROG_HZ];
        req.addr = d->addr;
        req.mode = d->mode;
        req.word_bits = 0u;
        return req;
    }

    // Sends the `len` bytes of `msg`, KOS_EP_MSG_MAX bytes long, and reads the header of the reply back from it.
    // Returns the bytes that came behind that header, or what the call or the service answered.
    int32_t ask(kos_cap_t ep, unsigned char* msg, size_t len, kos_monotonic_t until, struct kos_bus_rsp* rsp)
    {
        *rsp = {};
        int32_t const rc = kos_call(ep, msg, len, KOS_EP_MSG_MAX, until);
        if (rc < 0)
        {
            return rc;
        }
        if (static_cast<size_t>(rc) < sizeof(*rsp))
        {
            return -KOS_EIO;
        }
        mem_copy(rsp, msg, sizeof(*rsp));
        if (rsp->status < 0)
        {
            return rsp->status;
        }
        if (rsp->len != static_cast<size_t>(rc) - sizeof(*rsp))
        {
            return -KOS_EIO;
        }
        return rsp->len;
    }

    int32_t device_open(struct kos_i2c_device* d, struct kos_i2c_bus* b, struct kos_i2c_device_config const* cfg)
    {
        // Whether its controller sends 10-bit addresses is the service's to say.
        int32_t const bad = kos_i2c_device_cfg_check(cfg, KOS_I2C_ENGINE_ADDR_10BIT);
        if (bad != 0)
        {
            return bad;
        }
        d->bus = b;
        d->prog[PROG_HZ] = cfg->hz;
        d->addr = cfg->addr;
        d->mode = cfg->mode;

        unsigned char msg[KOS_EP_MSG_MAX];
        struct kos_bus_req const req = request(KOS_BUS_OP_CONFIG, d, 0u);
        mem_copy(msg, &req, sizeof(req));
        struct kos_bus_rsp rsp;
        int32_t const got = ask(b->ep, msg, sizeof(req), KOS_NEVER, &rsp);
        if (got < 0)
        {
            return got;
        }
        uint32_t hz = 0u;
        if (static_cast<size_t>(got) == sizeof(hz))
        {
            mem_copy(&hz, msg + sizeof(rsp), sizeof(hz));
        }
        if (hz == 0u or hz > static_cast<uint32_t>(INT32_MAX))
        {
            return -KOS_EIO; // no rate came: never echo the request
        }
        d->hz = hz;
        return static_cast<int32_t>(hz);
    }

    bool reads(struct kos_bus_seg const& seg)
    {
        return (seg.flags & KOS_BUS_SEG_RD) != 0u;
    }

    int32_t transfer(struct kos_i2c_device* d, struct kos_bus_seg const* seg, uint8_t nseg, unsigned char* buf,
                     uint32_t len, kos_monotonic_t until, uint32_t* xferred)
    {
        unsigned char msg[KOS_EP_MSG_MAX];
        struct kos_bus_req const req = request(KOS_BUS_OP_XFER, d, nseg);
        struct kos_bus_deadline deadline;
        deadline.lo = static_cast<uint32_t>(until.ns);
        deadline.hi = static_cast<uint32_t>(static_cast<uint64_t>(until.ns) >> 32);
        size_t const segs = nseg * sizeof(struct kos_bus_seg);
        mem_copy(msg, &req, sizeof(req));
        mem_copy(msg + sizeof(req), &deadline, sizeof(deadline));
        mem_copy(msg + sizeof(req) + sizeof(deadline), seg, segs);

        size_t sent = sizeof(req) + sizeof(deadline) + segs;
        uint32_t at = 0u;
        uint32_t wanted = 0u;
        for (uint8_t i = 0u; i < nseg; i++)
        {
            if (reads(seg[i]))
            {
                wanted += seg[i].len;
            }
            else
            {
                mem_copy(msg + sent, buf + at, seg[i].len);
                sent += seg[i].len;
            }
            at += seg[i].len;
        }

        struct kos_bus_rsp rsp;
        int32_t const got = ask(d->bus->ep, msg, sent, until, &rsp);
        if (got < 0)
        {
            if (rsp.status < 0 and rsp.len <= len)
            {
                *xferred = rsp.len;
            }
            return got;
        }
        if (static_cast<uint32_t>(got) != wanted)
        {
            return -KOS_EIO;
        }
        unsigned char const* from = msg + sizeof(rsp);
        at = 0u;
        for (uint8_t i = 0u; i < nseg; i++)
        {
            if (reads(seg[i]))
            {
                mem_copy(buf + at, from, seg[i].len);
                from += seg[i].len;
            }
            at += seg[i].len;
        }
        *xferred = len;
        return static_cast<int32_t>(len);
    }

    int32_t bus_close(struct kos_i2c_bus*)
    {
        return 0;
    }

    constexpr struct kos_i2c_calls SERVICE = {
        .device_open = device_open,
        .transfer = transfer,
        .bus_close = bus_close,
    };
}
}

extern "C" int32_t kos_i2c_bus_connect(struct kos_i2c_bus* b, char const* path)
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
    b->calls = &kickos::i2c::proxy::SERVICE;
    return 0;
}
