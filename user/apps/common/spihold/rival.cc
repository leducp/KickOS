// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Another client of the bus, above main, which does what main tells it to.

#include "spihold.h"

#include <kickos/sys/bytes.h>

namespace
{
    int32_t take_the_bus(struct kos_spi_device* device)
    {
        int32_t rc = kos_spi_begin(device, spihold::in_ms(900));
        if (rc != 0)
        {
            return rc;
        }
        rc = spihold::transfer(device);
        int32_t const ended = kos_spi_end(device);
        if (rc < 0)
        {
            return rc;
        }
        return ended;
    }

    int32_t keep_the_bus(struct kos_spi_device* device)
    {
        int32_t const rc = kos_spi_begin(device, spihold::in_ms(900));
        if (rc != 0)
        {
            return rc;
        }
        int32_t const first = spihold::transfer(device);
        kos_sleep_for(kos_ms(spihold::KEEP_MS));
        int32_t const second = spihold::transfer(device);
        int32_t const ended = kos_spi_end(device);
        if (first <= 0 or second != 2 * first)
        {
            return -KOS_EIO;
        }
        return ended;
    }

    // The request the class sends inside a transaction, sent with none open.
    int32_t intrude(struct kos_spi_bus const* bus)
    {
        unsigned char msg[sizeof(struct kos_bus_req) + sizeof(struct kos_bus_seg) + 1u] = {};
        kos_monotonic_t const until = spihold::in_ms(100);
        struct kos_bus_req req = {};
        req.proto = KOS_BUS_SPI;
        req.op = KOS_BUS_OP_XFER;
        req.device = KOS_SPI_CS_NONE;
        req.nseg = 1u;
        req.hz = 1000000u;
        req.until_lo = static_cast<uint32_t>(until.ns);
        req.until_hi = static_cast<uint32_t>(static_cast<uint64_t>(until.ns) >> 32);
        struct kos_bus_seg const seg = {1u, 0u, 0u};
        mem_copy(msg, &req, sizeof(req));
        mem_copy(msg + sizeof(req), &seg, sizeof(seg));
        int32_t const rc = kos_call(bus->hold, msg, sizeof(msg), sizeof(msg), until);
        if (rc < 0)
        {
            return rc;
        }
        struct kos_bus_rsp rsp;
        mem_copy(&rsp, msg, sizeof(rsp));
        return rsp.status;
    }
}

int main(int, char**)
{
    struct kos_spi_bus bus = {};
    struct kos_spi_device device = {};
    (void)spihold::open(&bus, &device, spihold::RIVAL_HZ);
    struct spihold::Outcome last = {};
    while (true)
    {
        uint32_t order = 0u;
        kos_cap_t reply = KOS_CAP_NONE;
        if (spihold::take("/svc/rival", &order, &reply) < 0)
        {
            return 1;
        }
        if (reply != KOS_CAP_NONE)
        {
            (void)kos_reply(reply, &last, sizeof(last));
            continue;
        }
        if (order == spihold::TAKE)
        {
            last.rc = take_the_bus(&device);
        }
        if (order == spihold::KEEP)
        {
            last.rc = keep_the_bus(&device);
        }
        if (order == spihold::ALONE)
        {
            last.rc = spihold::transfer(&device, 0u, 900);
        }
        if (order == spihold::INTRUDE)
        {
            last.rc = intrude(&bus);
        }
        last.at = kos_monotonic_now().ns;
    }
}
