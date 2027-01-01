// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The one client of latecon, above it in the composition. On one core its first line goes to the kernel console, which is
// not handed over yet. Its first send waits for latecon's second instance.

#include <kickos/apps/given.h>
#include <kickos/kos.h>
#include <kickos/sys.h>

#include "starts.h"

int main(int, char**)
{
    auto const starts = kickos::apps::memory<drvready::Starts const volatile>("/shm/starts");
    kos::print("[drvready] early\n");
    char const waited[] = "[drvready] waited\n";
    int32_t const sent = kos_send(kickos::apps::endpoint("/svc/console"), waited, sizeof(waited) - 1u, KOS_NEVER);
    bool const ready = starts != nullptr and starts->count == 2u and starts->ready == 1u;
    struct kos_task_status st = {};
    if (sent != static_cast<int32_t>(sizeof(waited) - 1u) or not ready or kos_task_status(0, &st) != 0 or st.deaths != 1u)
    {
        kos::print("[drvready] FAIL\n");
        return 1;
    }
    kos::print("[drvready] PASS\n");
    return 0;
}
