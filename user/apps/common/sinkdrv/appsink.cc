// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A console over no device: it takes what stdout sends and writes nothing. It counts the bytes of plain
// sends, answers a one-byte call `Q` with the count and any other call with success, and ends when its
// endpoint dies.

#include <kickos/apps/given.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/rights.h>
#include <kickos/sys/uart.h>

#include <stdint.h>

int main(int, char**)
{
    union
    {
        char bytes[KOS_EP_MSG_MAX];
        struct kos_uart_rsp rsp;
        int32_t count;
    } msg;
    struct kos_reply_recv_opts opts;
    kos_reply_recv_opts_init(&opts, kickos::apps::served("/svc/console"), 0u, KOS_NEVER);
    kos_reply_t reply_to = KOS_REPLY_NONE;
    size_t reply_len = 0;
    int32_t total = 0;
    while (true)
    {
        int32_t const n = kos_reply_recv(reply_to, msg.bytes, kos_call_lens_pack(reply_len, sizeof(msg)), &opts);
        reply_to = KOS_REPLY_NONE;
        reply_len = 0;
        if (n < 0)
        {
            return 0;
        }
        bool const writes = kos_badge_grants(opts.info.badge, KOS_RIGHT_WRITE);
        if (opts.info.reply_to == KOS_REPLY_NONE)
        {
            if (writes)
            {
                total = total + n;
            }
            continue;
        }
        reply_to = opts.info.reply_to;
        // The count answers the endpoint's creator alone, whose copy is unbadged.
        if (n == 1 and msg.bytes[0] == 'Q' and opts.info.badge == KOS_BADGE_NONE)
        {
            msg.count = total;
            reply_len = sizeof(msg.count);
            continue;
        }
        msg.rsp = {};
        if (not writes)
        {
            msg.rsp.status = -KOS_EACCES;
        }
        reply_len = sizeof(msg.rsp);
    }
}
