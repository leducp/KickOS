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
    if (start->instance->window == KOS_TABLE_NONE)
    {
        return drv::fail(k_desc.tag, "ERROR: the instance holds no register window\n");
    }
    return drv::bring_up(k_desc, start);
}
