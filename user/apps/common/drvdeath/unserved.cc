// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The client of a console driver that ends before its first receive, with no restart: it runs on the console the
// kernel has back. Its print reaches the wire, and its own send to the path is refused.

#include <kickos/apps/given.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

int main(int, char**)
{
    // The death came before this task's start, and its event waits.
    int const told = kos_event_wait(kickos::apps::event("console"), KOS_NEVER, nullptr);
    struct kos_task_status st = {};
    if (told != 0 or kos_task_status(0, &st) != 0 or st.alive or st.deaths != 1u)
    {
        return 2;
    }
    if (kos_send(kickos::apps::endpoint("/svc/console"), "x", 1, KOS_NEVER) != -KOS_ECONNREFUSED)
    {
        return 1;
    }
    kos::print("[drvdeath] a print with no driver\n");
    return 0;
}
