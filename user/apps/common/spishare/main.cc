// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Several tasks sharing the device of one served SPI bus, beside a bus a task drives itself: main collects
// what each read. TODO.md holds the scenario.

#include "spishare.h"

#include <kickos/apps/given.h>
#include <kickos/kos.h>
#include <kickos/libc/fmt.h>

#include <stdlib.h>

int main(int, char**)
{
    kos_cap_t const ep = kickos::apps::served("/svc/verdict");
    uint32_t reports = 0u;
    bool ok = true;
    while (reports < spishare::CLIENTS)
    {
        struct spishare::Report r = {};
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, ep, 0u, KOS_NEVER);
        long const n = kos_reply_recv(KOS_REPLY_NONE, &r, kos_call_lens_pack(0u, sizeof(r)), &opts);
        if (n != static_cast<long>(sizeof(r)))
        {
            ok = false;
            break;
        }
        (void)kos_reply(opts.info.reply_to, &r, 0u);
        reports++;
        ok = ok and r.rc == 0 and r.bad == 0u and r.good != 0u;
        char m[96];
        ksnprintf(m, sizeof(m), "[spishare] client: %u good, %u bad, %u waited, rc %d\n",
                  static_cast<unsigned>(r.good), static_cast<unsigned>(r.bad), static_cast<unsigned>(r.waited),
                  static_cast<int>(r.rc));
        kos::print(m);
    }
    if (not ok)
    {
        kos::print("[spishare] FAIL\n");
        exit(1);
    }
    kos::print("[spishare] PASS\n");
    return 0;
}
