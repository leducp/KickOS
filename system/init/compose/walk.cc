// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include "walk.h"

#include "message.h"

#include <kickos/amp.h>
#include <kickos/sys/emit.h> // kconsole_offer
#include <kickos/sys/errno.h>
#include <kickos/sys/image.h>

KOS_IMAGE_INIT_OBJECT()

namespace kickos::init
{
    namespace
    {
        bool dead_for_good(Phase phase)
        {
            return phase == Phase::GONE or phase == Phase::DOWN;
        }

        static_assert(Message::CAPACITY <= KOS_EP_MSG_MAX, "a diagnostic line is one send");

        // What the init keeps on an endpoint a task serves.
        constexpr uint32_t KEPT = KOS_CAP_SIGNAL | KOS_CAP_TRANSFER | KOS_CAP_HANDOUT;

        // The bound of a send or a call to the console, on which the init must not park.
        constexpr std::chrono::seconds CONSOLE_WAIT{1};
        // Between two tries of a start that failed, for the tasks below the init to run.
        constexpr std::chrono::milliseconds RETRY_PAUSE{100};

        // The capability the kernel seated in root for crossing `port` of `node`, or KOS_CAP_NONE.
        kos_cap_t seated_port(uint64_t node, uint64_t port)
        {
#if KOS_AMP_PORT_COUNT > 0
            return kos_amp_port(static_cast<uint32_t>(node), static_cast<uint32_t>(port));
#else
            (void)node;
            (void)port;
            return KOS_CAP_NONE;
#endif
        }

        // One diagnostic line on stdout, then `m` emptied for the next. Bounded: a console driver
        // the init holds slain or stalled never parks it. What stdout refuses is offered to the kernel
        // console, which takes it unless a task holds that console.
        void say(Message& m)
        {
            char const* const text = m.add("\n").text();
            kos_monotonic_t const until = kos::after(CONSOLE_WAIT);
            size_t done = 0;
            while (done < m.length())
            {
                int32_t const sent = kos_send(KOS_CAP_STDOUT, text + done, m.length() - done, until);
                if (sent < 0)
                {
                    (void)kickos::kconsole_offer(text + done, m.length() - done);
                    break;
                }
                done += static_cast<size_t>(sent);
            }
            m.clear();
        }
    }

    Walk::Walk(kos_table_header const* table, Build const& build)
        : header_{table}
        , tasks_{reinterpret_cast<kos_table_task const*>(table + 1)}
        , grants_{reinterpret_cast<kos_table_grant const*>(tasks_ + table->task_count)}
        , refs_{reinterpret_cast<kos_table_ref const*>(grants_ + table->grant_count)}
        , regions_{reinterpret_cast<kos_table_region const*>(refs_ + table->ref_count)}
        , pins_{kos_table_pins(table)}
        , strings_{kos_table_strings(table)}
        , build_{build}
        , ends_{KOS_TABLE_NONE}
        , console_{KOS_TABLE_NONE}
        , notify_{KOS_CAP_NONE}
        , private_{nullptr}
        , reports_{}
        , report_count_{0}
        , retry_{false}
    {
        if ((table->flags & KOS_TABLE_ENDS_TASK) != 0u)
        {
            ends_ = table->ends_task;
        }
        for (uint16_t i = 0; i < table->task_count; i++)
        {
            uint32_t const asked = KOS_TABLE_TASK_CONSOLE | KOS_TABLE_TASK_ON_REQUEST;
            if ((tasks_[i].flags & asked) == KOS_TABLE_TASK_CONSOLE)
            {
                console_ = i;
            }
        }
    }

    char const* Walk::name(uint16_t i) const
    {
        return &strings_[tasks_[i].name];
    }

    kos_task_params Walk::params(uint16_t i) const
    {
        kos_task_params p = {};
        p.instance = name(i);
        p.pins = pins_ + tasks_[i].first_pin;
        p.pin_count = static_cast<uint8_t>(tasks_[i].pin_count);
        return p;
    }

    TaskRecord& Walk::record(uint16_t i)
    {
        return private_[i].task;
    }

    char const* Walk::program(uint16_t i) const
    {
        return &strings_[tasks_[i].program];
    }

    void Walk::refused(char const* step, uint16_t task, char const* answer) const
    {
        Message m;
        m.add("init: ").add(step);
        if (task != KOS_TABLE_NONE)
        {
            m.add(" for `").add(name(task)).add("`");
        }
        m.add(" answered ").add(answer);
        kos_panic(m.text());
    }

    void Walk::check(int rc, char const* step, uint16_t task) const
    {
        if (rc != 0)
        {
            Message answer;
            refused(step, task, answer.add(rc).text());
        }
    }

    void* Walk::reserve(uint32_t size, char const* step, uint16_t task) const
    {
        void* const block = kos_ram_alloc(size);
        if (block == nullptr)
        {
            refused(step, task, "null");
        }
        return block;
    }

    void Walk::close(kos_cap_t cap, char const* step, uint16_t task)
    {
        check(kos_handle_close(cap), step, task);
    }

    kos_table_grant const* Walk::grant_of(uint16_t i, uint8_t kind) const
    {
        kos_table_task const& t = tasks_[i];
        for (uint16_t k = 0; k < t.grant_count; k++)
        {
            kos_table_grant const* const grant = &grants_[t.first_grant + k];
            if (grant->kind == kind)
            {
                return grant;
            }
        }
        return nullptr;
    }

    void Walk::run()
    {
        boot();
        while (true)
        {
            scan();
            flush();
            wake();
        }
    }

    void Walk::boot()
    {
        check(kos_thread_set_priority(header_->init_priority), "kos_thread_set_priority", KOS_TABLE_NONE);
        uint16_t const count = header_->task_count;
        for (uint16_t i = 0; i < count; i++)
        {
            check_crossings(i);
        }

        check(kos_notify_create(&notify_), "kos_notify_create", KOS_TABLE_NONE);

        // The order of the reservations is the arena's, which admission replays.
        uint32_t const private_size = (count + header_->region_count) * KICKOS_INIT_PRIVATE_RECORD_SIZE;
        private_ = static_cast<PrivateRecord*>(reserve(private_size, "kos_ram_alloc of the private block",
                                                       KOS_TABLE_NONE));
        check(kos_mem_self_grant(private_, private_size, 0u), "kos_mem_self_grant of the private block",
              KOS_TABLE_NONE);
        for (uint16_t i = 0; i < count; i++)
        {
            kos_table_task const& t = tasks_[i];
            TaskRecord& r = record(i);
            r.handle = KOS_TASK_NONE;
            r.ready = KOS_TASK_NONE;
            r.endpoint = KOS_CAP_NONE;
            r.hold = KOS_CAP_NONE;
            r.notify = KOS_CAP_NONE;
            r.startwait = KOS_CAP_NONE;
            r.block = nullptr;
            r.status = nullptr;
            r.deaths = 0u;
            r.restarts_left = t.restart_max;
            r.phase = Phase::WAITING;
            r.failing = false;
        }
        // Each watcher's own status block holds the tasks it watches alone, in `watches` order.
        for (uint16_t i = 0; i < count; i++)
        {
            uint32_t const status_size = tasks_[i].watch_count * KICKOS_INIT_STATUS_RECORD_SIZE;
            if (status_size == 0u)
            {
                continue;
            }
            TaskRecord& r = record(i);
            r.status = static_cast<StatusRecord*>(reserve(status_size, "kos_ram_alloc of the status block", i));
            check(kos_mem_self_grant(r.status, status_size, 0u), "kos_mem_self_grant of the status block", i);
            // status_write keeps the count's parity, so a count left odd would hold every
            // reader off for good.
            for (uint16_t k = 0; k < tasks_[i].watch_count; k++)
            {
                StatusWriter::clear(&r.status[k]);
            }
        }
        for (uint16_t r = 0; r < header_->region_count; r++)
        {
            if ((regions_[r].flags & KOS_TABLE_REGION_PARTITION) != 0u)
            {
                private_[count + r].region = reinterpret_cast<void*>(KOS_AMP_SHARE_BASE + regions_[r].offset);
                continue;
            }
            private_[count + r].region = reserve(regions_[r].size, "kos_ram_alloc of a shared region",
                                                 KOS_TABLE_NONE);
        }
        for (uint16_t i = 0; i < count; i++)
        {
            kos_table_task const& t = tasks_[i];
            if ((t.flags & KOS_TABLE_TASK_ON_REQUEST) == 0u)
            {
                record(i).block = reserve(t.stack, "kos_ram_alloc of the stack", i);
            }
        }

        for (uint16_t i = 0; i < count; i++)
        {
            // A task started on request is passed its endpoint by its creator.
            if (grant_of(i, KOS_GRANT_ENDPOINT_SERVE) == nullptr
                or (tasks_[i].flags & KOS_TABLE_TASK_ON_REQUEST) != 0u)
            {
                continue;
            }
            record(i).endpoint = endpoint(i);
            if (grant_of(i, KOS_GRANT_HOLD_SERVE) != nullptr)
            {
                record(i).hold = endpoint(i);
            }
        }
        for (uint16_t i = 0; i < count; i++)
        {
            if (tasks_[i].watch_count != 0u)
            {
                check(kos_notify_create(&record(i).notify), "kos_notify_create", i);
            }
        }
        for (uint16_t i = 0; i < count; i++)
        {
            write_status(i);
        }
    }

    kos_cap_t Walk::endpoint(uint16_t i)
    {
        kos_cap_t made = KOS_CAP_NONE;
        check(kos_endpoint_create(&made), "kos_endpoint_create", i);
        // The init never receives, so a caller waits until a server does, and the
        // endpoint outlives every instance of its server.
        check(kos_cap_narrow(made, KEPT), "kos_cap_narrow", i);
        return made;
    }

    void Walk::check_crossings(uint16_t i)
    {
        kos_table_task const& t = tasks_[i];
        for (uint16_t k = 0; k < t.grant_count; k++)
        {
            kos_table_grant const& g = grants_[t.first_grant + k];
            if (g.kind == KOS_GRANT_PORT and seated_port(g.target, g.base) == KOS_CAP_NONE)
            {
                Message m;
                m.add("init: `").add(name(i)).add("` names crossing ").add(&strings_[g.path])
                    .add(", which the kernel seated no port for");
                kos_panic(m.text());
            }
        }
    }

    int Walk::watch(uint16_t i, kos_task_t handle, kos_cap_t copy)
    {
        uint32_t events = KOS_TASK_ENDED | KOS_TASK_DEAD;
        if (record(i).endpoint != KOS_CAP_NONE)
        {
            events = events | KOS_TASK_READY;
        }
        return kos_watch(KOS_WATCH_TASK, events, handle, copy, nullptr);
    }

    int Walk::park(uint16_t i, kos_cap_t copy)
    {
        // Written KOS_CAP_NONE on every refusal.
        int const rc = kos_watch(KOS_WATCH_INSTANCE, KOS_INSTANCE_STARTABLE, i, copy,
                                 &record(i).startwait);
        if (rc == -KOS_EALREADY)
        {
            return 0;
        }
        if (rc != 0)
        {
            return rc;
        }
        return PARKED;
    }

    void Walk::unpark(uint16_t i)
    {
        TaskRecord& r = record(i);
        if (r.startwait != KOS_CAP_NONE)
        {
            close(r.startwait, "kos_handle_close of the instance watch", i);
            r.startwait = KOS_CAP_NONE;
        }
    }

    bool Walk::serving(uint16_t i)
    {
        TaskRecord& r = record(i);
        return r.phase == Phase::RUNNING and r.handle != KOS_TASK_NONE and r.ready == r.handle;
    }

    bool Walk::startable(uint16_t i)
    {
        TaskRecord& r = record(i);
        if (r.phase != Phase::WAITING)
        {
            return false;
        }
        kos_table_task const& t = tasks_[i];
        if ((t.flags & KOS_TABLE_TASK_ON_REQUEST) != 0u)
        {
            return false;
        }
        for (uint16_t k = 0; k < t.use_count; k++)
        {
            if (not serving(refs_[t.first_use + k].task))
            {
                return false;
            }
        }
        return true;
    }

    void Walk::scan()
    {
        // Uses point backward, so one pass in file order starts every task its servers allow. A
        // failed start's restart is the next pass's: a task whose starts all fail holds back no death.
        retry_ = false;
        for (uint16_t i = 0; i < header_->task_count; i++)
        {
            if (startable(i))
            {
                start(i);
            }
        }
    }

    void Walk::start(uint16_t i)
    {
        TaskRecord& r = record(i);
        kos_cap_t copy = KOS_CAP_NONE;
        check(kos_notify_badge(notify_, i % 32u, &copy), "kos_notify_badge", i);

        kos_task_t handle = KOS_TASK_NONE;
        char const* step = nullptr;
        int status = 0;
        bool proven = true;
        int rc = attempt(i, &step, &handle);
        if (rc == -KOS_EAGAIN or rc == -KOS_EBUSY)
        {
            // Its last incarnation may be in the way: members or bindings. Where nothing
            // is, one more try is final.
            step = "kos_watch";
            rc = park(i, copy);
            if (rc == 0)
            {
                rc = attempt(i, &step, &handle);
            }
        }
        if (rc == 0)
        {
            // The task runs already: a watch armed after its end or its readiness reports it, and
            // a refused one would leave its death unreported.
            check(watch(i, handle, copy), "kos_watch", i);
            if (i == console_)
            {
                proven = prove(i, handle, copy, &status);
            }
        }
        close(copy, "kos_handle_close of the badged copy", i);
        if (rc == PARKED)
        {
            r.phase = Phase::STARTWAIT;
            return;
        }
        if (rc != 0)
        {
            failed(i, handle, step, rc);
            return;
        }
        if (not proven)
        {
            if (i == ends_ and (status == 0 or r.restarts_left == 0u))
            {
                end(status);
            }
            failed(i, handle, nullptr, status);
            return;
        }
        r.handle = handle;
        r.phase = Phase::RUNNING;
        r.failing = false;
        narrow_crossing(i, r.restarts_left != 0u);
        // A server is ready once a member waits on its endpoint, which the watch reports.
        r.ready = KOS_TASK_NONE;
        if (r.endpoint == KOS_CAP_NONE)
        {
            r.ready = handle;
        }
    }

    int Walk::attempt(uint16_t i, char const** step, kos_task_t* out)
    {
        Start s;
        s.task = i;
        s.handle = KOS_TASK_NONE;
        s.line_count = 0u;
        s.badged_count = 0u;
        s.step = nullptr;
        // Ahead of the create: a node that has already stopped is in the task's first wait.
        int rc = watch_nodes(s);
        if (rc != 0)
        {
            *step = s.step;
            return rc;
        }
        // A line is claimed on the core that will wait on it.
        bool const pinned = build_.multicore and grant_of(i, KOS_GRANT_LINE) != nullptr;
        if (pinned)
        {
            s.step = "kos_thread_affinity";
            int const mask = kos_thread_affinity(kos_thread_self(), tasks_[i].core_mask);
            if (mask < 0)
            {
                *step = s.step;
                return mask;
            }
        }
        // Ahead of the claims: the kernel holds a line of its console until then.
        if (i == console_)
        {
            s.step = "kos_console_publish";
            rc = kos_console_publish(record(i).endpoint);
        }
        bool const published = i == console_ and rc == 0;
        if (rc == 0)
        {
            rc = take_lines(s);
        }
        if (rc == 0)
        {
            rc = mint_copies(s);
        }
        if (rc == 0)
        {
            s.step = "kos_task_create";
            rc = create(s);
        }
        release(s);
        if (published)
        {
            if (rc != 0)
            {
                // -KOS_EPERM where the refused create gave the console back already.
                (void)kos_console_publish(KOS_CAP_NONE);
            }
            // The publish seated WAIT, which would leave the init a receiver.
            check(kos_cap_narrow(record(i).endpoint, KEPT), "kos_cap_narrow", i);
        }
        if (pinned)
        {
            int const unpinned = kos_thread_affinity(kos_thread_self(), 0u);
            if (unpinned < 0)
            {
                check(unpinned, "kos_thread_affinity", i);
            }
        }
        *step = s.step;
        *out = s.handle;
        return rc;
    }

    int Walk::watch_nodes(Start& s)
    {
        kos_table_task const& t = tasks_[s.task];
        for (uint16_t k = 0; k < t.watch_count; k++)
        {
            kos_table_ref const& ref = refs_[t.first_watch + k];
            if (ref.task != KOS_TABLE_NONE)
            {
                continue;
            }
            kos_cap_t copy = KOS_CAP_NONE;
            s.step = "kos_notify_badge";
            int rc = kos_notify_badge(record(s.task).notify, k, &copy);
            if (rc == 0)
            {
                s.step = "kos_watch";
                rc = kos_watch(KOS_WATCH_NODE, KOS_NODE_STOPPED, ref.node, copy, nullptr);
                close(copy, "kos_handle_close of a node watch's copy", s.task);
            }
            if (rc != 0)
            {
                return rc;
            }
        }
        return 0;
    }

    int Walk::take_lines(Start& s)
    {
        kos_table_task const& t = tasks_[s.task];
        for (uint16_t k = 0; k < t.grant_count; k++)
        {
            kos_table_grant const& g = grants_[t.first_grant + k];
            if (g.kind != KOS_GRANT_LINE)
            {
                continue;
            }
            s.step = "kos_irq_claim";
            int const rc = kos_irq_claim(g.line, g.flags & KOS_IRQ_LEVEL, &s.lines[s.line_count]);
            if (rc != 0)
            {
                return rc;
            }
            s.line_count++;
            if (g.badge == 0u)
            {
                continue;
            }
            kos_cap_t copy = KOS_CAP_NONE;
            s.step = "kos_notify_badge";
            int bound = kos_notify_badge(record(s.task).notify, g.badge - 1u, &copy);
            if (bound == 0)
            {
                s.step = "kos_watch";
                bound = kos_watch(KOS_WATCH_IRQ, KOS_IRQ_FIRED, s.lines[s.line_count - 1u], copy, nullptr);
                close(copy, "kos_handle_close of a line's copy", s.task);
            }
            if (bound != 0)
            {
                return bound;
            }
        }
        return 0;
    }

    bool Walk::prove(uint16_t i, kos_task_t handle, kos_cap_t badged, int* status)
    {
        uint32_t const bit = 1u << (i % 32u);
        bool taken = false;
        int state = 0;
        while (true)
        {
            state = kos_task_state(handle, status);
            if (state < 0)
            {
                check(state, "kos_task_state", i);
            }
            if ((state & KOS_TASK_DEAD) != 0
                or ((state & KOS_TASK_READY) != 0 and (state & KOS_TASK_ENDED) == 0))
            {
                break;
            }
            uint32_t bits = 0u;
            check(kos_notify_wait(notify_, bit, KOS_NEVER, &bits), "kos_notify_wait", i);
            taken = true;
        }
        // The bit is also every other task's that shares it, and the walk's next wake reads a
        // task's state only where its bit is raised.
        if (taken)
        {
            (void)kos_notify(badged);
        }
        return (state & KOS_TASK_DEAD) == 0;
    }

    uint8_t Walk::events_rights(uint16_t i) const
    {
        kos_table_task const& t = tasks_[i];
        uint8_t rights = KOS_CAP_WAIT;
        for (uint16_t k = 0; k < t.watch_count; k++)
        {
            if (refs_[t.first_watch + k].task == i)
            {
                // A device it drives itself: the engine raises the bit too (<kickos/driver/eth.h>).
                rights |= KOS_CAP_SIGNAL;
            }
        }
        return rights;
    }

    int Walk::mint_copies(Start& s)
    {
        kos_table_task const& t = tasks_[s.task];
        for (uint16_t k = 0; k < t.grant_count; k++)
        {
            kos_table_grant const& g = grants_[t.first_grant + k];
            int rc = 0;
            if (g.kind == KOS_GRANT_WATCHER)
            {
                s.step = "kos_notify_badge";
                rc = kos_notify_badge(record(g.target).notify, g.badge - 1u, &s.badged[s.badged_count]);
            }
            else if (g.kind == KOS_GRANT_ENDPOINT_USE and g.badge != KOS_BADGE_NONE)
            {
                s.step = "kos_endpoint_badge";
                rc = kos_endpoint_badge(record(g.target).endpoint, g.badge, &s.badged[s.badged_count]);
            }
            else if (g.kind == KOS_GRANT_HOLD_USE)
            {
                s.step = "kos_endpoint_badge";
                rc = kos_endpoint_badge(record(g.target).hold, g.badge, &s.badged[s.badged_count]);
            }
            else
            {
                continue;
            }
            if (rc != 0)
            {
                return rc;
            }
            s.badged_count++;
        }
        return 0;
    }

    int Walk::create(Start& s)
    {
        kos_table_task const& t = tasks_[s.task];
        TaskRecord& r = record(s.task);
        kos_window windows[KICKOS_MAX_THREAD_WINDOWS] = {};
        kos_cap_grant caps[KICKOS_MAX_SPAWN_GRANTS] = {};
        uint16_t window_count = 0;
        uint16_t line = 0;
        uint16_t badged = 0;
        for (uint16_t k = 0; k < t.grant_count; k++)
        {
            kos_table_grant const& g = grants_[t.first_grant + k];
            if (g.window != KOS_TABLE_NONE)
            {
                kos_window& w = windows[g.window];
                w.base = static_cast<uintptr_t>(g.base);
                w.size = g.size;
                w.kind = KOS_WINDOW_DEVICE;
                w.flags = g.flags;
                if (g.kind == KOS_GRANT_PORTS)
                {
                    w.kind = KOS_WINDOW_PORTS;
                }
                else if (g.kind == KOS_GRANT_REGION)
                {
                    w.base = reinterpret_cast<uintptr_t>(private_[header_->task_count + g.target].region);
                    w.size = regions_[g.target].size;
                    w.kind = KOS_WINDOW_MEMORY;
                }
                else if (g.kind == KOS_GRANT_STATUS)
                {
                    w.base = reinterpret_cast<uintptr_t>(r.status);
                    w.kind = KOS_WINDOW_MEMORY;
                }
                window_count++;
            }
            if (g.cap_slot == KOS_TABLE_NONE)
            {
                continue;
            }
            kos_cap_grant& c = caps[g.cap_slot - KOS_SPAWN_DELEGATED_CAP0];
            if (g.kind == KOS_GRANT_ENDPOINT_SERVE)
            {
                // WAIT from the HANDOUT the init holds.
                c.source_cap = r.endpoint;
                c.rights_mask = KOS_CAP_WAIT;
            }
            else if (g.kind == KOS_GRANT_HOLD_SERVE)
            {
                c.source_cap = r.hold;
                c.rights_mask = KOS_CAP_WAIT;
            }
            else if (g.kind == KOS_GRANT_WATCHER or g.kind == KOS_GRANT_HOLD_USE
                     or (g.kind == KOS_GRANT_ENDPOINT_USE and g.badge != KOS_BADGE_NONE))
            {
                c.source_cap = s.badged[badged];
                c.rights_mask = KOS_CAP_SIGNAL;
                badged++;
            }
            else if (g.kind == KOS_GRANT_ENDPOINT_USE)
            {
                c.source_cap = record(g.target).endpoint;
                c.rights_mask = KOS_CAP_SIGNAL;
            }
            else if (g.kind == KOS_GRANT_NOTIFICATION)
            {
                c.source_cap = r.notify;
                c.rights_mask = events_rights(s.task);
            }
            else if (g.kind == KOS_GRANT_PORT)
            {
                c.source_cap = seated_port(g.target, g.base);
                c.rights_mask = g.flags;
            }
            else
            {
                c.source_cap = s.lines[line];
                c.rights_mask = KOS_CAP_WAIT;
                line++;
            }
        }

        kos_task_params p = params(s.task);
        p.cap_count = static_cast<uint8_t>(t.cap_grant_count);
        if (window_count != 0u)
        {
            p.windows = windows;
            p.window_count = window_count;
        }
        if (t.cap_grant_count != 0u)
        {
            p.caps = caps;
        }
        if (build_.translating)
        {
            p.block = r.block;
            p.size = t.stack;
        }
        p.stack = r.block;
        p.stack_size = t.stack;
        return kos_task_create(program(s.task), &p, &s.handle);
    }

    void Walk::release(Start& s)
    {
        for (uint16_t k = 0; k < s.line_count; k++)
        {
            close(s.lines[k], "kos_handle_close of a line", s.task);
        }
        for (uint16_t k = 0; k < s.badged_count; k++)
        {
            close(s.badged[k], "kos_handle_close of a badged copy", s.task);
        }
    }

    void Walk::failed(uint16_t i, kos_task_t handle, char const* step, int rc)
    {
        // Slain before it is reported: a console driver's failed start may still hold stdout. A
        // restart waits on the instance's watch while its members are still sweeping.
        if (handle != KOS_TASK_NONE)
        {
            check(kos_task_slay(handle), "kos_task_slay", i);
        }
        // Queued ahead of the death, which may end the system and print it then.
        TaskRecord& r = record(i);
        // Without a count the same line would come for ever.
        if (not r.failing or r.restarts_left != KOS_RESTART_ALWAYS)
        {
            report(Report::Kind::FAILED, i, step, rc);
        }
        r.failing = true;
        death(i);
        if (r.phase == Phase::WAITING)
        {
            retry_ = true;
        }
    }

    void Walk::wake()
    {
        uint32_t bits = 0u;
        kos_monotonic_t until = KOS_NEVER;
        if (retry_)
        {
            until = kos::after(RETRY_PAUSE);
        }
        int const waited = kos_notify_wait(notify_, 0xFFFFFFFFu, until, &bits);
        if (waited != -KOS_ETIMEDOUT)
        {
            check(waited, "kos_notify_wait", KOS_TABLE_NONE);
        }

        // The state says what happened and the bit only where to look: one wake may carry an
        // end, a death and a readiness, and tasks share a bit.
        bool ending = false;
        int ends_status = 0;
        for (uint16_t i = 0; i < header_->task_count; i++)
        {
            TaskRecord& r = record(i);
            if (((bits >> (i % 32u)) & 1u) == 0u)
            {
                continue;
            }
            // The bit may be another source's, and the next start then arms again.
            if (r.phase == Phase::STARTWAIT)
            {
                unpark(i);
                r.phase = Phase::WAITING;
                continue;
            }
            if (r.handle == KOS_TASK_NONE)
            {
                continue;
            }
            int status = 0;
            int const state = kos_task_state(r.handle, &status);
            if (state < 0)
            {
                Message answer;
                refused("kos_task_state", i, answer.add(state).text());
            }
            bool const ended = (state & KOS_TASK_ENDED) != 0;
            // Its work is done, or no restart is left to do it.
            if (i == ends_ and ended and (status == 0 or r.restarts_left == 0u))
            {
                ending = true;
                ends_status = status;
                continue;
            }
            if ((state & KOS_TASK_DEAD) != 0)
            {
                check(kos_task_slay(r.handle), "kos_task_slay", i);
                report(Report::Kind::RELEASED, i, nullptr, 0);
                death(i);
                continue;
            }
            // Ended and not dead: its members are stopped, and the DEAD bit follows their sweeps.
            if (ended)
            {
                r.ready = KOS_TASK_NONE;
                continue;
            }
            if ((state & KOS_TASK_READY) != 0)
            {
                r.ready = r.handle;
            }
        }

        // After every death this wake carries.
        if (ending)
        {
            end(ends_status);
        }
    }

    void Walk::death(uint16_t i)
    {
        TaskRecord& r = record(i);
        r.handle = KOS_TASK_NONE;
        r.ready = KOS_TASK_NONE;
        if (r.deaths != UINT32_MAX)
        {
            r.deaths++;
        }
        if (r.restarts_left != 0u)
        {
            if (r.restarts_left != KOS_RESTART_ALWAYS)
            {
                r.restarts_left--;
            }
            r.phase = Phase::WAITING;
        }
        else
        {
            r.phase = Phase::GONE;
        }
        write_status(i);
        tell(i);
        if (r.phase == Phase::GONE)
        {
            drop(i);
        }
        propagate();
        end_if_cancelled();
    }

    StatusFields status_of(TaskRecord const& record)
    {
        StatusFields fields;
        fields.deaths = record.deaths;
        fields.restarts_left = record.restarts_left;
        fields.state = 0u;
        if (not dead_for_good(record.phase))
        {
            fields.state = STATUS_ALIVE;
        }
        if (record.phase == Phase::DOWN)
        {
            fields.state = STATUS_DEPENDENCY_DOWN;
        }
        return fields;
    }

    void Walk::write_status(uint16_t i)
    {
        StatusFields const fields = status_of(record(i));
        for (uint16_t w = 0; w < header_->task_count; w++)
        {
            kos_table_task const& t = tasks_[w];
            for (uint16_t k = 0; k < t.watch_count; k++)
            {
                if (refs_[t.first_watch + k].task == i)
                {
                    status_write(&record(w).status[k], fields);
                }
            }
        }
    }

    void Walk::report(Report::Kind kind, uint16_t task, char const* step, int rc)
    {
        if (report_count_ == REPORTS)
        {
            flush();
        }
        Report& r = reports_[report_count_];
        r.kind = kind;
        r.task = task;
        r.rc = rc;
        r.step = step;
        report_count_++;
    }

    void Walk::flush()
    {
        for (uint16_t k = 0; k < report_count_; k++)
        {
            Report const& r = reports_[k];
            Message m;
            m.add("init: `").add(name(r.task)).add("` ");
            if (r.kind == Report::Kind::FAILED and r.step == nullptr)
            {
                m.add("failed to start: it ended with status ").add(r.rc).add(" before its first receive");
            }
            else if (r.kind == Report::Kind::FAILED)
            {
                m.add("failed to start: ").add(r.step).add(" answered ").add(r.rc);
            }
            else
            {
                m.add("is dead and released");
            }
            say(m);
        }
        report_count_ = 0;
    }

    void Walk::tell(uint16_t i)
    {
        for (uint16_t w = 0; w < header_->task_count; w++)
        {
            // It watches a device it drives itself, whose lines alone raise the bit.
            if (w == i)
            {
                continue;
            }
            kos_table_task const& t = tasks_[w];
            for (uint16_t k = 0; k < t.watch_count; k++)
            {
                if (refs_[t.first_watch + k].task != i)
                {
                    continue;
                }
                kos_cap_t copy = KOS_CAP_NONE;
                check(kos_notify_badge(record(w).notify, k, &copy), "kos_notify_badge", w);
                int const rc = kos_notify(copy);
                // A watcher that has not taken the bit yet reads every record when it does.
                if (rc != 0 and rc != -KOS_EALREADY)
                {
                    Message answer;
                    refused("kos_notify", w, answer.add(rc).text());
                }
                close(copy, "kos_handle_close of a watcher's copy", w);
            }
        }
    }

    void Walk::drop(uint16_t i)
    {
        TaskRecord& r = record(i);
        if (r.endpoint != KOS_CAP_NONE)
        {
            close(r.endpoint, "kos_handle_close of the endpoint", i);
            r.endpoint = KOS_CAP_NONE;
        }
        if (r.hold != KOS_CAP_NONE)
        {
            close(r.hold, "kos_handle_close of the hold endpoint", i);
            r.hold = KOS_CAP_NONE;
        }
        narrow_crossing(i, false);
    }

    void Walk::narrow_crossing(uint16_t i, bool restartable)
    {
        // SIGNAL stays: a task of this node that uses the crossing is delegated from this copy.
        uint32_t mask = KOS_CAP_SIGNAL | KOS_CAP_TRANSFER;
        if (restartable)
        {
            mask = mask | KOS_CAP_HANDOUT;
        }
        kos_table_task const& t = tasks_[i];
        for (uint16_t k = 0; k < t.grant_count; k++)
        {
            kos_table_grant const& g = grants_[t.first_grant + k];
            if (g.kind == KOS_GRANT_PORT and (g.flags & KOS_CAP_WAIT) != 0u)
            {
                check(kos_cap_narrow(seated_port(g.target, g.base), mask), "kos_cap_narrow of a seated port",
                      i);
            }
        }
    }

    void Walk::propagate()
    {
        // Uses point backward, so one pass in file order reaches every dependant in turn.
        for (uint16_t i = 0; i < header_->task_count; i++)
        {
            TaskRecord& r = record(i);
            if (r.phase != Phase::WAITING and r.phase != Phase::STARTWAIT)
            {
                continue;
            }
            kos_table_task const& t = tasks_[i];
            for (uint16_t k = 0; k < t.use_count; k++)
            {
                if (dead_for_good(record(refs_[t.first_use + k].task).phase))
                {
                    unpark(i);
                    r.phase = Phase::DOWN;
                    write_status(i);
                    tell(i);
                    drop(i);
                    break;
                }
            }
        }
    }

    void Walk::end_if_cancelled()
    {
        // The task `ends` names failed its last start, or a server it uses is gone: wake() and
        // start() take every other end of it.
        if (ends_ != KOS_TABLE_NONE and dead_for_good(record(ends_).phase))
        {
            end(KOS_EXIT_CANCELLED);
        }
    }

    void Walk::end(int status)
    {
        flush();
        if (console_ != KOS_TABLE_NONE)
        {
            (void)kos_console_flush(kos::after(CONSOLE_WAIT));
        }
        Message answer;
        refused("kos_shutdown", KOS_TABLE_NONE,
                answer.add(kos_shutdown(status, KOS_SHUTDOWN_HALT)).text());
    }
}
