// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Watches ethecho through its crashes, each one asked for by the far end of the wire
// (tests/integration/ethecho_peer.py), until it has no restart left.

#include <kickos/apps/given.h>
#include <kickos/kos.h>
#include <kickos/sys.h>

#include <stdint.h>
#include <stdio.h>

int main(int, char**)
{
    struct kos_event const events = kickos::apps::event("/self/events");
    int32_t rc = 0;
    struct kos_task_status echo = {};
    while (rc == 0)
    {
        rc = kos_task_status(0, &echo);
        if (rc != 0 or not echo.alive)
        {
            break;
        }
        rc = kos_event_wait(events, KOS_NEVER, nullptr);
    }
    if (rc != 0 or echo.deaths != ETHRESTART_LIVES)
    {
        printf("[ethrestart] FAIL: %u deaths, %d\n", static_cast<unsigned>(echo.deaths), static_cast<int>(rc));
        return 1;
    }
    printf("[ethrestart] PASS: %u lives\n", static_cast<unsigned>(echo.deaths));
    return 0;
}
