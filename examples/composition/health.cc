// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The health checker, the same on every board. The composition lists what it `watches`: the init
// raises the event of a task each time that task dies, after applying its restart counter.
// "/self/events" is all of them at once, bit i for the i-th of the list, whose state
// kos_task_status answers. It maps /shm/history
// read-only, so a death is logged with the last reading the sensor wrote. What to do about a
// death is this task's decision: this one reports it.

#include <kickos/sys.h>

#include "sample.h"

#include <stdint.h>
#include <stdio.h>

int main(int, char**)
{
    struct kos_event deaths;
    struct kos_window shared;
    if (kos_find_event("/self/events", &deaths) != 0 or kos_find_memory("/shm/history", &shared) != 0
        or shared.size < sizeof(history))
    {
        return 0;
    }
    auto const hist = static_cast<history const*>(shared.address);

    uint32_t bits = 0;
    while (kos_event_wait(deaths, KOS_NEVER, &bits) == 0)
    {
        uint32_t last = 0;
        bool const have_last = history_latest(hist, &last);
        for (uint32_t i = 0; i < 32; i++)
        {
            struct kos_task_status st;
            if ((bits & (1u << i)) == 0 or kos_task_status(i, &st) != 0)
            {
                continue;
            }
            if (have_last)
            {
                printf("health: %s died, last reading %lu\n", st.name,
                       static_cast<unsigned long>(last));
            }
            if (st.alive)
            {
                printf("health: %s restarted (%u deaths, %u restarts left)\n", st.name,
                       static_cast<unsigned>(st.deaths), static_cast<unsigned>(st.restarts_left));
            }
            else
            {
                printf("health: %s is down for good, running degraded\n", st.name);
            }
        }
    }
}
