// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Waits out both of the witness's starts on the init's death reports, then ends the system.

#include <kickos/apps/given.h>
#include <kickos/kos.h>
#include <kickos/sys.h>

int main(int, char**)
{
    struct kos_event const events = kickos::apps::event("/self/events");
    struct kos_task_status s = {};
    while (true)
    {
        if (kos_task_status(0, &s) == 0 and not s.alive)
        {
            break;
        }
        uint32_t bits = 0;
        if (kos_event_wait(events, KOS_NEVER, &bits) != 0)
        {
            kos::print("[restartwit] ERROR: the init never reported the witness's death\n");
            kos_thread_exit(4);
        }
    }
    if (s.deaths != 2u)
    {
        kos::print("[restartwit] FAIL the witness did not end twice\n");
        kos_thread_exit(5);
    }
    kos::print("[restartwit] the witness ended twice\n");
    kos_thread_exit(0);
}
