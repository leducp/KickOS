// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The lookups of <kickos/sys.h> over the emitted table.

#include <kickos/driver/held_line.h>
#include <kickos/driver/line_arm.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/init_status.h>
#include <kickos/sys/table.h>

#include <stddef.h>
#include <stdint.h>

namespace
{
    constexpr int64_t STATUS_RETRY_MS = 1;
    constexpr char EVENTS[] = "/self/events";

    // The caller's declaration index plus one, set by the task's start in its own image.
    uintptr_t s_decl = 0u;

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

    using Is = bool (*)(kos_table_grant const&);

    bool is_endpoint(kos_table_grant const& g)
    {
        return g.kind == KOS_GRANT_ENDPOINT_SERVE or g.kind == KOS_GRANT_ENDPOINT_USE or g.kind == KOS_GRANT_PORT;
    }

    bool is_used(kos_table_grant const& g)
    {
        return g.kind == KOS_GRANT_ENDPOINT_USE or (g.kind == KOS_GRANT_PORT and (g.flags & KOS_CAP_SIGNAL) != 0u);
    }

    bool is_served(kos_table_grant const& g)
    {
        return g.kind == KOS_GRANT_ENDPOINT_SERVE or (g.kind == KOS_GRANT_PORT and (g.flags & KOS_CAP_WAIT) != 0u);
    }

    bool is_hold(kos_table_grant const& g)
    {
        return g.kind == KOS_GRANT_HOLD_SERVE or g.kind == KOS_GRANT_HOLD_USE;
    }

    template <uint8_t Kind>
    bool is(kos_table_grant const& g)
    {
        return g.kind == Kind;
    }

    // The first grant of the caller's declaration named `name` that `wanted` takes: 0 with *out set,
    // -KOS_EACCES where another task has one of that name that `known` takes, or -KOS_ENOENT. A name that is no
    // path is one a task gave its own, which says nothing of another's.
    int find(Table const& t, char const* name, Is wanted, Is known, kos_table_grant const** out)
    {
        kos_self_t const* const self = kos_self();
        for (uint16_t i = 0; self != nullptr and i < self->grant_count; i++)
        {
            kos_table_grant const* const grant = &t.grant[self->first_grant + i];
            if (wanted(*grant) and same_name(&t.strings[grant->name], name))
            {
                *out = grant;
                return 0;
            }
        }
        for (uint16_t i = 0; name[0] == '/' and i < kickos_table->grant_count; i++)
        {
            if (known(t.grant[i]) and same_name(&t.strings[t.grant[i].name], name))
            {
                return -KOS_EACCES;
            }
        }
        return -KOS_ENOENT;
    }

    int cap_of(char const* name, Is wanted, Is known, kos_cap_t* out)
    {
        if (out == nullptr)
        {
            return -KOS_EINVAL;
        }
        *out = 0u;
        if (name == nullptr)
        {
            return -KOS_EINVAL;
        }
        kos_table_grant const* grant = nullptr;
        int const rc = find(table(), name, wanted, known, &grant);
        if (rc == 0)
        {
            *out = grant->cap_slot;
        }
        return rc;
    }

    // The window at the grant's place: -KOS_EACCES unless it has `kind` and the grant's size and flags, the task
    // having given its own back.
    int window_of(Table const& t, kos_table_grant const* grant, uint8_t kind, struct kos_window* out)
    {
        uint32_t size = grant->size;
        if (grant->kind == KOS_GRANT_REGION)
        {
            size = t.region[grant->target].size;
        }
        if (kos_window_get(grant->window, out) != 0 or out->kind != kind or out->size != size
            or out->flags != grant->flags)
        {
            *out = {};
            return -KOS_EACCES;
        }
        return 0;
    }

    int window_named(char const* name, Is wanted, uint8_t kind, struct kos_window* out)
    {
        if (out == nullptr)
        {
            return -KOS_EINVAL;
        }
        *out = {};
        if (name == nullptr)
        {
            return -KOS_EINVAL;
        }
        Table const t = table();
        kos_table_grant const* grant = nullptr;
        int const rc = find(t, name, wanted, wanted, &grant);
        if (rc != 0)
        {
            return rc;
        }
        return window_of(t, grant, kind, out);
    }

    // The bit of /self/events the caller's watch of `name` raises, as a mask, 0 for none.
    uint32_t watched(Table const& t, kos_self_t const* self, char const* name)
    {
        for (uint16_t i = 0; self != nullptr and i < self->watch_count; i++)
        {
            if (same_name(&t.strings[t.ref[self->first_watch + i].name], name))
            {
                return 1u << i;
            }
        }
        return 0u;
    }

    bool anyone_watches(Table const& t, char const* name)
    {
        for (uint16_t i = 0; i < kickos_table->task_count; i++)
        {
            if (watched(t, &t.task[i], name) != 0u)
            {
                return true;
            }
        }
        return false;
    }

    // The badge `client` reaches the endpoint of task `server` under: its use's, else that of its own
    // standard output.
    uint32_t badge_of(Table const& t, kos_table_task const& client, uint16_t server)
    {
        uint32_t badge = KOS_BADGE_NONE;
        for (uint16_t k = 0; k < client.grant_count; k++)
        {
            kos_table_grant const& grant = t.grant[client.first_grant + k];
            if (grant.kind == KOS_GRANT_ENDPOINT_USE and grant.target == server)
            {
                return grant.badge;
            }
            if (grant.kind == KOS_GRANT_STDOUT and grant.target == server)
            {
                badge = grant.badge;
            }
        }
        return badge;
    }
}

namespace kickos::driver
{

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

int32_t lines_arm(char const* device, struct kos_event const& given, struct kos_event* out)
{
    struct kos_event event = given;
    kos_self_t const* const self = kos_self();
    if (self == nullptr or device == nullptr)
    {
        *out = event;
        return 0;
    }
    Table const t = table();
    kos_cap_t events = KOS_CAP_NONE;
    uint32_t raised = 0u;
    for (uint16_t i = 0; i < self->grant_count; i++)
    {
        kos_table_grant const& grant = t.grant[self->first_grant + i];
        if (grant.kind == KOS_GRANT_NOTIFICATION)
        {
            events = grant.cap_slot;
        }
        if (grant.kind != KOS_GRANT_LINE or not line_of(&t.strings[grant.path], device))
        {
            continue;
        }
        uint32_t bit = 0u;
        if (grant.badge != 0u)
        {
            bit = 1u << (grant.badge - 1u);
        }
        bool const attached_here = bit == 0u and given.bits != 0u;
        bool const composed = bit != 0u and (given.bits == 0u or (given.bits & bit) != 0u);
        if (not attached_here and not composed)
        {
            continue;
        }
        int const rc = kos_irq_ack(grant.cap_slot);
        // A line its holder attached to nothing raises nothing.
        if (rc != 0 and (rc != -KOS_EINVAL or bit != 0u))
        {
            return rc;
        }
        raised |= bit;
    }
    if (given.bits == 0u and raised != 0u)
    {
        event = {events, raised};
    }
    *out = event;
    return 0;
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

int kos_find_endpoint(char const* name, kos_cap_t* out)
{
    return cap_of(name, is_used, is_endpoint, out);
}

int kos_find_served(char const* name, kos_cap_t* out)
{
    return cap_of(name, is_served, is_endpoint, out);
}

int kos_find_hold(char const* name, kos_cap_t* out)
{
    return cap_of(name, is_hold, is_hold, out);
}

int kos_find_addresses(char const* name, uint16_t const** out, uint32_t* count)
{
    if (out == nullptr or count == nullptr)
    {
        return -KOS_EINVAL;
    }
    *out = nullptr;
    *count = 0u;
    if (name == nullptr)
    {
        return -KOS_EINVAL;
    }
    kos_table_grant const* grant = nullptr;
    int const rc = find(table(), name, is_served, is_endpoint, &grant);
    if (rc != 0 or grant->kind != KOS_GRANT_ENDPOINT_SERVE or grant->size == 0u)
    {
        return rc;
    }
    *count = grant->size;
    auto const base = reinterpret_cast<unsigned char const*>(kickos_table);
    *out = reinterpret_cast<uint16_t const*>(base + grant->base);
    return 0;
}

int kos_find_event(char const* name, struct kos_event* out)
{
    if (out == nullptr)
    {
        return -KOS_EINVAL;
    }
    *out = {};
    if (name == nullptr)
    {
        return -KOS_EINVAL;
    }
    Table const t = table();
    kos_self_t const* const self = kos_self();
    kos_table_grant const* events = nullptr;
    int const rc = find(t, EVENTS, is<KOS_GRANT_NOTIFICATION>, is<KOS_GRANT_NOTIFICATION>, &events);
    if (same_name(name, EVENTS))
    {
        if (rc == 0)
        {
            *out = {events->cap_slot, UINT32_MAX >> (32u - self->watch_count)};
        }
        return rc;
    }
    uint32_t const bits = watched(t, self, name);
    if (rc == 0 and bits != 0u)
    {
        *out = {events->cap_slot, bits};
        return 0;
    }
    if (anyone_watches(t, name))
    {
        return -KOS_EACCES;
    }
    return -KOS_ENOENT;
}

int kos_find_watcher(uint32_t i, kos_cap_t* out, uint32_t* badge)
{
    if (out == nullptr)
    {
        return -KOS_EINVAL;
    }
    *out = 0u;
    if (badge != nullptr)
    {
        *badge = KOS_BADGE_NONE;
    }
    kos_self_t const* const self = kos_self();
    Table const t = table();
    uint32_t seen = 0u;
    for (uint16_t k = 0; self != nullptr and k < self->grant_count; k++)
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
            *out = grant->cap_slot;
            return 0;
        }
        seen++;
    }
    return -KOS_ENOENT;
}

int kos_find_device(char const* name, struct kos_window* out)
{
    return window_named(name, is<KOS_GRANT_WINDOW>, KOS_WINDOW_DEVICE, out);
}

int kos_find_memory(char const* name, struct kos_window* out)
{
    int const rc = window_named(name, is<KOS_GRANT_REGION>, KOS_WINDOW_MEMORY, out);
    if (rc != -KOS_ENOENT)
    {
        return rc;
    }
    // One no task maps.
    Table const t = table();
    for (uint16_t i = 0; i < kickos_table->region_count; i++)
    {
        if (same_name(&t.strings[t.region[i].name], name))
        {
            return -KOS_EACCES;
        }
    }
    return -KOS_ENOENT;
}

int kos_find_ports(char const* name, struct kos_window* out)
{
    return window_named(name, is<KOS_GRANT_PORTS>, KOS_WINDOW_PORTS, out);
}

int kos_find_irq(char const* name, kos_line_t* out)
{
    if (out == nullptr)
    {
        return -KOS_EINVAL;
    }
    *out = {};
    if (name == nullptr)
    {
        return -KOS_EINVAL;
    }
    kos_table_grant const* grant = nullptr;
    int const rc = find(table(), name, is<KOS_GRANT_LINE>, is<KOS_GRANT_LINE>, &grant);
    if (rc == 0)
    {
        *out = {grant->cap_slot, grant->line_index};
    }
    return rc;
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
    struct kos_window block = {};
    if (grant == nullptr or window_of(t, grant, KOS_WINDOW_MEMORY, &block) != 0)
    {
        return -KOS_EINVAL;
    }
    // The watcher's own block holds the tasks it watches alone, in `watches` order.
    auto const record = static_cast<kickos::init::StatusRecord const*>(block.address) + i;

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
