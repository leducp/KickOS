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
    struct kos_recv r = {};
    r.until = KOS_NEVER;
    r.ep = kickos::apps::served(argv[1]);
    char msg[KOS_EP_MSG_MAX];
    while (true)
    {
        int const rc = kos_recv(msg, sizeof(msg), &r);
        if (rc != 0)
        {
            return -rc;
        }
        bool const call = r.reply_to != KOS_REPLY_NONE;
        if (not call)
        {
            uint32_t const client = r.badge >> KOS_BADGE_SELECT_BITS;
            uint32_t took = r.len;
            if (not kos_badge_grants(r.badge, KOS_RIGHT_WRITE) or client == 0u or took > sizeof(text) - held)
            {
                took = 0u;
            }
            memcpy(text + held, msg, took);
            held += took;
        }
        else if (r.len == 1u and msg[0] == ownout::TEXT)
        {
            (void)kos_reply(r.reply_to, text, held);
        }
        else if (r.len == 1u and msg[0] == ownout::END)
        {
            (void)kos_reply(r.reply_to, msg, 0u);
            return 0;
        }
        else
        {
            struct kos_uart_rsp rsp = {};
            rsp.status = -KOS_ENOSYS;
            if (r.len == sizeof(struct kos_uart_req) and msg[0] == KOS_UART_DRAIN)
            {
                rsp.status = 0;
            }
            (void)kos_reply(r.reply_to, &rsp, sizeof(rsp));
        }
    }
}
