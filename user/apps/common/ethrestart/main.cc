// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Watches ethecho through its crashes, each one asked for by the far end of the wire
// (tests/integration/ethecho_peer.py), until it has no restart left.

#include <kickos/kos.h>
#include <kickos/sys.h>

#include <stdint.h>
#include <stdio.h>

int main(int, char**)
{
    int32_t rc = kos_notify_bind(kos_grant_notify("/self/events"));
    struct kos_task_status echo = {};
    while (rc == 0)
    {
        rc = kos_task_status(0, &echo);
        if (rc != 0 or not echo.alive)
        {
            break;
        }
        rc = kos_notify_wait(1u << 0, KOS_NEVER, nullptr);
    }
    if (rc != 0 or echo.deaths != ETHRESTART_LIVES)
    {
        printf("[ethrestart] FAIL: %u deaths, %d\n", static_cast<unsigned>(echo.deaths), static_cast<int>(rc));
        return 1;
    }
    printf("[ethrestart] PASS: %u lives\n", static_cast<unsigned>(echo.deaths));
    return 0;
}
