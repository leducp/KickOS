// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A sim console over host fd 1, for the tests whose console ends or never comes up.

#ifndef KICKOS_USER_APPS_COMMON_TESTCON_TESTCON_H
#define KICKOS_USER_APPS_COMMON_TESTCON_TESTCON_H

#include <kickos/sys.h>
#include <kickos/sys/uart.h>

#include <stddef.h>
#include <stdint.h>

// The host's, declared rather than included.
extern "C" long write(int, void const*, unsigned long);
extern "C" int* __errno_location(void);

namespace testcon
{
    constexpr int HOST_EINTR = 4;

    // fd 1 is a pipe under a harness, and a scheduling signal (no SA_RESTART) can interrupt the write.
    inline void wire(char const* bytes, size_t n)
    {
        size_t done = 0u;
        while (done < n)
        {
            long const put = write(1, bytes + done, n - done);
            if (put > 0)
            {
                done += static_cast<size_t>(put);
            }
            else if (put == 0 or *__errno_location() != HOST_EINTR)
            {
                return;
            }
        }
    }

    template <size_t N>
    void say(char const (&line)[N])
    {
        wire(line, N - 1u);
    }

    // Writes what plain sends bring until `lines` lines went, and answers every call with success. Returns 0,
    // or the receive's refusal.
    inline int32_t serve(kos_cap_t endpoint, uint32_t lines)
    {
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, endpoint, 0u, KOS_NEVER);
        char msg[KOS_EP_MSG_MAX];
        uint32_t done = 0u;
        while (done < lines)
        {
            int32_t const n = kos_reply_recv(KOS_REPLY_NONE, msg, kos_call_lens_pack(0u, sizeof(msg)), &opts);
            if (n < 0)
            {
                return n;
            }
            if (opts.info.reply_to != KOS_REPLY_NONE)
            {
                struct kos_uart_rsp const taken = {};
                (void)kos_reply(opts.info.reply_to, &taken, sizeof(taken));
                continue;
            }
            wire(msg, static_cast<size_t>(n));
            for (int32_t i = 0; i < n; i++)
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
