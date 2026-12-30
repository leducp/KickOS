// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// twin <path>: a driver two tasks run. It answers each call with the index of its line `irq` among its
// device's lines, and with how many calls it has answered.

#include "twin.h"

#include <kickos/sys/errno.h>

namespace
{
    uint32_t g_answered = 0u;
}

int main(int, char** argv)
{
    kos_cap_t const ep = kos_grant_endpoint(argv[1]);
    while (true)
    {
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, ep, 0u, KOS_NEVER);
        int32_t const n = kos_reply_recv(KOS_REPLY_NONE, nullptr, kos_call_lens_pack(0u, 0u), &opts);
        if (n < 0)
        {
            return -n;
        }
        // A plain send waits for no answer.
        if (opts.info.reply_to == KOS_REPLY_NONE)
        {
            continue;
        }
        driver_witness::TwinAnswer const answer = {kos_grant_irq("irq").index, g_answered + 1u};
        int const rc = kos_reply(opts.info.reply_to, &answer, sizeof(answer));
        if (rc == 0)
        {
            g_answered++;
        }
        else if (rc != -KOS_ESRCH)
        {
            return -rc;
        }
    }
}
