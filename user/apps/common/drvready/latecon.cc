// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A packaged console driver of two threads over host fd 1. The interrupt thread of its first instance never
// sets the readiness latch the service thread waits on. The next one sets it long after that wait began.

#include <kickos/driver/declared/latecon.h>

#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/driver_service.h>

#include "../testcon/testcon.h"

#include <stddef.h>
#include <stdint.h>

namespace drv = kickos::driver;

namespace
{
    constexpr std::chrono::milliseconds LATE{50};

    struct Block
    {
        drv::Latch ready;
        uint32_t starts; // over every instance: the init reserves the block once
    };

    int block_init(void* raw, struct kos_driver_instance const*)
    {
        Block* const block = static_cast<Block*>(raw);
        block->ready.store(0u);
        block->starts = block->starts + 1u;
        return 0;
    }

    void irq(void* raw)
    {
        Block* const block = static_cast<Block*>(raw);
        char const refused[] = "[latecon] a raw kernel write past the publish (must NOT reach the wire)\n";
        (void)KICKOS_KCONSOLE_MEASURED(ANSWER, refused, sizeof(refused) - 1u);
        (void)kos_notify_bind(KOS_SPAWN_DELEGATED_CAP0);
        if (block->starts == 1u)
        {
            testcon::say("[latecon] ready never set\n");
            (void)kos::notify_wait(1u);
            testcon::say("[latecon] ran past the end of its task\n");
        }
        kos::sleep_for(LATE);
        if (drv::ready_publish(&block->ready) == 1)
        {
            testcon::say("[latecon] ready woke its parked receiver\n");
        }
        while (true)
        {
            (void)kos::notify_wait(1u);
        }
    }

    void service(void* raw)
    {
        (void)drv::service_publish(&static_cast<Block*>(raw)->ready);
        (void)testcon::serve(KOS_SPAWN_DELEGATED_CAP0, UINT32_MAX);
        drv::trap();
    }

    constexpr drv::Descriptor k_desc = KICKOS_DRIVER_DESCRIPTOR;
}

extern "C" int latecon_start(struct kos_driver_start const* start)
{
    return drv::bring_up<k_desc>(start);
}
