// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A packaged driver's share of the walk: its ring block,
// its create, and the console it may hold.

#ifndef KICKOS_SYSTEM_INIT_COMPOSE_DRIVER_PATH_H
#define KICKOS_SYSTEM_INIT_COMPOSE_DRIVER_PATH_H

#include "walk.h"

#include <kickos/sys.h>

#include <stdint.h>

namespace kickos::init::driver_path
{
    // The memory type a packaged driver task's ring block takes.
    inline uint32_t block_flags(kos_table_task const& t)
    {
        if ((t.flags & KOS_TABLE_TASK_BLOCK_UNCACHED) != 0u)
        {
            return KOS_MEM_NOCACHE;
        }
        return 0u;
    }

    // At boot, in the order of the reservations: reserves and self-grants packaged driver task
    // `task`'s ring block (1.1), which its record keeps for every start.
    void reserve(Walk& walk, uint16_t task);

    // Creates packaged driver task `task` as any program's, with its ring block, its windows and, at
    // the places its table entry states, its endpoint and the notification, doorbell and lines this
    // start makes and claims. The console is handed over ahead of the create of the driver that
    // takes it, and is the kernel's again where the start fails. Writes the task to *out and the
    // last kernel call to *step, and answers 0 or its refusal.
    int start(Walk& walk, uint16_t task, char const** step, kos_task_t* out);

    // The end of a console driver's start, which answered `started`: the init's WAIT on its endpoint
    // goes, then, for one that started, a wait on its watch, armed through `badged`, until the task
    // `handle` reads ready or dead. An ended task is waited to its death, so its failed start is
    // reported once the kernel has its console back: -KOS_ECONNREFUSED. Answers `started` at once
    // for any other task.
    int handover(Walk& walk, uint16_t task, int started, kos_task_t handle, kos_cap_t badged);

    // Into the create of task `task`: the endpoint of each driver it runs, at the place its table
    // states, and the ring block of the one among them that has one as the task's shared block,
    // which admission refuses on a build that translates.
    void host(Walk& walk, uint16_t task, kos_cap_grant* caps, kos_task_params* p);

    // Whether `task` takes the console, whose endpoint the end of its handover narrows (2.1)
    // rather than the boot.
    bool narrows_at_handover(Walk const& walk, uint16_t task);

    // Before the system ends, where a console driver holds stdout: kos_console_flush, bounded by
    // KOS_DRV_SEND_WAIT (1.5).
    void drain(Walk const& walk);
}

#endif
