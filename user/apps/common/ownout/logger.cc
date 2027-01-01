// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// ownout_logger <the path it serves>: a small log service. It keeps the plain sends of a client that may
// write, answers a drain at once, and gives its text to who asks.

#include <kickos/apps/given.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/rights.h>
#include <kickos/sys/uart.h>

#include "ownout.h"

#include <stdint.h>
#include <string.h>

int main(int, char** argv)
{
    static char text[ownout::TEXT_MAX];
    uint32_t held = 0u;
    struct kos_reply_recv_opts opts;
    kos_reply_recv_opts_init(&opts, kickos::apps::served(argv[1]), 0u, KOS_NEVER);
    char msg[KOS_EP_MSG_MAX];
    while (true)
    {
        int32_t const n = kos_reply_recv(KOS_REPLY_NONE, msg, kos_call_lens_pack(0u, sizeof(msg)), &opts);
        if (n < 0)
        {
            return -n;
        }
        bool const call = opts.info.reply_to != KOS_REPLY_NONE;
        if (not call)
        {
            uint32_t const client = opts.info.badge >> KOS_BADGE_SELECT_BITS;
            uint32_t took = static_cast<uint32_t>(n);
            if (not kos_badge_grants(opts.info.badge, KOS_RIGHT_WRITE) or client == 0u or took > sizeof(text) - held)
            {
                took = 0u;
            }
            memcpy(text + held, msg, took);
            held += took;
        }
        else if (n == 1 and msg[0] == ownout::TEXT)
        {
            (void)kos_reply(opts.info.reply_to, text, held);
        }
        else if (n == 1 and msg[0] == ownout::END)
        {
            (void)kos_reply(opts.info.reply_to, msg, 0u);
            return 0;
        }
        else
        {
            struct kos_uart_rsp rsp = {};
            rsp.status = -KOS_ENOSYS;
            if (n == static_cast<int32_t>(sizeof(struct kos_uart_req)) and msg[0] == KOS_UART_DRAIN)
            {
                rsp.status = 0;
            }
            (void)kos_reply(opts.info.reply_to, &rsp, sizeof(rsp));
        }
    }
}
