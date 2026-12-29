// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include "driver_path.h"
#include "driver_stage.h"

#include <kickos/sys/driver_service.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/image.h>

KOS_IMAGE_INIT_OBJECT()

namespace kickos::init::driver_path
{
    void reserve(Walk& walk, uint16_t task)
    {
        kos_table_task const& t = walk.task(task);
        if (t.block == 0u)
        {
            return;
        }
        TaskRecord& r = walk.record(task);
        r.block = walk.reserve(t.block, "kos_ram_alloc of the ring block", task);
        walk.check(kos_mem_self_grant(r.block, t.block, block_flags(t)), "kos_mem_self_grant of the ring block",
                   task);
    }

    int start(Walk& walk, uint16_t task, char const** step, kos_task_t* out)
    {
        kos_table_task const& t = walk.task(task);
        TaskRecord& r = walk.record(task);
        kos_table_grant const* const grants = &walk.grant(task, 0);
        bool const console = narrows_at_handover(walk, task);

        driver_stage::Stage st;
        driver_stage::clear(&st);
        int rc = 0;
        for (uint16_t k = 0; k < t.grant_count and rc == 0; k++)
        {
            if (grants[k].kind == KOS_GRANT_WATCHER)
            {
                rc = driver_stage::take_watcher(grants[k], walk.record(grants[k].target).notify, &st);
            }
        }
        if (rc == 0)
        {
            rc = driver_stage::stage(grants, t.grant_count, r.endpoint, r.hold, console, &st);
        }
        // Past every claim but one of the console's own line: a driver whose other lines are held is
        // refused with the console still the kernel's.
        if (rc == 0 and console)
        {
            st.step = "kos_console_publish";
            rc = kos_console_publish(r.endpoint);
            if (rc == 0 and st.held != nullptr)
            {
                rc = driver_stage::take_line(*st.held, st.held_bit, &st);
                if (rc != 0)
                {
                    walk.check(kos_console_publish(KOS_CAP_NONE), "kos_console_publish", task);
                }
            }
        }
        if (rc == 0)
        {
            kos_cap_grant caps[KICKOS_MAX_SPAWN_GRANTS] = {};
            uint8_t count = 0;
            for (uint16_t k = 0; k < t.grant_count; k++)
            {
                kos_table_grant const& g = grants[k];
                if (g.cap_slot == KOS_TABLE_NONE)
                {
                    continue;
                }
                uint16_t const at = static_cast<uint16_t>(g.cap_slot - KOS_SPAWN_DELEGATED_CAP0);
                caps[at].source_cap = st.at[at];
                caps[at].rights_mask = KOS_CAP_WAIT | KOS_CAP_SIGNAL | KOS_CAP_TRANSFER;
                if (g.kind == KOS_GRANT_ENDPOINT_SERVE or g.kind == KOS_GRANT_HOLD_SERVE)
                {
                    caps[at].rights_mask = KOS_CAP_WAIT | KOS_CAP_TRANSFER;
                }
                else if (g.kind == KOS_GRANT_NOTIFICATION and g.badge != 0u)
                {
                    caps[at].rights_mask = KOS_CAP_SIGNAL | KOS_CAP_TRANSFER;
                }
                else if (g.kind == KOS_GRANT_WATCHER)
                {
                    caps[at].rights_mask = KOS_CAP_SIGNAL;
                }
                count++;
            }
            kos_task_params p = walk.params(task);
            p.block = r.block;
            p.size = t.block;
            p.flags = block_flags(t);
            p.caps = caps;
            p.cap_count = count;
            p.windows = st.windows;
            p.window_count = st.window_count;
            st.step = "kos_task_create";
            rc = kos_task_create(walk.program(task), &p, out);
        }
        *step = st.step;
        driver_stage::unstage(st);
        return rc;
    }

    int handover(Walk& walk, uint16_t task, int started, kos_task_t handle, kos_cap_t badged)
    {
        if (not narrows_at_handover(walk, task))
        {
            return started;
        }
        TaskRecord& r = walk.record(task);
        (void)kos_cap_narrow(r.endpoint, kickos::driver::KOS_DRV_HANDOVER_KEPT);
        if (started != 0)
        {
            return started;
        }
        uint32_t const bit = 1u << (task % 32u);
        bool taken = false;
        int state = 0;
        while (true)
        {
            state = kos_task_state(handle, nullptr);
            if (state < 0)
            {
                walk.check(state, "kos_task_state", task);
            }
            if ((state & KOS_TASK_DEAD) != 0
                or ((state & KOS_TASK_READY) != 0 and (state & KOS_TASK_ENDED) == 0))
            {
                break;
            }
            uint32_t bits = 0u;
            walk.check(kos_notify_wait(bit, KOS_NEVER, &bits), "kos_notify_wait", task);
            taken = true;
        }
        // The bit is also every other task's that shares it, and the walk's next wake reads a
        // task's state only where its bit is raised.
        if (taken)
        {
            (void)kos_notify(badged);
        }
        if ((state & KOS_TASK_DEAD) != 0)
        {
            return -KOS_ECONNREFUSED;
        }
        return 0;
    }

    void host(Walk& walk, uint16_t task, kos_cap_grant* caps, kos_task_params* p)
    {
        kos_table_task const& t = walk.task(task);
        for (uint16_t k = 0; k < t.grant_count; k++)
        {
            kos_table_grant const& g = walk.grant(task, k);
            if (g.kind == KOS_GRANT_HOLD_HOSTED)
            {
                kos_cap_grant& hold = caps[g.cap_slot - KOS_SPAWN_DELEGATED_CAP0];
                hold.source_cap = walk.record(g.target).hold;
                hold.rights_mask = KOS_CAP_WAIT | KOS_CAP_TRANSFER;
                continue;
            }
            if (g.kind != KOS_GRANT_ENDPOINT_HOSTED)
            {
                continue;
            }
            // The driver's threads take theirs from it, and the host probes it before its entry.
            kos_cap_grant& c = caps[g.cap_slot - KOS_SPAWN_DELEGATED_CAP0];
            c.source_cap = walk.record(g.target).endpoint;
            c.rights_mask = KOS_CAP_WAIT | KOS_CAP_TRANSFER | KOS_CAP_SIGNAL;
            kos_table_task const& h = walk.task(g.target);
            if (h.block != 0u)
            {
                p->block = walk.record(g.target).block;
                p->size = h.block;
                p->flags = block_flags(h);
            }
        }
    }

    bool narrows_at_handover(Walk const& walk, uint16_t task)
    {
        uint16_t const flags = walk.task(task).flags;
        return (flags & KOS_TABLE_TASK_CONSOLE) != 0u and (flags & KOS_TABLE_TASK_HOSTED) == 0u;
    }

    void drain(Walk const& walk)
    {
        bool console = false;
        for (uint16_t i = 0; i < walk.task_count(); i++)
        {
            uint16_t const flags = walk.task(i).flags;
            if ((flags & KOS_TABLE_TASK_CONSOLE) != 0u and (flags & KOS_TABLE_TASK_ON_REQUEST) == 0u)
            {
                console = true;
            }
        }
        if (not console)
        {
            return;
        }
        (void)kos_console_flush(kos::after(kickos::driver::KOS_DRV_SEND_WAIT));
    }
}
