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
    struct kos_recv from = {};
    from.until = KOS_NEVER;
    from.ep = ep;
    while (reports < spishare::CLIENTS)
    {
        struct spishare::Report r = {};
        if (kos_recv(&r, sizeof(r), &from) != 0 or from.len != sizeof(r))
        {
            ok = false;
            break;
        }
        (void)kos_reply(from.reply_to, &r, 0u);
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
