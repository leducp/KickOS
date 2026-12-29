// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The layout of the table a composition is emitted as (docs/design-m10-composition.md, "The
// emitted table"): a header, then task[], grant[], ref[], region[] and pin[] in that
// order with no gap between them, then the string pool, then each task's `args`. A string is an offset into the pool, an
// index or a count is 16 bits, KOS_TABLE_NONE standing for none, and a pin is its kos_pin_t in 16
// bits.

#ifndef KICKOS_SYS_TABLE_H
#define KICKOS_SYS_TABLE_H

#include <iso646.h> // and / or / not are macros in C, not keywords
#include <stddef.h>
#include <stdint.h>

#include <kickos/sys/static_assert.h> // KOS_STATIC_ASSERT
#include <kickos/sys/table_version.h> // KICKOS_TABLE_VERSION (generated)

#ifdef __cplusplus
extern "C"
{
#endif

#define KOS_TABLE_MAGIC 0x54534F4Bu
#define KOS_TABLE_NONE 0xFFFFu

// kos_table_header.flags
enum kos_table_flags
{
    KOS_TABLE_ENDS_TASK = 1 << 0 // the system ends when task `ends_task` returns
};

// kos_table_task.flags
enum kos_table_task_flags
{
    // The task that takes the console, a packaged driver or a program: the init hands it over ahead of the
    // create, and drains it before the system ends. With ON_REQUEST its creator hands it over.
    KOS_TABLE_TASK_CONSOLE = 1 << 0,
    // A packaged driver whose ring block is uncached: the init self-grants it KOS_MEM_NOCACHE.
    KOS_TABLE_TASK_BLOCK_UNCACHED = 1 << 1,
    // Started by a creator with kos_task_create, never by the init.
    KOS_TABLE_TASK_ON_REQUEST = 1 << 2,
    // A packaged driver that runs as threads of task `host`, whose entry brings it up before the
    // task's own; the init never starts it and the image declares no task for it.
    KOS_TABLE_TASK_HOSTED = 1 << 3,
    // A program's task: its entry is the program's main, entry.program.
    KOS_TABLE_TASK_PROGRAM = 1 << 4
};

// kos_table_grant.kind
enum kos_grant_kind
{
    KOS_GRANT_ENDPOINT_SERVE = 0,
    KOS_GRANT_ENDPOINT_USE = 1,
    KOS_GRANT_NOTIFICATION = 2,
    KOS_GRANT_WINDOW = 3,
    KOS_GRANT_PORTS = 4,
    KOS_GRANT_REGION = 5,
    KOS_GRANT_LINE = 6,
    KOS_GRANT_STATUS = 7, // /init/status: the init's status block, read-only, for a watcher
    // An /amp crossing: `flags` is KOS_CAP_WAIT to serve it or KOS_CAP_SIGNAL to use it, `base` its
    // port and `target` the node the partition list names its server.
    KOS_GRANT_PORT = 8,
    // The endpoint the hosted driver `target` serves, delegated to its host at `cap_slot`.
    KOS_GRANT_ENDPOINT_HOSTED = 9,
    // For the server of an endpoint task `target` watches: a signal on that task's /init/events,
    // `badge` naming the bit, plus one (kos_grant_watcher).
    KOS_GRANT_WATCHER = 10,
    // The second endpoint of a bus service, on which it takes the requests of a transaction: its server's,
    // a client's under the badge of its use, and that of the hosted driver `target`, for its host.
    KOS_GRANT_HOLD_SERVE = 11,
    KOS_GRANT_HOLD_USE = 12,
    KOS_GRANT_HOLD_HOSTED = 13
};

// kos_table_region.flags, beside KOS_MEM_NOCACHE
enum kos_table_region_flags
{
    // In the partition's user share at `offset`, which the init maps and never reserves.
    KOS_TABLE_REGION_PARTITION = 1 << 7
};

struct kos_driver_start;
struct kos_table_task;

// The entry the init passes each task, which its lookups take.
typedef struct kos_table_task kos_self_t;

// A line of a driver instance: its number at the interrupt controller, and its index among its
// device's lines, which a device routing its events onto one of them is programmed with.
struct kos_driver_line
{
    uint16_t number;
    uint16_t index;
};

// What a driver thread past the barrier starts with, written by the bring-up.
struct kos_driver_launch
{
    void (*entry)(void*);
    void* arg;
    void* latch;
};

// One instance of a packaged driver, emitted beside the table into the image that runs it.
struct kos_driver_instance
{
    int (*start)(struct kos_driver_start const* start);
    struct kos_table_task const* task; // its table record: priority, ceiling, core, authority
    char const* name;   // the task's name, which a descriptor thread naming none takes
    char const* device; // its window's /raw path, null for none
    // A slot per thread of its driver past the barrier, in zeroed memory of the image; null for
    // a driver with no barrier.
    struct kos_driver_launch* launch;
    uint16_t window;      // the place of its register window in the spawn list of the thread that
                          // drives it, KOS_TABLE_NONE for none
    struct kos_driver_line lines[3]; // its lines by role
    uint8_t line_count;
    uint8_t console; // 1 where it takes the console, 0 where it serves another device
    // The tasks that watch its endpoint: thread 0 holds a signal for each, past its descriptor's
    // capabilities. Bit i of `readers` and of `writers`: watcher i holds `read`, and `write`.
    uint8_t watchers;
    uint16_t readers;
    uint16_t writers;
};

// A task's entry, a program's main or a packaged driver's instance, as `driver` says.
union kos_table_entry
{
    struct kos_driver_instance const* driver;
    int (*program)(int argc, char** argv);
    uint64_t width;
};

struct kos_table_header
{
    uint32_t magic;
    uint16_t version;
    uint16_t flags; // enum kos_table_flags
    uint16_t ends_task;
    uint16_t task_count;
    uint16_t grant_count;
    uint16_t ref_count;
    uint16_t region_count;
    uint16_t pin_count;
    uint32_t strings_size;
    uint8_t init_priority; // the priority the init lowers itself to, its first act
    uint8_t rsv0[7];
};

struct kos_table_task
{
    uint32_t name;
    uint32_t block; // a packaged driver's ring block in bytes, 0 for none or for user code
    union kos_table_entry entry;
    uint16_t driver; // catalogue index, or KOS_TABLE_NONE for user code
    uint8_t ceiling; // the highest priority the task's threads may take, at least `priority`
    uint8_t cap_width; // its declaration's capability-table width, 0 for a hosted driver
    uint32_t stack;
    uint8_t priority;
    uint8_t restart_max;
    uint16_t flags; // enum kos_table_task_flags
    uint32_t core_mask;
    uint32_t authority; // KOS_AUTH_* bits
    uint16_t first_grant;
    uint16_t grant_count;
    uint16_t cap_grant_count;
    uint16_t first_use; // ref[]: the tasks whose endpoints it uses
    uint16_t use_count;
    uint16_t first_watch; // ref[]: the tasks it watches
    uint16_t watch_count;
    uint16_t host; // a hosted driver's host task, or KOS_TABLE_NONE
    // The program it runs, a string, as its composition names it: a program, `main` for the
    // executable's own, or a packaged driver.
    uint32_t program;
    uint16_t first_pin; // pin[]: the pins the init gives it, its hosted drivers' among them
    uint16_t pin_count;
    uint32_t args; // its struct kos_table_args, in bytes from the header, or 0 for its name alone
};

// The argv of a task whose composition states `args`, its name first, as KOS_SYS_TASK_CREATE takes
// one: kos_task_args_pack's word, then each string's offset from `argv`, a zero, and the strings.
struct kos_table_args
{
    uintptr_t lens;
    uintptr_t argv[];
};

struct kos_table_grant
{
    uint8_t kind; // enum kos_grant_kind
    // KOS_WINDOW_RO and KOS_WINDOW_UNCACHED, a line's KOS_IRQ_LEVEL, or a port grant's KOS_CAP_WAIT or
    // KOS_CAP_SIGNAL
    uint8_t flags;
    uint16_t cap_slot; // KOS_SPAWN_DELEGATED_CAP0 + i, or KOS_TABLE_NONE
    uint32_t name;
    uint32_t path;
    uint16_t target; // the served endpoint's task, or the region
    uint16_t window; // a window-kind grant's place in its holder's spawn list, or KOS_TABLE_NONE
    uint64_t base; // a window's PHYSICAL base, or a port range's first port
    uint32_t size; // bytes, or ports
    uint16_t line_index;
    uint16_t line;
    // What the init mints its copy with: the badge of an endpoint use or a hold use, or KOS_BADGE_NONE. For a watcher, and
    // for a line whose device its holder watches, the bit of /init/events it raises, plus one; 0 for none.
    uint32_t badge;
    uint32_t rsv0;
};

struct kos_table_ref
{
    uint16_t task;
    uint16_t rsv0;
};

struct kos_table_region
{
    uint32_t name;
    uint32_t size;
    uint32_t offset; // a partition region's offset in the partition's user share, else 0
    uint8_t flags; // KOS_MEM_NOCACHE and KOS_TABLE_REGION_PARTITION
    uint8_t rsv0[3];
};

// The table's pin[] array and, after it, its string pool.
static inline uint16_t const* kos_table_pins(struct kos_table_header const* h)
{
    return (uint16_t const*)((char const*)(h + 1) + h->task_count * sizeof(struct kos_table_task)
                             + h->grant_count * sizeof(struct kos_table_grant)
                             + h->ref_count * sizeof(struct kos_table_ref)
                             + h->region_count * sizeof(struct kos_table_region));
}

static inline char const* kos_table_strings(struct kos_table_header const* h)
{
    return (char const*)(kos_table_pins(h) + h->pin_count);
}

// The emitted table, defined by the composition's system target.
extern struct kos_table_header const* const kickos_table;

// Defined beside the table, one per system target. KickOS::kernel requires it at the link, so an
// image linking no system target fails naming it, and one linking two defines it twice.
extern char const kickos_link_one_system_target;

KOS_STATIC_ASSERT(sizeof(union kos_table_entry) == 8, "the entry is eight bytes (table layout)");

KOS_STATIC_ASSERT(sizeof(struct kos_table_header) == 32, "the header is 32 bytes (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_header, magic) == 0, "header.magic (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_header, version) == 4, "header.version (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_header, flags) == 6, "header.flags (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_header, ends_task) == 8,
                  "header.ends_task (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_header, task_count) == 10,
                  "header.task_count (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_header, grant_count) == 12,
                  "header.grant_count (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_header, ref_count) == 14,
                  "header.ref_count (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_header, region_count) == 16,
                  "header.region_count (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_header, pin_count) == 18,
                  "header.pin_count (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_header, strings_size) == 20,
                  "header.strings_size (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_header, init_priority) == 24,
                  "header.init_priority (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_header, rsv0) == 25, "header.rsv0 (table layout)");

KOS_STATIC_ASSERT(sizeof(struct kos_table_task) == 64, "a task is 64 bytes (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_task, name) == 0, "task.name (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_task, block) == 4, "task.block (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_task, entry) == 8, "task.entry (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_task, driver) == 16, "task.driver (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_task, ceiling) == 18, "task.ceiling (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_task, cap_width) == 19, "task.cap_width (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_task, stack) == 20, "task.stack (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_task, priority) == 24, "task.priority (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_task, restart_max) == 25,
                  "task.restart_max (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_task, flags) == 26, "task.flags (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_task, core_mask) == 28,
                  "task.core_mask (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_task, authority) == 32,
                  "task.authority (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_task, first_grant) == 36,
                  "task.first_grant (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_task, grant_count) == 38,
                  "task.grant_count (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_task, cap_grant_count) == 40,
                  "task.cap_grant_count (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_task, first_use) == 42,
                  "task.first_use (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_task, use_count) == 44,
                  "task.use_count (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_task, first_watch) == 46,
                  "task.first_watch (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_task, watch_count) == 48,
                  "task.watch_count (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_task, host) == 50, "task.host (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_task, program) == 52, "task.program (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_task, first_pin) == 56,
                  "task.first_pin (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_task, pin_count) == 58,
                  "task.pin_count (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_task, args) == 60, "task.args (table layout)");

KOS_STATIC_ASSERT(sizeof(struct kos_table_grant) == 40, "a grant is 40 bytes (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_grant, kind) == 0, "grant.kind (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_grant, flags) == 1, "grant.flags (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_grant, cap_slot) == 2, "grant.cap_slot (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_grant, name) == 4, "grant.name (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_grant, path) == 8, "grant.path (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_grant, target) == 12, "grant.target (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_grant, window) == 14, "grant.window (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_grant, base) == 16, "grant.base (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_grant, size) == 24, "grant.size (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_grant, line_index) == 28,
                  "grant.line_index (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_grant, line) == 30, "grant.line (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_grant, badge) == 32, "grant.badge (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_grant, rsv0) == 36, "grant.rsv0 (table layout)");

KOS_STATIC_ASSERT(sizeof(struct kos_table_ref) == 4, "a ref is 4 bytes (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_ref, task) == 0, "ref.task (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_ref, rsv0) == 2, "ref.rsv0 (table layout)");

KOS_STATIC_ASSERT(sizeof(struct kos_table_region) == 16, "a region is 16 bytes (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_region, name) == 0, "region.name (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_region, size) == 4, "region.size (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_region, offset) == 8, "region.offset (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_region, flags) == 12, "region.flags (table layout)");
KOS_STATIC_ASSERT(offsetof(struct kos_table_region, rsv0) == 13, "region.rsv0 (table layout)");

#ifdef __cplusplus
}
#endif

#endif
