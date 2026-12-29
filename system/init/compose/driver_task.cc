// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A packaged driver's bring-up in its own task, from the task's entry: the driver a declaration
// names, and the drivers a task hosts. Linked into every task's image, never the init's.

#include "driver_stage.h"

#include <kickos/sys/driver_service.h>
#include <kickos/sys/emit.h> // kconsole_write_all
#include <kickos/sys/image.h>
#include <kickos/sys/table.h>
#include <kickos/sys/task_enter.h>

#include <string.h>

// Every task image takes it, a program's included.
KOS_IMAGE_SYSTEM_OBJECT()

namespace driver_stage = kickos::driver_stage;

namespace
{
    struct Table
    {
        kos_table_task const* tasks;
        kos_table_grant const* grants;
        char const* strings;
    };

    Table table()
    {
        auto const header = kickos_table;
        auto const tasks = reinterpret_cast<kos_table_task const*>(header + 1);
        auto const grants = reinterpret_cast<kos_table_grant const*>(tasks + header->task_count);
        return Table{tasks, grants, kos_table_strings(header)};
    }

    // The kernel console until a console is published, then the host's stdout.
    void hosted_say(char const* s)
    {
        kickos::kconsole_write_all(s, strlen(s));
    }

    int hosted_fail(char const* name, char const* what, char const* msg)
    {
        hosted_say("[");
        hosted_say(name);
        hosted_say("] ERROR: ");
        hosted_say(what);
        hosted_say(msg);
        return -1;
    }

    // A zero-length send, which only a receive takes, bounded past the readiness wait.
    int32_t probe(kos_cap_t ep)
    {
        return kos_send(ep, "", 0,
                        kos::after(kickos::driver::KOS_DRV_SEND_WAIT
                                   + kickos::driver::KOS_DRV_READY_WAIT));
    }

    // The endpoint of `kind` of the driver record `index` names among what the init passed task `t`.
    kos_cap_t endpoint_of(Table const& tb, kos_table_task const& t, uint16_t index, uint8_t kind)
    {
        for (uint16_t j = 0; j < t.grant_count; j++)
        {
            kos_table_grant const& e = tb.grants[t.first_grant + j];
            if (e.kind == kind and e.target == index)
            {
                return static_cast<kos_cap_t>(e.cap_slot);
            }
        }
        return KOS_CAP_NONE;
    }

    // The signal of each watcher of hosted driver `h`, all of them its host `t`, off the host's own
    // /init/events.
    int stage_watchers(Table const& tb, kos_table_task const& t, kos_table_task const& h,
                       driver_stage::Stage* st)
    {
        kos_cap_t events = KOS_CAP_NONE;
        for (uint16_t j = 0; j < t.grant_count; j++)
        {
            if (tb.grants[t.first_grant + j].kind == KOS_GRANT_NOTIFICATION)
            {
                events = static_cast<kos_cap_t>(tb.grants[t.first_grant + j].cap_slot);
            }
        }
        for (uint16_t j = 0; j < h.grant_count; j++)
        {
            kos_table_grant const& g = tb.grants[h.first_grant + j];
            if (g.kind != KOS_GRANT_WATCHER)
            {
                continue;
            }
            int const rc = driver_stage::take_watcher(g, events, st);
            if (rc != 0)
            {
                return rc;
            }
        }
        return 0;
    }
}

extern "C" void kickos_driver_task(kos_table_task const* t, uintptr_t block)
{
    kos_driver_start start = {};
    start.instance = t->entry.driver;
    start.block = reinterpret_cast<void*>(block);
    (void)start.instance->start(&start);
    kos_exit(1);
}

extern "C" void kickos_driver_hosted(kos_task_args const* args)
{
    uint16_t const host = static_cast<uint16_t>(args->decl);
    Table const tb = table();
    for (uint16_t i = 0; i < kickos_table->task_count; i++)
    {
        kos_table_task const& h = tb.tasks[i];
        if ((h.flags & KOS_TABLE_TASK_HOSTED) == 0u or h.host != host)
        {
            continue;
        }
        // Its lines are claimed on the host's core, which admission makes the driver's.
        driver_stage::Stage st;
        driver_stage::clear(&st);
        kos_cap_t const ep = endpoint_of(tb, tb.tasks[host], i, KOS_GRANT_ENDPOINT_HOSTED);
        kos_cap_t const hold = endpoint_of(tb, tb.tasks[host], i, KOS_GRANT_HOLD_HOSTED);
        int rc = stage_watchers(tb, tb.tasks[host], h, &st);
        if (rc == 0)
        {
            rc = driver_stage::stage(tb.grants + h.first_grant, h.grant_count, ep, hold, false, &st);
        }
        if (rc != 0)
        {
            rc = hosted_fail(&tb.strings[h.name], st.step, " failed\n");
        }
        if (rc == 0)
        {
            kos_driver_start start = {};
            start.instance = h.entry.driver;
            // The host's shared block is the ring block of the one driver it runs that has one.
            if (h.block != 0u)
            {
                start.block = reinterpret_cast<void*>(args->block);
            }
            start.hosted = st.at;
            start.windows = st.windows;
            start.window_count = st.window_count;
            rc = start.instance->start(&start);
        }
        if (rc == 0 and probe(st.ep) < 0)
        {
            rc = hosted_fail(&tb.strings[h.name], "its endpoint", " never took the readiness probe\n");
        }
        driver_stage::unstage(st);
        (void)kos_handle_close(ep);
        if (hold != KOS_CAP_NONE)
        {
            (void)kos_handle_close(hold);
        }
        if (rc != 0)
        {
            kos_exit(1);
        }
    }
}
