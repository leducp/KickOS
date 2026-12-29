// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The one client of latecon. It runs once an instance serves, which the init restarted for it.

#include <kickos/kos.h>
#include <kickos/sys.h>

int main(int, char**)
{
    struct kos_task_status st = {};
    if (kos_task_status(0, &st) != 0 or st.deaths != 1u)
    {
        kos::print("[drvready] FAIL\n");
        return 1;
    }
    kos::print("[drvready] PASS\n");
    return 0;
}
