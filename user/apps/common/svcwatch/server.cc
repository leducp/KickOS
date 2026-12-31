// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A server a program writes. It answers each request at once with how many events it has told, then, for a
// request that asks for one, tells its watchers a while later.

#include <kickos/apps/given.h>
#include <kickos/kos.h>
#include <kickos/sys.h>

#include <stdint.h>

int main(int, char**)
{
    kos_cap_t const ep = kickos::apps::served("/svc/note");
    struct kos_reply_recv_opts opts;
    kos_reply_recv_opts_init(&opts, ep, 0u, KOS_NEVER);
    uint32_t told = 0u;
    while (true)
    {
        uint32_t msg = 0u;
        opts.info.reply_to = KOS_REPLY_NONE;
        int32_t const n = kos_reply_recv(KOS_REPLY_NONE, &msg, kos_call_lens_pack(0u, sizeof(msg)), &opts);
        if (n < 0 or opts.info.reply_to == KOS_REPLY_NONE)
        {
            continue;
        }
        uint32_t const asked = msg;
        msg = told;
        (void)kos_reply(opts.info.reply_to, &msg, sizeof(msg));
        if (asked == 0u)
        {
            continue;
        }
        kos::sleep_for(std::chrono::milliseconds{20});
        told++;
        kos_cap_t watcher = KOS_CAP_NONE;
        for (uint32_t i = 0; kos_find_watcher(i, &watcher, nullptr) == 0; i++)
        {
            (void)kos_notify(watcher);
        }
    }
}
