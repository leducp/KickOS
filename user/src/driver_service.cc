// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The bring-up of an unprivileged driver service. The contract for each function is stated at
// its declaration in <kickos/sys/driver_service.h>.

#include <kickos/sys/driver_service.h>

#include <kickos/board_config.h> // KICKOS_MAX_SPAWN_GRANTS
#include <kickos/sys/emit.h>
#include <kickos/sys/trap.h>

#include <stdlib.h>
#include <string.h>

namespace kickos::driver
{

int fail(char const* tag, char const* msg)
{
    kos::print(tag);
    kos::print(msg);
    return -1;
}

void report(char const* s)
{
    (void)kickos::kconsole_offer(s, strlen(s));
}

void trap()
{
    while (true)
    {
        KOS_TRAP_ILLEGAL();
    }
}

namespace
{
void waiter(void* raw)
{
    kos_driver_launch const l = *static_cast<kos_driver_launch const*>(raw);
    if (not ready_wait(static_cast<Latch*>(l.latch)))
    {
        trap();
    }
    l.entry(l.arg);
}

void* thread_arg(Thread const& t, struct kos_driver_start const& st)
{
    if (t.arg == KOS_DRV_ARG_INSTANCE)
    {
        return const_cast<struct kos_driver_instance*>(st.instance);
    }
    if (t.arg == KOS_DRV_ARG_BLOCK)
    {
        return st.block;
    }
    return nullptr;
}

// Thread `t` into the caller's task, each of its roles delegated from the entry thread's place
// of it. Thread 0 of a hosted instance takes its windows and its authority, and each of its
// threads that waits on a role is essential to the task it runs in.
kos::thread::Handle spawn(Thread const& t, bool first, Layout const& l,
                          struct kos_driver_start const& st, void (*entry)(void*), void* arg)
{
    struct kos_driver_instance const& in = *st.instance;
    kos_cap_grant grants[KICKOS_MAX_SPAWN_GRANTS] = {};
    for (uint8_t i = 0; i < t.cap_count; i++)
    {
        uint8_t const at = l.at[token_of(t.caps[i])];
        grants[i].source_cap = static_cast<kos_cap_t>(KOS_SPAWN_DELEGATED_CAP0 + at);
        if (st.hosted != nullptr)
        {
            grants[i].source_cap = st.hosted[at];
        }
        grants[i].rights_mask = t.caps[i].rights;
    }
    uint8_t count = t.cap_count;
    if (first)
    {
        for (uint8_t i = 0; i < in.watchers; i++)
        {
            grants[count].source_cap = st.hosted[count];
            grants[count].rights_mask = KOS_CAP_SIGNAL;
            count++;
        }
    }
    char const* name = t.name;
    if (name == nullptr)
    {
        name = in.name;
    }
    kos_thread_params p{};
    p.entry = entry;
    p.arg = arg;
    p.name = name;
    p.prio = static_cast<uint8_t>(in.task->priority + t.prio_delta);
    p.policy = KOS_POLICY_FIFO;
    p.caps = grants;
    p.cap_count = count;
    p.core_mask = in.task->core_mask;
    if (first)
    {
        p.windows = st.windows;
        p.window_count = st.window_count;
        p.authority = in.task->authority;
    }
    if (st.hosted != nullptr and essential(t))
    {
        p.flags = KOS_THREAD_ESSENTIAL;
    }
    kos_thread_t h = KOS_THREAD_NONE;
    int const rc = kos_thread_create(&p, &h);
    return kos::thread::Handle(h, rc);
}

// The layout with the watchers' signals right after thread 0's own capabilities, where thread 0 finds
// them in a task of its own as inside another.
Layout place_watchers(Layout l, Thread const& t0, uint8_t watchers)
{
    for (uint8_t& at : l.at)
    {
        if (at != KOS_DRV_TOK_NONE and at >= t0.cap_count)
        {
            at = static_cast<uint8_t>(at + watchers);
        }
    }
    l.count = static_cast<uint8_t>(l.count + watchers);
    return l;
}
}

int detail::bring_up(Descriptor const& d, struct kos_driver_start const* start)
{
    for (uint8_t i = 0; i < d.thread_count; i++)
    {
        if (d.threads[i].entry == nullptr)
        {
            return fail(d.tag, "ERROR: a thread in the descriptor has no entry\n");
        }
    }
    if (d.block_size != 0u and d.block_init(start->block, start->instance) != 0)
    {
        return fail(d.tag, "ERROR: block_init refused the instance\n");
    }

    Layout const l = place_watchers(layout_of(d), d.threads[0], start->instance->watchers);
    uint8_t first = 1;
    if (start->hosted != nullptr)
    {
        first = 0;
    }
    for (uint8_t i = first; i < d.thread_count; i++)
    {
        Thread const& t = d.threads[i];
        void (*entry)(void*) = t.entry;
        void* arg = thread_arg(t, *start);
        if (d.ready_offset != KOS_DRV_READY_NONE and i >= d.barrier_after)
        {
            kos_driver_launch* const slot = &start->instance->launch[i - d.barrier_after];
            slot->entry = t.entry;
            slot->arg = arg;
            slot->latch = ready_latch(start->block, d.ready_offset);
            entry = waiter;
            arg = slot;
        }
        if (spawn(t, i == 0u, l, *start, entry, arg).valid())
        {
            continue;
        }
        (void)fail(d.tag, "ERROR: driver thread spawn failed\n");
        if (i == 0u)
        {
            return -1;
        }
        trap();
    }
    if (start->hosted != nullptr)
    {
        if (d.ready_offset != KOS_DRV_READY_NONE
            and not ready_wait_for(ready_latch(start->block, d.ready_offset),
                                   KOS_DRV_READY_SERVICE))
        {
            (void)fail(d.tag, "ERROR: the driver's service never reached its first receive\n");
            trap();
        }
        return 0;
    }

    // Each spawned thread holds its own copies now: thread 0 keeps its roles at its rights and
    // gives back the rest.
    Thread const& t0 = d.threads[0];
    for (uint8_t j = 0; j < t0.cap_count; j++)
    {
        (void)kos_cap_narrow(static_cast<kos_cap_t>(KOS_SPAWN_DELEGATED_CAP0 + j), t0.caps[j].rights);
    }
    for (uint8_t j = static_cast<uint8_t>(t0.cap_count + start->instance->watchers); j < l.count; j++)
    {
        (void)kos_handle_close(static_cast<kos_cap_t>(KOS_SPAWN_DELEGATED_CAP0 + j));
    }
    if (t0.prio_delta != 0
        and kos_thread_set_priority(
                static_cast<uint8_t>(start->instance->task->priority + t0.prio_delta)) != 0)
    {
        (void)fail(d.tag, "ERROR: thread 0 could not take its priority\n");
        trap();
    }
    t0.entry(thread_arg(t0, *start));
    kos_exit(0);
}

}
