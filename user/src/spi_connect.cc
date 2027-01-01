// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The connect of <kickos/driver/spi.h> and the calls of a bus another task serves, as messages of
// <kickos/sys/bus.h> to its endpoint, the `ep` of the bus, or in a transaction to its `hold`. The connect and
// the close send nothing.
//
// A new call on the class is a new op here and a new op in the service, together or not at all.
//
// An answer overwrites the request in its buffer.

#include <kickos/driver/spi_calls.h>

#include <kickos/sys.h>
#include <kickos/sys/bus.h>   // the messages
#include <kickos/sys/bytes.h> // mem_copy
#include <kickos/sys/errno.h>
#include <kickos/sys/request.h>

#include <stdint.h>
#include <stddef.h>

namespace kickos::spi::proxy
{
namespace
{
    // kos_spi_device.prog: the rate the device was opened with, which each request carries.
    constexpr unsigned PROG_HZ = 0u;

    struct kos_bus_req request(uint8_t op, struct kos_spi_device const* d)
    {
        struct kos_bus_req req;
        req.proto = KOS_BUS_SPI;
        req.op = op;
        req.device = d->cs;
        req.nseg = 0u;
        req.hz = d->prog[PROG_HZ];
        req.addr = 0u;
        req.mode = d->mode;
        req.word_bits = d->word_bits;
        return req;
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

    // Puts `until` in the message at `at`, and returns where it ends.
    size_t put_deadline(unsigned char* msg, size_t at, kos_monotonic_t until)
    {
        mem_copy(msg + at, &until, sizeof(until));
        return at + sizeof(until);
    }

    // A request that carries no data, to be answered by `until`, which a BEGIN carries too.
    int32_t ask(kos_cap_t ep, struct kos_bus_req const& req, kos_monotonic_t until)
    {
        unsigned char msg[sizeof(req) + sizeof(until)];
        mem_copy(msg, &req, sizeof(req));
        size_t len = sizeof(req);
        if (req.op == KOS_BUS_OP_BEGIN)
        {
            len = put_deadline(msg, len, until);
        }
        return kos_request_call(ep, msg, len, sizeof(msg), until, nullptr);
    }

    int32_t cs_find(struct kos_spi_bus const* b, char const* name, uint8_t* cs)
    {
        unsigned char msg[KOS_EP_MSG_MAX];
        struct kos_bus_req req = {};
        req.proto = KOS_BUS_SPI;
        req.op = KOS_BUS_OP_CS_FIND;
        mem_copy(msg, &req, sizeof(req));
        size_t len = sizeof(req);
        do
        {
            if (len == sizeof(msg))
            {
                return -KOS_ENOENT; // no message holds a name that long, and no board file has one
            }
            msg[len] = static_cast<unsigned char>(*name);
            len++;
            name++;
        } while (msg[len - 1u] != 0u);
        int32_t const rc = kos_request_call(b->ep, msg, len, sizeof(msg), KOS_NEVER, nullptr);
        if (rc < 0)
        {
            return rc;
        }
        if (rc > UINT8_MAX)
        {
            return -KOS_EIO;
        }
        *cs = static_cast<uint8_t>(rc);
        return 0;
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

        int32_t const hz = ask(b->ep, request(KOS_BUS_OP_CONFIG, &made), KOS_NEVER);
        if (hz < 0)
        {
            return hz;
        }
        if (hz == 0)
        {
            return -KOS_EIO; // the far side reported no rate: never echo the request
        }
        made.hz = static_cast<uint32_t>(hz);
        *d = made;
        return hz;
    }

    int32_t transfer(struct kos_spi_device* d, unsigned char const* tx, unsigned char* rx, uint32_t len,
                     kos_monotonic_t until)
    {
        unsigned char msg[KOS_EP_MSG_MAX];
        struct kos_bus_req const req = request(KOS_BUS_OP_XFER, d);
        mem_copy(msg, &req, sizeof(req));
        size_t const framing = put_deadline(msg, sizeof(req), until);
        if (tx != nullptr)
        {
            mem_copy(msg + framing, tx, len);
        }
        else
        {
            mem_zero(msg + framing, len);
        }

        kos_cap_t ep = d->bus->ep;
        if (d->bus->held != nullptr)
        {
            // A service that died and was started again does not receive here for this client's transaction. The
            // call outlasts `until`, so that it is the service that ends the transaction there, for both sides.
            ep = d->bus->hold;
            until = d->bus->held_until;
        }
        size_t data = 0u;
        int32_t const rc = kos_request_call(ep, msg, framing + len, sizeof(msg), until, &data);
        if (rc < 0 and d->bus->held != nullptr)
        {
            return held_answer(d->bus, rc);
        }
        if (rc < 0)
        {
            return rc;
        }
        if (static_cast<uint32_t>(rc) != len or data != len)
        {
            // Full duplex: a transfer that clocked returns exactly as many bytes as it sent, so
            // anything else is a truncated transaction the caller cannot resume.
            return -KOS_EIO;
        }
        if (rx != nullptr)
        {
            mem_copy(rx, msg + KOS_ANSWER_DATA, len);
        }
        return 0;
    }

    int32_t begin(struct kos_spi_device* d, kos_monotonic_t until)
    {
        if (d->bus->hold == KOS_CAP_NONE)
        {
            return -KOS_ENOTSUP;
        }
        return ask(d->bus->ep, request(KOS_BUS_OP_BEGIN, d), until);
    }

    int32_t end(struct kos_spi_device* d, kos_monotonic_t until)
    {
        return held_answer(d->bus, ask(d->bus->hold, request(KOS_BUS_OP_END, d), until));
    }

    int32_t bus_close(struct kos_spi_bus*)
    {
        return 0;
    }

    constexpr struct kos_spi_calls SERVICE = {
        .served = true,
        .device_open = device_open,
        .cs_find = cs_find,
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
    int const found = kos_find_endpoint(path, &b->ep);
    if (found != 0)
    {
        return found;
    }
    if (kos_find_hold(path, &b->hold) != 0)
    {
        b->hold = KOS_CAP_NONE;
    }
    b->calls = &kickos::spi::proxy::SERVICE;
    return 0;
}
