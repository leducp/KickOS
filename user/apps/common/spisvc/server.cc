// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// An SPI bus with no controller behind it, served with nothing but the messages of <kickos/sys/bus.h>: it
// answers each byte with its complement, at half the rate asked, and takes no transaction.

#include <kickos/sys.h>
#include <kickos/sys/bus.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/request.h>
#include <kickos/sys/server.h>

#include <stdint.h>
#include <string.h>

namespace
{
    // Answers the request of `n` bytes in `msg` in place. Returns the answer's length.
    size_t serve(unsigned char* msg, size_t n)
    {
        constexpr size_t FRAMING = sizeof(struct kos_bus_req) + sizeof(kos_monotonic_t);
        struct kos_bus_req req = {};
        if (n >= sizeof(req))
        {
            memcpy(&req, msg, sizeof(req));
        }
        if (n == sizeof(req) and req.op == KOS_BUS_OP_CONFIG)
        {
            return kos_answer_put(msg, static_cast<int32_t>(req.hz / 2u), 0u);
        }
        if (n > FRAMING and req.op == KOS_BUS_OP_XFER)
        {
            size_t const len = n - FRAMING;
            for (size_t i = 0u; i < len; i++)
            {
                msg[KOS_ANSWER_DATA + i] = static_cast<unsigned char>(~msg[FRAMING + i]);
            }
            return kos_answer_put(msg, static_cast<int32_t>(len), len);
        }
        return kos_answer_put(msg, -KOS_EINVAL, 0u);
    }
}

int main(int, char**)
{
    struct kos_server s;
    kos_server_open(&s, "/svc/spi");
    unsigned char msg[KOS_EP_MSG_MAX];
    while (true)
    {
        kos_server_next(&s, msg, sizeof(msg));
        if (s.client != KOS_REPLY_NONE)
        {
            s.answer = serve(msg, s.in.len);
        }
    }
}
