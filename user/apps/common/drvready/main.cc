// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The one client of latecon. It uses the path latecon serves, so the init starts it once an instance is ready.

#include <kickos/kos.h>
#include <kickos/sys.h>

#include "starts.h"

int main(int, char**)
{
    auto const starts = static_cast<drvready::Starts const volatile*>(kos_window_addr(kos_grant_mem("/shm/starts")));
    bool const ready = starts != nullptr and starts->count == 2u and starts->ready == 1u;
    struct kos_task_status st = {};
    if (not ready or kos_task_status(0, &st) != 0 or st.deaths != 1u)
    {
        kos::print("[drvready] FAIL\n");
        return 1;
    }
    kos::print("[drvready] PASS\n");
    return 0;
}
