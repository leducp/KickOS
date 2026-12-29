// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include "driver_stage.h"

#include <kickos/sys/errno.h>
#include <kickos/sys/image.h>

// The init's image, and every task's, a program's of another target included.
KOS_IMAGE_BOTH_OBJECT()
KOS_IMAGE_SYSTEM_OBJECT()

namespace kickos::driver_stage
{
    int take_line(kos_table_grant const& g, uint32_t bit, Stage* st)
    {
        kos_cap_t* const line = &st->at[g.cap_slot - KOS_SPAWN_DELEGATED_CAP0];
        st->step = "kos_irq_claim";
        int rc = kos_irq_claim(g.line, g.flags & KOS_IRQ_LEVEL, line);
        if (rc != 0 or st->note == KOS_CAP_NONE)
        {
            return rc;
        }
        kos_cap_t copy = KOS_CAP_NONE;
        st->step = "kos_notify_badge";
        rc = kos_notify_badge(st->note, bit, &copy);
        if (rc == 0)
        {
            st->step = "kos_watch";
            rc = kos_watch(KOS_WATCH_IRQ, KOS_IRQ_FIRED, *line, copy, nullptr);
            (void)kos_handle_close(copy);
        }
        return rc;
    }

    void clear(Stage* st)
    {
        *st = {};
        for (kos_cap_t& cap : st->at)
        {
            cap = KOS_CAP_NONE;
        }
        st->ep = KOS_CAP_NONE;
        st->hold = KOS_CAP_NONE;
        st->note = KOS_CAP_NONE;
    }

    int stage(kos_table_grant const* grants, uint16_t count, kos_cap_t ep, kos_cap_t hold, bool console,
              Stage* st)
    {
        st->ep = ep;
        st->hold = hold;
        st->step = "kos_notify_create";
        for (uint16_t k = 0; k < count; k++)
        {
            kos_table_grant const& g = grants[k];
            if (g.kind == KOS_GRANT_WINDOW or g.kind == KOS_GRANT_PORTS)
            {
                kos_window& w = st->windows[g.window];
                w.base = static_cast<uintptr_t>(g.base);
                w.size = g.size;
                w.kind = KOS_WINDOW_DEVICE;
                w.flags = g.flags;
                if (g.kind == KOS_GRANT_PORTS)
                {
                    w.kind = KOS_WINDOW_PORTS;
                }
                if (st->window_count <= g.window)
                {
                    st->window_count = static_cast<uint8_t>(g.window + 1u);
                }
                continue;
            }
            if (g.cap_slot == KOS_TABLE_NONE)
            {
                continue;
            }
            kos_cap_t* const at = &st->at[g.cap_slot - KOS_SPAWN_DELEGATED_CAP0];
            if (g.kind == KOS_GRANT_ENDPOINT_SERVE)
            {
                *at = ep;
            }
            else if (g.kind == KOS_GRANT_HOLD_SERVE)
            {
                *at = hold;
            }
            else if (g.kind == KOS_GRANT_NOTIFICATION)
            {
                int rc = 0;
                if (st->note == KOS_CAP_NONE)
                {
                    rc = kos_notify_create(&st->note);
                }
                if (rc == 0 and g.badge != 0u)
                {
                    st->step = "kos_notify_badge";
                    rc = kos_notify_badge(st->note, g.badge - 1u, at);
                }
                else
                {
                    *at = st->note;
                }
                if (rc != 0)
                {
                    return rc;
                }
            }
        }
        // Past the notification, which each line is bound to.
        uint32_t bit = 0;
        for (uint16_t k = 0; k < count; k++)
        {
            kos_table_grant const& g = grants[k];
            if (g.kind != KOS_GRANT_LINE or g.cap_slot == KOS_TABLE_NONE)
            {
                continue;
            }
            int const rc = take_line(g, bit, st);
            if (rc == -KOS_EBUSY and console and st->held == nullptr)
            {
                st->held = &g;
                st->held_bit = bit;
            }
            else if (rc != 0)
            {
                return rc;
            }
            bit++;
        }
        return 0;
    }

    int take_watcher(kos_table_grant const& g, kos_cap_t events, Stage* st)
    {
        st->step = "kos_notify_badge";
        return kos_notify_badge(events, g.badge - 1u, &st->at[g.cap_slot - KOS_SPAWN_DELEGATED_CAP0]);
    }

    void unstage(Stage const& st)
    {
        bool placed = false;
        for (kos_cap_t const cap : st.at)
        {
            if (cap == st.note)
            {
                placed = true;
            }
            if (cap != KOS_CAP_NONE and cap != st.ep and cap != st.hold)
            {
                (void)kos_handle_close(cap);
            }
        }
        if (st.note != KOS_CAP_NONE and not placed)
        {
            (void)kos_handle_close(st.note);
        }
    }
}
