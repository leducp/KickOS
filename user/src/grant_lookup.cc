// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The lookups of <kickos/sys.h> over the emitted table.

#include <kickos/driver/held_line.h>
#include <kickos/driver/served.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/init_status.h>
#include <kickos/sys/table.h>

#include <stddef.h>
#include <stdint.h>

namespace
{
    constexpr int64_t STATUS_RETRY_MS = 1;

    // The caller's declaration index plus one, set by the task's start in its own image.
    uintptr_t s_decl = 0u;

    kos_window_t const NO_WINDOW = {nullptr, 0u, KOS_TABLE_NONE};

    struct Table
    {
        kos_table_task const* task;
        kos_table_grant const* grant;
        kos_table_ref const* ref;
        kos_table_region const* region;
        char const* strings;
    };

    // The arrays follow the header in this order with no gap between them.
    Table table()
    {
        kos_table_header const* const header = kickos_table;
        Table t;
        t.task = reinterpret_cast<kos_table_task const*>(header + 1);
        t.grant = reinterpret_cast<kos_table_grant const*>(t.task + header->task_count);
        t.ref = reinterpret_cast<kos_table_ref const*>(t.grant + header->grant_count);
        t.region = reinterpret_cast<kos_table_region const*>(t.ref + header->ref_count);
        t.strings = kos_table_strings(header);
        return t;
    }

    bool same_name(char const* a, char const* b)
    {
        size_t i = 0;
        while (a[i] == b[i])
        {
            if (a[i] == '\0')
            {
                return true;
            }
            i++;
        }
        return false;
    }

    // Whether line `path` is one of `device`, which is what holds the line or a channel of it.
    bool line_of(char const* path, char const* device)
    {
        size_t holder = 0;
        for (size_t i = 0; path[i] != '\0'; i++)
        {
            if (path[i] == '/')
            {
                holder = i;
            }
        }
        for (size_t i = 0; i < holder; i++)
        {
            if (path[i] != device[i])
            {
                return false;
            }
        }
        return device[holder] == '\0' or device[holder] == '/';
    }

    // The first grant of the caller's declaration named `name` whose kind is `kind` or `also`.
    kos_table_grant const* find(Table const& t, char const* name, uint8_t kind, uint8_t also)
    {
        kos_self_t const* const self = kos_self();
        if (self == nullptr or name == nullptr)
        {
            return nullptr;
        }
        for (uint16_t i = 0; i < self->grant_count; i++)
        {
            kos_table_grant const* const grant = &t.grant[self->first_grant + i];
            if ((grant->kind == kind or grant->kind == also) and same_name(&t.strings[grant->name], name))
            {
                return grant;
            }
        }
        return nullptr;
    }

    kos_cap_t cap_of(char const* name, uint8_t kind, uint8_t also)
    {
        Table const t = table();
        kos_table_grant const* const grant = find(t, name, kind, also);
        if (grant == nullptr or grant->cap_slot == KOS_TABLE_NONE)
        {
            return KOS_CAP_NONE;
        }
        return grant->cap_slot;
    }

    // The spawn window at the grant's place, refused unless it has `kind` and the grant's size
    // and flags.
    kos_window_t window_of(Table const& t, kos_table_grant const* grant, uint8_t kind)
    {
        if (grant == nullptr or grant->window == KOS_TABLE_NONE)
        {
            return NO_WINDOW;
        }
        uint32_t size = grant->size;
        if (grant->kind == KOS_GRANT_REGION)
        {
            size = t.region[grant->target].size;
        }
        struct kos_window window;
        if (kos_window_get(grant->window, &window) != 0 or window.kind != kind or window.size != size
            or window.flags != grant->flags)
        {
            return NO_WINDOW;
        }
        return kos_window_t{reinterpret_cast<void*>(window.base), window.size, grant->window};
    }

    // The badge `client` reaches the endpoint of task `server` under.
    uint32_t badge_of(Table const& t, kos_table_task const& client, uint16_t server)
    {
        for (uint16_t k = 0; k < client.grant_count; k++)
        {
            kos_table_grant const& grant = t.grant[client.first_grant + k];
            if (grant.kind == KOS_GRANT_ENDPOINT_USE and grant.target == server)
            {
                return grant.badge;
            }
        }
        return KOS_BADGE_NONE;
    }

    kos_window_t window_named(char const* name, uint8_t grant_kind, uint8_t window_kind)
    {
        Table const t = table();
        return window_of(t, find(t, name, grant_kind, grant_kind), window_kind);
    }
}

namespace kickos::driver
{

int32_t served_endpoint(char const* path)
{
    Table const t = table();
    kos_self_t const* const self = kos_self();
    int32_t rc = -KOS_ENOENT;
    for (uint16_t i = 0; i < kickos_table->grant_count; i++)
    {
        kos_table_grant const& grant = t.grant[i];
        bool const port = grant.kind == KOS_GRANT_PORT;
        bool const use = grant.kind == KOS_GRANT_ENDPOINT_USE or (port and (grant.flags & KOS_CAP_SIGNAL) != 0u);
        if ((not use and not port and grant.kind != KOS_GRANT_ENDPOINT_SERVE)
            or not same_name(&t.strings[grant.name], path))
        {
            continue;
        }
        rc = -KOS_EACCES;
        if (use and self != nullptr and i >= self->first_grant and i < self->first_grant + self->grant_count)
        {
            return grant.cap_slot;
        }
    }
    return rc;
}

uint16_t held_line(char const* device)
{
    kos_self_t const* const self = kos_self();
    if (self == nullptr or device == nullptr)
    {
        return 0u;
    }
    Table const t = table();
    uint16_t first = KOS_TABLE_NONE;
    for (uint16_t i = 0; i < self->grant_count; i++)
    {
        kos_table_grant const& grant = t.grant[self->first_grant + i];
        if (grant.kind == KOS_GRANT_LINE and grant.line_index < first and line_of(&t.strings[grant.path], device))
        {
            first = grant.line_index;
        }
    }
    if (first == KOS_TABLE_NONE)
    {
        return 0u;
    }
    return first;
}

}

extern "C"
{

void kickos_self_enter(uintptr_t decl)
{
    s_decl = decl + 1u;
}

kos_self_t const* kos_self(void)
{
    if (s_decl == 0u)
    {
        return nullptr;
    }
    auto const tasks = reinterpret_cast<kos_table_task const*>(kickos_table + 1);
    return &tasks[s_decl - 1u];
}

kos_cap_t kos_grant_endpoint(char const* name)
{
    kos_cap_t const cap = cap_of(name, KOS_GRANT_ENDPOINT_SERVE, KOS_GRANT_ENDPOINT_USE);
    if (cap != KOS_CAP_NONE)
    {
        return cap;
    }
    return cap_of(name, KOS_GRANT_PORT, KOS_GRANT_PORT);
}

kos_cap_t kos_grant_hold(char const* name)
{
    return cap_of(name, KOS_GRANT_HOLD_SERVE, KOS_GRANT_HOLD_USE);
}

uint16_t const* kos_grant_addresses(char const* name, uint32_t* count)
{
    *count = 0u;
    kos_table_grant const* const grant = find(table(), name, KOS_GRANT_ENDPOINT_SERVE, KOS_GRANT_ENDPOINT_SERVE);
    if (grant == nullptr or grant->size == 0u)
    {
        return nullptr;
    }
    *count = grant->size;
    auto const base = reinterpret_cast<unsigned char const*>(kickos_table);
    return reinterpret_cast<uint16_t const*>(base + grant->base);
}

kos_cap_t kos_grant_notify(char const* name)
{
    return cap_of(name, KOS_GRANT_NOTIFICATION, KOS_GRANT_NOTIFICATION);
}

uint32_t kos_grant_watch(char const* name)
{
    kos_self_t const* const self = kos_self();
    if (self == nullptr or name == nullptr)
    {
        return 0u;
    }
    Table const t = table();
    for (uint16_t i = 0; i < self->watch_count; i++)
    {
        if (same_name(&t.strings[t.ref[self->first_watch + i].name], name))
        {
            return 1u << i;
        }
    }
    return 0u;
}

kos_cap_t kos_grant_watcher(uint32_t i, uint32_t* badge)
{
    if (badge != nullptr)
    {
        *badge = KOS_BADGE_NONE;
    }
    kos_self_t const* const self = kos_self();
    if (self == nullptr)
    {
        return KOS_CAP_NONE;
    }
    Table const t = table();
    uint32_t seen = 0u;
    for (uint16_t k = 0; k < self->grant_count; k++)
    {
        kos_table_grant const* const grant = &t.grant[self->first_grant + k];
        if (grant->kind != KOS_GRANT_WATCHER)
        {
            continue;
        }
        if (seen == i)
        {
            if (badge != nullptr)
            {
                *badge = badge_of(t, t.task[grant->target], static_cast<uint16_t>(self - t.task));
            }
            return grant->cap_slot;
        }
        seen++;
    }
    return KOS_CAP_NONE;
}

kos_window_t kos_grant_mmio(char const* name)
{
    return window_named(name, KOS_GRANT_WINDOW, KOS_WINDOW_DEVICE);
}

kos_window_t kos_grant_mem(char const* name)
{
    return window_named(name, KOS_GRANT_REGION, KOS_WINDOW_MEMORY);
}

kos_window_t kos_grant_ports(char const* name)
{
    return window_named(name, KOS_GRANT_PORTS, KOS_WINDOW_PORTS);
}

kos_line_t kos_grant_irq(char const* name)
{
    Table const t = table();
    kos_table_grant const* const grant = find(t, name, KOS_GRANT_LINE, KOS_GRANT_LINE);
    if (grant == nullptr or grant->cap_slot == KOS_TABLE_NONE)
    {
        return kos_line_t{KOS_CAP_NONE, KOS_TABLE_NONE};
    }
    return kos_line_t{grant->cap_slot, grant->line_index};
}

int kos_task_status(uint32_t i, struct kos_task_status* out)
{
    kos_self_t const* const self = kos_self();
    if (self == nullptr or out == nullptr or i >= self->watch_count)
    {
        return -KOS_EINVAL;
    }
    Table const t = table();
    uint16_t const task = t.ref[self->first_watch + i].task;
    if (task == KOS_TABLE_NONE)
    {
        return -KOS_ENOTSUP;
    }
    kos_table_grant const* grant = nullptr;
    for (uint16_t k = 0; k < self->grant_count and grant == nullptr; k++)
    {
        if (t.grant[self->first_grant + k].kind == KOS_GRANT_STATUS)
        {
            grant = &t.grant[self->first_grant + k];
        }
    }
    kos_window_t const block = window_of(t, grant, KOS_WINDOW_MEMORY);
    if (block.addr == nullptr)
    {
        return -KOS_EINVAL;
    }
    // The watcher's own block holds the tasks it watches alone, in `watches` order.
    auto const record = static_cast<kickos::init::StatusRecord const*>(block.addr) + i;

    kickos::init::StatusFields fields;
    // A sleep, not a yield: the init writing the record may run below the caller. An init that dies
    // before its write ends takes the caller with it.
    while (not kickos::init::status_read(record, &fields))
    {
        kos_sleep_for(kos_ms(STATUS_RETRY_MS));
    }
    out->name = &t.strings[t.task[task].name];
    out->alive = (fields.state & kickos::init::STATUS_ALIVE) != 0u;
    out->deaths = fields.deaths;
    out->restarts_left = fields.restarts_left;
    out->dependency_down = (fields.state & kickos::init::STATUS_DEPENDENCY_DOWN) != 0u;
    return 0;
}

}
