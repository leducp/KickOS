// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// budgetwit's peers, one program over every declaration but main's, each running the role its
// argv names, or its instance's name where the init starts it. A role reports to main down the
// endpoint main delegated at KOS_SPAWN_DELEGATED_CAP0, or the server's through /svc/report.

#include <kickos/apps/given.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/atomic.h>
#include <kickos/sys/errno.h>

#include <stdint.h>
#include <string.h>

#include "budgetwit.h"

namespace
{
    constexpr kos_cap_t REPORT = KOS_SPAWN_DELEGATED_CAP0;

    kos_sem_t g_never = KOS_SEM_INIT(0);

    void parked(void*)
    {
        kos_sem_wait(&g_never, KOS_NEVER);
    }

    template <class R>
    void report(kos_cap_t ep, R const& r)
    {
        (void)kos_send(ep, &r, sizeof(r), KOS_NEVER);
    }

    // A parked thread of this task, or the spawn's refusal.
    int spawn_parked(uint8_t prio)
    {
        return kos::thread::create(parked, nullptr, "parked", prio).error();
    }

    // Spawns parked threads until refused, then fills its endpoints until refused, closes one and
    // creates it again, creates a notification at the endpoint ceiling, reports and holds
    // everything until main slays the task.
    int role_hog()
    {
        Report r{};
        while (r.count < SPAWN_CAP)
        {
            int const rc = spawn_parked(PEER_PRIO);
            if (rc != 0)
            {
                r.rc = rc;
                break;
            }
            r.count++;
        }
        kos_cap_t held = KOS_CAP_NONE;
        while (r.extra < SPAWN_CAP)
        {
            kos_cap_t ep = KOS_CAP_NONE;
            int const rc = kos_endpoint_create(&ep);
            if (rc != 0)
            {
                r.rc2 = rc;
                break;
            }
            held = ep;
            r.extra++;
        }
        r.again = kos_handle_close(held);
        if (r.again == 0)
        {
            r.again = kos_endpoint_create(&held);
        }
        kos_cap_t note = KOS_CAP_NONE;
        r.notify = kos_notify_create(&note);
        report(REPORT, r);
        kos_sem_wait(&g_never, KOS_NEVER);
        return 0;
    }

    // Spawns `want` parked threads, every one of which must be seated, and reports.
    int role_all(int want)
    {
        Report r{};
        for (int i = 0; i < want; i++)
        {
            int const rc = spawn_parked(PEER_PRIO);
            if (rc != 0)
            {
                r.rc = rc;
                break;
            }
            r.count++;
        }
        report(REPORT, r);
        return 0;
    }

    // The free slots of the task's table: a notification and its copies until the table refuses,
    // all closed again; a negative code where something else refused.
    int32_t table_room()
    {
        kos_cap_t n = KOS_CAP_NONE;
        if (kos_notify_create(&n) != 0)
        {
            return -1;
        }
        kos_cap_t copies[TABLE_SLOTS];
        int32_t c = 0;
        int rc = 0;
        while (rc == 0 and c < static_cast<int32_t>(TABLE_SLOTS))
        {
            rc = kos_notify_badge(n, static_cast<uint32_t>(c) % 32u, &copies[c]);
            if (rc == 0)
            {
                c++;
            }
        }
        for (int32_t i = 0; i < c; i++)
        {
            (void)kos_handle_close(copies[i]);
        }
        (void)kos_handle_close(n);
        if (rc != -KOS_EMFILE)
        {
            return -2;
        }
        return c + 1;
    }

    // What the worker leaves open: the notification first.
    kos_cap_t g_left[TABLE_LEFT];

    void table_worker(void* arg)
    {
        TableReport* const r = static_cast<TableReport*>(arg);
        r->worker = table_room();
        (void)kos_notify_create(&g_left[0]);
        for (int i = 1; i < TABLE_LEFT; i++)
        {
            (void)kos_notify_badge(g_left[0], static_cast<uint32_t>(i), &g_left[i]);
        }
    }

    // In the task's statics: a thread's stack is its own on a region board.
    TableReport g_table;

    // One table for the entry and a worker, and what the worker opened outlives it.
    int role_table()
    {
        TableReport& r = g_table;
        r.entry = table_room();
        kos_thread_params p{};
        p.entry = table_worker;
        p.arg = &r;
        p.name = "table";
        p.prio = PEER_PRIO - 1;
        kos_thread_t t = KOS_THREAD_NONE;
        if (kos_thread_create(&p, &t) == 0)
        {
            (void)kos_thread_join(t, nullptr, kos::after(CALL_BOUND));
        }
        r.left = table_room();
        for (kos_cap_t const h : g_left)
        {
            if (kos_notify(h) == 0)
            {
                r.worked++;
            }
            (void)kos_handle_close(h);
        }
        r.closed = table_room();
        report(REPORT, r);
        return 0;
    }

    // One block of `bytes` past the RAM_BYTES budget, then 1-byte blocks until RAM_BLOCKS refuses.
    int role_ram()
    {
        Report r{};
        if (kos_ram_alloc(RAM_BYTES_BUDGET + 1u) == nullptr)
        {
            r.rc = 1;
        }
        while (r.count < SPAWN_CAP and kos_ram_alloc(1) != nullptr)
        {
            r.count++;
        }
        report(REPORT, r);
        return 0;
    }

    // Each start's one block, its whole budget: its status says whether the block was had, and
    // held nothing of the last start.
    int role_relaunch()
    {
        uint32_t* const words = static_cast<uint32_t*>(kos_ram_alloc(RELAUNCH_BLOCK));
        if (words == nullptr or kos_mem_self_grant(words, RELAUNCH_BLOCK, 0) != 0)
        {
            return 1;
        }
        for (size_t i = 0; i < RELAUNCH_BLOCK / sizeof(uint32_t); i++)
        {
            if (words[i] != 0u)
            {
                return 2;
            }
            words[i] = RELAUNCH_MARK;
        }
        return 0;
    }

    // Whether argv is the server's name, the `args` system.yaml states and a null.
    bool args_hold(int argc, char** argv)
    {
        constexpr char const* STATED[] = {"server", "server", "/dev/uart1", "", "115200",
                                          "two \"words\" \\ ?\?/7", "caf\303\251",
                                          "/svc/a_path_that_only_the_program_reads"};
        constexpr int COUNT = sizeof(STATED) / sizeof(STATED[0]);
        if (argc != COUNT or argv[argc] != nullptr)
        {
            return false;
        }
        for (int i = 0; i < argc; i++)
        {
            if (strcmp(argv[i], STATED[i]) != 0)
            {
                return false;
            }
        }
        return true;
    }

    // Each start creates an endpoint of its own and calls main with its code and whether its argv
    // held, ending once main replies. It overwrites its argv, which the next start must not see.
    int role_server(int argc, char** argv)
    {
        Report r{};
        if (args_hold(argc, argv))
        {
            r.count = 1;
        }
        for (int i = 0; i < argc; i++)
        {
            memset(argv[i], 'x', strlen(argv[i]));
            argv[i] = nullptr;
        }
        kos_cap_t own = KOS_CAP_NONE;
        r.rc = kos_endpoint_create(&own);
        (void)kos_call(kickos::apps::endpoint("/svc/report"), &r, sizeof(r), sizeof(r), KOS_NEVER);
        return 0;
    }

#if KICKOS_HAVE_ASPACE
    // The pages of the largest run the task can mint now, by halving.
    uint32_t largest_run()
    {
        uint32_t lo = 0;
        uint32_t hi = PAGER_PROBE_PAGES;
        while (lo < hi)
        {
            uint32_t const mid = (lo + hi + 1u) / 2u;
            kos_cap_t run = KOS_CAP_NONE;
            if (kos_frame_create(static_cast<size_t>(mid) * PAGE, &run) == 0)
            {
                (void)kos_handle_close(run);
                lo = mid;
            }
            else
            {
                hi = mid - 1u;
            }
        }
        return lo;
    }

    // The probe, the boundary run, a run mapped and closed, and a run mapped into main's space
    // whose minter then dies, the next incarnation probing again.
    int role_pager(bool after)
    {
        PagesReport r{};
        r.largest = largest_run();
        if (after)
        {
            report(REPORT, r);
            return 0;
        }
        kos_cap_t run = KOS_CAP_NONE;
        r.over = kos_frame_create(static_cast<size_t>(r.largest + 1u) * PAGE, &run);
        kos_cap_t self = KOS_CAP_NONE;
        uint32_t const half = r.largest / 2u;
        if (kos_aspace_self(&self) == 0 and kos_frame_create(half * PAGE, &run) == 0)
        {
            uintptr_t va = 0;
            r.mapped = kos_frame_map(run, self, &va, 0);
            (void)kos_handle_close(run);
            r.after_map = largest_run();
        }
        // Into main's space, delegated at index 1: the mapping outlives this incarnation.
        kos_cap_t const main_space = KOS_SPAWN_DELEGATED_CAP0 + 1;
        if (kos_frame_create(static_cast<size_t>(ELSEWHERE_PAGES) * PAGE, &run) == 0)
        {
            uintptr_t va = 0;
            r.elsewhere = kos_frame_map(run, main_space, &va, 0);
            (void)kos_handle_close(run);
        }
        report(REPORT, r);
        return 0;
    }

    // Two threads reserve at once, each more than half of what the budget leaves.
    kos_sem_t g_race_go = KOS_SEM_INIT(0);
    // A racer keeps its stack, and so its pages, until both have reserved.
    kos_sem_t g_race_leave = KOS_SEM_INIT(0);
    kickos::Atomic<uint32_t, kickos::Order::RELAXED> g_race_won[2] = {};
    kickos::Atomic<uint32_t, kickos::Order::RELAXED> g_race_done[2] = {};
    size_t g_race_bytes = 0;

    void racer(void* arg)
    {
        uintptr_t const i = reinterpret_cast<uintptr_t>(arg);
        kos_sem_wait(&g_race_go, KOS_NEVER);
        if (kos_ram_alloc(g_race_bytes) != nullptr)
        {
            g_race_won[i].store(1u);
        }
        g_race_done[i].store(1u);
        kos_sem_wait(&g_race_leave, KOS_NEVER);
    }

    int role_race()
    {
        PagesReport r{};
        for (int i = 0; i < 2; i++)
        {
            kos_thread_params p{};
            p.entry = racer;
            p.arg = reinterpret_cast<void*>(static_cast<uintptr_t>(i));
            p.name = "racer";
            p.prio = static_cast<uint8_t>(PEER_PRIO + i);
            kos_thread_t t = KOS_THREAD_NONE;
            (void)kos_thread_create(&p, &t);
        }
        // Probed once both racers hold their stacks.
        r.largest = largest_run();
        g_race_bytes = static_cast<size_t>(r.largest / 2u + 1u) * PAGE;
        (void)kos_sem_post(&g_race_go);
        (void)kos_sem_post(&g_race_go);
        while (g_race_done[0].load() == 0u or g_race_done[1].load() == 0u)
        {
            kos_sleep_for(kos_ms(1));
        }
        r.won = g_race_won[0].load() + g_race_won[1].load();
        (void)kos_sem_post(&g_race_leave);
        (void)kos_sem_post(&g_race_leave);
        report(REPORT, r);
        return 0;
    }
#endif

    bool is(char const* a, char const* b)
    {
        return strcmp(a, b) == 0;
    }
}

int main(int argc, char** argv)
{
    char const* role = argv[0];
    if (argc > 1)
    {
        role = argv[1];
    }
    if (is(role, "hog"))
    {
        return role_hog();
    }
    if (is(role, "all"))
    {
        return role_all(SIBLING_SPAWNS);
    }
    if (is(role, "one"))
    {
        return role_all(1);
    }
    if (is(role, "ram"))
    {
        return role_ram();
    }
    if (is(role, "table"))
    {
        return role_table();
    }
    if (is(role, "relaunch"))
    {
        return role_relaunch();
    }
    if (is(role, "server"))
    {
        return role_server(argc, argv);
    }
#if KICKOS_HAVE_ASPACE
    if (is(role, "pager"))
    {
        return role_pager(false);
    }
    if (is(role, "pager-after"))
    {
        return role_pager(true);
    }
    if (is(role, "race"))
    {
        return role_race();
    }
#endif
    return 2;
}
