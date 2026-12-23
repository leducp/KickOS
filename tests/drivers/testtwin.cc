// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A packaged driver of one thread that answers every call with the index of its line 0 among its
// device's lines, read from its instance at the call.

#include <kickos/driver/declared/testtwin.h>
#include <kickos/sys/driver_service.h>

#include <stdint.h>

namespace drv = kickos::driver;

namespace
{
    void service(void* arg)
    {
        auto const instance = static_cast<struct kos_driver_instance const*>(arg);
        while (true)
        {
            struct kos_reply_recv_opts opts;
            kos_reply_recv_opts_init(&opts, KOS_SPAWN_DELEGATED_CAP0, 0u, KOS_NEVER);
            opts.info.reply_cap = KOS_CAP_NONE;
            int32_t const n =
                kos_reply_recv(KOS_CAP_NONE, nullptr, kos_call_lens_pack(0u, 0u), &opts);
            if (n < 0)
            {
                drv::trap();
            }
            if (opts.info.reply_cap == KOS_CAP_NONE)
            {
                continue;
            }
            uint32_t const index = instance->lines[0].index;
            int const rc = kos_reply(opts.info.reply_cap, &index, sizeof(index));
            if (rc < 0 and rc != -KOS_ESRCH)
            {
                drv::trap();
            }
        }
    }

    constexpr drv::Descriptor k_desc = KICKOS_DRIVER_DESCRIPTOR;

    static_assert(drv::valid(k_desc), "the testtwin descriptor is not a driver shape");
}

extern "C" int testtwin_start(struct kos_driver_start const* start)
{
    return drv::bring_up(k_desc, start);
}
