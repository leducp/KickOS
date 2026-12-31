// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// An SPI bus with no controller behind it, served with nothing but the messages of <kickos/sys/bus.h>: it
// answers each byte with its complement, at half the rate asked, and takes no transaction.

#include <kickos/apps/given.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/bus.h>
#include <kickos/sys/errno.h>

#include <stdint.h>
#include <string.h>

namespace
{
    // Answers the request of `n` bytes in `msg` in place. Returns the reply's length.
    size_t serve(unsigned char* msg, size_t n)
    {
        constexpr size_t FRAMING = sizeof(struct kos_bus_req) + sizeof(struct kos_bus_seg);
        struct kos_bus_rsp rsp = {};
        unsigned char* const data = msg + sizeof(rsp);
        struct kos_bus_req req = {};
        if (n >= sizeof(req))
        {
            memcpy(&req, msg, sizeof(req));
        }
        if (n == sizeof(req) and req.op == KOS_BUS_OP_CONFIG)
        {
            uint32_t const hz = req.hz / 2u;
            memcpy(data, &hz, sizeof(hz));
            rsp.len = sizeof(hz);
        }
        else if (n > FRAMING and req.op == KOS_BUS_OP_XFER and req.nseg == 1u)
        {
            rsp.len = static_cast<uint16_t>(n - FRAMING);
            for (size_t i = 0u; i < rsp.len; i++)
            {
                data[i] = static_cast<unsigned char>(~msg[FRAMING + i]);
            }
        }
        else
        {
            rsp.status = -KOS_EINVAL;
        }
        memcpy(msg, &rsp, sizeof(rsp));
        return sizeof(rsp) + rsp.len;
    }
}

int main(int, char**)
{
    struct kos_reply_recv_opts opts;
    kos_reply_recv_opts_init(&opts, kickos::apps::served("/svc/spi"), 0u, KOS_NEVER);
    unsigned char msg[KOS_EP_MSG_MAX];
    kos_reply_t client = KOS_REPLY_NONE;
    size_t answer = 0u;
    while (true)
    {
        int32_t const n = kos_reply_recv(client, msg, kos_call_lens_pack(answer, sizeof(msg)), &opts);
        client = KOS_REPLY_NONE;
        answer = 0u;
        if (n >= 0 and opts.info.reply_to != KOS_REPLY_NONE)
        {
            answer = serve(msg, static_cast<size_t>(n));
            client = opts.info.reply_to;
        }
    }
}
