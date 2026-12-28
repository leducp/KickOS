// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The connect of <kickos/driver/spi.h> and the calls of a bus another task serves, as messages of
// <kickos/sys/bus.h> to its endpoint, the `ep` of the bus. The connect and the close send nothing.
//
// A new call on the class is a new op here and a new op in the service, together or not at all.
//
// kos_call is IN-PLACE, the reply overwriting the request buffer, so recv_cap is the full
// buffer size and the reply is read back from the same buffer.

#include <kickos/driver/served.h>
#include <kickos/driver/spi_calls.h>

#include <kickos/sys.h>       // kos_call, KOS_EP_MSG_MAX
#include <kickos/sys/bus.h>   // kos_bus_req/seg/rsp/cfg wire ABI
#include <kickos/sys/bytes.h> // mem_copy / mem_zero
#include <kickos/sys/errno.h>

#include <stdint.h>
#include <stddef.h>

namespace kickos::spi::proxy
{
namespace
{
    // The region path is specified in kos_bus_req.region_cap and DEFERRED, so region_cap is
    // always the inline selector here.
    void seat_req(unsigned char* buf, uint8_t op, uint8_t device, uint8_t nseg)
    {
        struct kos_bus_req req;
        req.proto = KOS_BUS_SPI;
        req.op = op;
        req.device = device;
        req.nseg = nseg;
        req.region_cap = -1;
        req.offset = 0u;
        mem_copy(buf, &req, sizeof(req));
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

    int32_t device_open(struct kos_spi_device* d, struct kos_spi_bus* b, struct kos_spi_device_config const* cfg)
    {
        if (cfg->rsv[0] != 0u or cfg->rsv[1] != 0u or cfg->rsv[2] != 0u)
        {
            return -KOS_EINVAL; // no field of the wire carries them to the service
        }

        unsigned char buf[sizeof(struct kos_bus_req) + sizeof(struct kos_bus_cfg)];
        seat_req(buf, KOS_BUS_OP_CONFIG, cfg->slot, /*nseg=*/0u);

        // addr is I2C's and stays 0: the class carries SPI vocabulary only, so this mapping is a
        // copy and not a cast.
        struct kos_bus_cfg wire;
        mem_zero(&wire, sizeof(wire));
        wire.hz = cfg->hz;
        wire.addr = 0u;
        wire.mode = cfg->mode;
        wire.word_bits = cfg->word_bits;
        wire.cs_policy = cfg->cs_policy;
        wire.cs_index = cfg->cs_index;
        mem_copy(buf + sizeof(struct kos_bus_req), &wire, sizeof(wire));

        int32_t const rc = kos_call(b->ep, buf, sizeof(buf), sizeof(buf), KOS_NEVER);
        size_t off = 0u;
        int32_t const got = reply_payload(buf, rc, &off);
        if (got < 0)
        {
            return got;
        }
        if (static_cast<size_t>(got) < sizeof(uint32_t))
        {
            return -KOS_EIO; // a CONFIG reply without an achieved rate is not an answer
        }
        uint32_t hz = 0u;
        mem_copy(&hz, buf + off, sizeof(hz));
        if (hz == 0u or hz > static_cast<uint32_t>(INT32_MAX))
        {
            return -KOS_EIO; // the far side reported no rate: never echo the request
        }

        d->bus = b;
        d->hz = hz;
        d->prog[0] = 0u; // the folded controller words live in the SERVICE's own handle
        d->prog[1] = 0u;
        d->slot = cfg->slot;
        d->mode = cfg->mode;
        d->word_bits = cfg->word_bits;
        d->cs_policy = cfg->cs_policy;
        d->cs_index = cfg->cs_index;
        d->rsv[0] = 0u;
        d->rsv[1] = 0u;
        d->rsv[2] = 0u;
        return static_cast<int32_t>(hz);
    }

    int32_t transfer(struct kos_spi_device* d, struct kos_bus_seg const* seg, uint8_t nseg, unsigned char* buf,
                     uint32_t len)
    {
        // Checked HERE and not left to the far side: KOS_SPI_XFER_MAX is what the request frame
        // can hold, so an oversized transfer has no message to be refused in.
        int32_t const bad = kos_spi_seg_check(seg, nseg, len);
        if (bad != 0)
        {
            return bad;
        }

        unsigned char msg[KOS_EP_MSG_MAX];
        size_t const framing =
            sizeof(struct kos_bus_req) + static_cast<size_t>(nseg) * sizeof(struct kos_bus_seg);
        seat_req(msg, KOS_BUS_OP_XFER, d->slot, nseg);
        mem_copy(msg + sizeof(struct kos_bus_req), seg,
                 static_cast<size_t>(nseg) * sizeof(struct kos_bus_seg));
        mem_copy(msg + framing, buf, len);

        int32_t const rc = kos_call(d->bus->ep, msg, framing + len, sizeof(msg), KOS_NEVER);
        size_t off = 0u;
        int32_t const got = reply_payload(msg, rc, &off);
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

    int32_t bus_close(struct kos_spi_bus*)
    {
        return 0;
    }

    constexpr struct kos_spi_calls SERVICE = {
        .device_open = device_open,
        .transfer = transfer,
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
    b->calls = &kickos::spi::proxy::SERVICE;
    return 0;
}
