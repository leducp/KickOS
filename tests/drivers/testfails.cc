// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A packaged driver whose start fails before its first spawn: it drives a register window, and
// its task holds none.

#include <kickos/driver/declared/testfails.h>
#include <kickos/sys/driver_service.h>
#include <kickos/sys/table.h>

namespace drv = kickos::driver;

namespace
{
    void service(void*)
    {
        kos_exit(0);
    }

    constexpr drv::Descriptor k_desc = KICKOS_DRIVER_DESCRIPTOR;

    static_assert(drv::valid(k_desc), "the testfails descriptor is not a driver shape");
}

extern "C" int testfails_start(struct kos_driver_start const* start)
{
    // The entry thread parks on the core its watcher shares, the declared one or the only one,
    // and resumes only once nothing above its priority is ready there: the watcher has read the
    // attempt before this one and waits again. Any length of park orders it.
    bool pinned = false;
    if (start->instance->task->core_mask != 0u)
    {
        int const rc = kos_thread_affinity(kos_thread_self(), start->instance->task->core_mask);
        if (rc < 0)
        {
            return rc;
        }
        pinned = true;
    }
    kos_sleep_for(kos_ms(1));
    if (pinned)
    {
        (void)kos_thread_affinity(kos_thread_self(), 0u);
    }
    if (start->instance->window == KOS_TABLE_NONE)
    {
        return drv::fail(k_desc.tag, "ERROR: the instance holds no register window\n");
    }
    return drv::bring_up(k_desc, start);
}
