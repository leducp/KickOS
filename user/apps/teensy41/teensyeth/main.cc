// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Watches the driver of the ENET, port.cc, until it has no restart left, and gives the verdict of both.

#include <kickos/apps/given.h>
#include <kickos/apps/arm_count.h>
#include <kickos/kos.h>
#include <kickos/sys.h>

#include "lives.h"

#include <stdint.h>

namespace
{
    kickos::apps::ArmCount harness("teensyeth");
}

int main(int, char**)
{
    struct kickos::apps::Lives volatile const* const lives
        = kickos::apps::memory<struct kickos::apps::Lives volatile const>("/shm/lives");
    struct kos_event const events = kickos::apps::event("/self/events");
    int32_t rc = 0;
    struct kos_task_status port = {};
    while (rc == 0)
    {
        rc = kos_task_status(0, &port);
        if (rc != 0 or not port.alive)
        {
            break;
        }
        rc = kos_event_wait(events, KOS_NEVER, nullptr);
    }
    harness.add(lives->arms, lives->failures);
    harness.check(rc == 0 and not port.alive and port.deaths == kickos::apps::LIVES,
                  "the driver died as often as it may be started");
    harness.check(lives->whole == kickos::apps::LIVES, "and each life had its port back and moved frames");
    harness.note_rc("lives that found the controller still sending", lives->busy);
    harness.check(lives->busy != 0u, "a restart opens the port under a controller that sends");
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
    harness.note_rc("from a death to the next frame, at best, in us", least / 1000);
    harness.note_rc("and at worst", most / 1000);
    harness.check(least > 0 and most < 1000000000, "a frame comes back within a second of each death");
    return harness.verdict();
}
