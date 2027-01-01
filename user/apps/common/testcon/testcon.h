// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A sim console over host fd 1, for the tests whose console ends or never comes up.

#ifndef KICKOS_USER_APPS_COMMON_TESTCON_TESTCON_H
#define KICKOS_USER_APPS_COMMON_TESTCON_TESTCON_H

#include <kickos/arch/host.h>
#include <kickos/sys.h>
#include <kickos/sys/uart.h>

#include <stddef.h>
#include <stdint.h>

namespace testcon
{
    template <size_t N>
    void say(char const (&line)[N])
    {
        kickos_host_write(line, N - 1u);
    }

    // Writes what plain sends bring until `lines` lines went, and answers every call with success. Returns 0,
    // or the receive's refusal.
    inline int32_t serve(kos_cap_t endpoint, uint32_t lines)
    {
        struct kos_recv r = {};
        r.until = KOS_NEVER;
        r.ep = endpoint;
        char msg[KOS_EP_MSG_MAX];
        uint32_t done = 0u;
        while (done < lines)
        {
            int const rc = kos_recv(msg, sizeof(msg), &r);
            if (rc != 0)
            {
                return rc;
            }
            if (r.reply_to != KOS_REPLY_NONE)
            {
                struct kos_uart_rsp const taken = {};
                (void)kos_reply(r.reply_to, &taken, sizeof(taken));
                continue;
            }
            kickos_host_write(msg, r.len);
            for (uint32_t i = 0; i < r.len; i++)
            {
                if (msg[i] == '\n')
                {
                    done++;
                }
            }
        }
        return 0;
    }
}

#endif
