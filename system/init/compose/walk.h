// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The init's walk over the emitted table (docs/design-m10-composition.md, "The init's walk"): what it holds
// from boot, the start of each task once the servers it uses are ready, each death and readiness
// the kernel reports, and the end of the system.

#ifndef KICKOS_SYSTEM_INIT_COMPOSE_WALK_H
#define KICKOS_SYSTEM_INIT_COMPOSE_WALK_H

#include <kickos/board_config.h> // KICKOS_MAX_SPAWN_GRANTS, KICKOS_MAX_THREAD_WINDOWS
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/init_geometry.h>
#include <kickos/sys/init_status.h>
#include <kickos/sys/table.h>

#include <stddef.h>
#include <stdint.h>

namespace kickos::init
{
    // What the walk reads of the kernel build it runs on.
    struct Build
    {
        bool translating; // each task in a space of its own, its stack block its data region
        bool sp_masked;   // every thread stack one stride, which the kernel hands out
        bool multicore;   // more than one kernel core: a line's claimer pins itself to its core
    };

    // A start's answer where it waits on its instance's watch rather than failing.
    constexpr int PARKED = 1;

    enum class Phase : uint8_t
    {
        WAITING,   // never started, or dead with a restart to come
        RUNNING,   // `handle` names its instance
        STARTWAIT, // a past incarnation in the way of its start, which `startwait` reports gone
        GONE,      // dead for good
        DOWN       // dependency-down: a server it uses is gone, so it never starts
    };

    // One task's record in the private block.
    struct TaskRecord
    {
        kos_task_t handle;  // the current instance, or KOS_TASK_NONE
        kos_task_t ready;   // the instance that last became ready and has not ended since
        kos_cap_t endpoint; // the endpoint it serves, kept with HANDOUT
        kos_cap_t hold;     // a bus service's second one, kept likewise
        kos_cap_t notify;   // a watcher's notification
        kos_cap_t startwait; // the INSTANCE watch a STARTWAIT record holds, or KOS_CAP_NONE
        void* block;        // its reserved stack or a packaged driver's ring block, or null
        StatusRecord* status; // a watcher's status block, a record per task it watches, or null
        uint16_t deaths;
        uint8_t restarts_left;
        Phase phase;
    };

    // What a watcher reads of the task `record` keeps.
    StatusFields status_of(TaskRecord const& record);

    // The private block: a record per task in table order, then one per shared region holding
    // where the region was reserved.
    union PrivateRecord
    {
        TaskRecord task;
        void* region;
        uint8_t bytes[KICKOS_INIT_PRIVATE_RECORD_SIZE];
    };
    static_assert(sizeof(PrivateRecord) == KICKOS_INIT_PRIVATE_RECORD_SIZE,
                  "a private record is the size cmake/init_geometry.cmake declares");

    class Walk
    {
    public:
        Walk(kos_table_header const* table, Build const& build);

        // Boots, then starts, waits and handles what each wake reports until the system ends.
        [[noreturn]] void run();

        // Task `i`'s table entry.
        kos_table_task const& task(uint16_t i) const;
        // Task `i`'s name, from the table's strings.
        char const* name(uint16_t i) const;
        // What every create of task `i` starts from: its name and its pins.
        kos_task_params params(uint16_t i) const;
        // The table's task count.
        uint16_t task_count() const;
        // Task `i`'s k-th grant.
        kos_table_grant const& grant(uint16_t i, uint16_t k) const;
        // Task `i`'s record in the private block, which boot reserves.
        TaskRecord& record(uint16_t i);
        // The init's notification, whose bit i%32 a watch on task i raises.
        kos_cap_t notify() const;
        // The program task `i` runs, from the table's strings.
        char const* program(uint16_t i) const;

        // Panics naming the kernel call, the task (KOS_TABLE_NONE for none) and its answer.
        [[noreturn]] void refused(char const* step, uint16_t task, char const* answer) const;
        // Refuses with `rc` unless it is 0.
        void check(int rc, char const* step, uint16_t task) const;
        // Watches task `i`'s instance `handle` into `copy`: its end, its death and, for a task
        // serving an endpoint, its readiness. kos_watch's answer.
        int watch(uint16_t i, kos_task_t handle, kos_cap_t copy);
        // After a refused start of task `i`: arms its INSTANCE watch into `copy`. PARKED with the watch
        // in the record, 0 where nothing is in the way, or the watch's refusal.
        int park(uint16_t i, kos_cap_t copy);
        // Reserves `size` bytes with kos_ram_alloc, refusing a null answer.
        void* reserve(uint32_t size, char const* step, uint16_t task) const;

    private:
        // A diagnostic line, printed once the deaths and starts of the pass that made it are
        // handled (1.6).
        struct Report
        {
            enum class Kind : uint8_t
            {
                FAILED,  // a failed start
                RELEASED // a death released
            };
            Kind kind;
            uint16_t task;
            int32_t rc;       // what the refused call answered, or the status the task ended with
            char const* step; // the refused call, null where the task ended before its first receive
        };
        static constexpr uint16_t REPORTS = 8;

        struct Start
        {
            uint16_t task;
            kos_task_t handle;
            kos_cap_t lines[KICKOS_MAX_SPAWN_GRANTS];
            uint16_t line_count;
            // The badged copies its badged uses and its watchers' signals are delegated from, in grant
            // order.
            kos_cap_t badged[KICKOS_MAX_SPAWN_GRANTS];
            uint16_t badged_count;
            char const* step; // the step that failed
        };

        void boot();
        void check_crossings(uint16_t i);
        void scan();
        bool startable(uint16_t i);
        bool serving(uint16_t i);
        void start(uint16_t i);
        // One try at creating task `i`, holding nothing of its own after: 0 with *out, or the refusal
        // of the kernel call *step.
        int attempt(uint16_t i, char const** step, kos_task_t* out);
        int take_lines(Start& s);
        // Past the create of the task that takes the console: waits on its watch, armed through `badged`,
        // until the task `handle` receives, or is dead: false, with the status it ended with. An ended task
        // is waited to its death, so its failed start is reported once the kernel has its console back.
        bool prove(uint16_t i, kos_task_t handle, kos_cap_t badged, int* status);
        // A copy for each badged use and for each task that watches what this one serves.
        int mint_copies(Start& s);
        // Whether task `i` watches a driver it runs, which it then hands signals on its own notification.
        bool watches_hosted(uint16_t i) const;
        int create(Start& s);
        void release(Start& s);
        void failed(uint16_t i, kos_task_t handle, char const* step, int rc);
        void wake();
        void unpark(uint16_t i);
        void death(uint16_t i);
        void tell(uint16_t i);
        void write_status(uint16_t i);
        void report(Report::Kind kind, uint16_t task, char const* step, int rc);
        void flush();
        void drop(uint16_t i);
        void narrow_crossing(uint16_t i, bool restartable);
        void propagate();
        void end_if_cancelled();
        [[noreturn]] void end(int status);
        void close(kos_cap_t cap, char const* step, uint16_t task);
        // A new endpoint of task `i`, narrowed to what the init keeps for life.
        kos_cap_t endpoint(uint16_t i);
        kos_table_grant const* grant_of(uint16_t i, uint8_t kind) const;

        kos_table_header const* header_;
        kos_table_task const* tasks_;
        kos_table_grant const* grants_;
        kos_table_ref const* refs_;
        kos_table_region const* regions_;
        uint16_t const* pins_;
        char const* strings_;
        Build build_;
        uint16_t ends_;
        // The task the console is handed to, a packaged driver or a program, or KOS_TABLE_NONE.
        uint16_t console_;
        kos_cap_t notify_;
        PrivateRecord* private_;
        Report reports_[REPORTS];
        uint16_t report_count_;
    };
}

#endif
