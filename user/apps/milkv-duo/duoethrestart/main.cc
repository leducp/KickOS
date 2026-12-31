// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Watches the driver of ETH0, port.cc, through its crashes until it has no restart left.

#include <kickos/apps/arm_count.h>
#include <kickos/kos.h>
#include <kickos/sys.h>

#include "lives.h"

#include <stdint.h>

namespace
{
    kickos::apps::ArmCount harness("duoethrestart");
}

int main(int, char**)
{
    struct kickos::apps::Lives volatile const* const lives
        = static_cast<struct kickos::apps::Lives volatile const*>(kos_window_addr(kos_grant_mem("/shm/lives")));
    kos_cap_t const events = kos_grant_notify("/self/events");
    int32_t rc = 0;
    struct kos_task_status port = {};
    while (rc == 0)
    {
        rc = kos_task_status(0, &port);
        if (rc != 0 or not port.alive)
        {
            break;
        }
        rc = kos_notify_wait(events, 1u << 0, KOS_NEVER, nullptr);
    }
    harness.check(rc == 0 and not port.alive, "the driver is watched to its last death");
    harness.check(port.deaths == kickos::apps::LIVES, "it died as often as it may be started");
    harness.check(lives->whole == kickos::apps::LIVES, "and each life had its port back and moved frames");
    harness.check(lives->busy == kickos::apps::LIVES - 1u, "each restart finds the controller still sending");
    int64_t least = INT64_MAX;
    int64_t most = 0;
    for (uint32_t life = 1u; life < kickos::apps::LIVES; life++)
    {
        int64_t const back = lives->back_ns[life];
        if (back < least)
        {
            least = back;
        }
        if (back > most)
        {
            most = back;
        }
    }
    harness.note_rc("from a crash to the next frame, at best, in us", least / 1000);
    harness.note_rc("and at worst", most / 1000);
    harness.check(least > 0 and most < 1000000000, "a frame comes back within a second of each crash");
    return harness.verdict();
}
