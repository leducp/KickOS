// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The KickOS syscall ABI shared by userspace stubs and the kernel dispatch table. Numbers
// are stable contract; argument packing is uintptr_t-wide.

#ifndef KICKOS_SYS_ABI_H
#define KICKOS_SYS_ABI_H

#include <iso646.h>
#include <stddef.h>
#include <stdint.h>

#include <kickos/sys/cap_index.h> // KOS_CAP_NONE, KOS_CAP_AUTHORITY, the well-known indices
#include <kickos/sys/cap_rights.h> // kos_cap_rights, kos_cap_authority
#include <kickos/sys/errno.h> // KOS_E* taxonomy: failures return -KOS_Exxx (see below)
#include <kickos/sys/exit_status.h> // KOS_EXIT_FAULT, KOS_EXIT_CANCELLED, KOS_EXIT_PANIC (generated)
#include <kickos/sys/static_assert.h> // KOS_STATIC_ASSERT

// Return-encoding contract (see errno.h). A syscall that can fail returns its error as
// -KOS_Exxx (negative); success is a non-negative byte-count / count, so the two are
// collision-free. Exceptions, all outside the scheme: ram_alloc returns a pointer, 0/NULL on
// ANY failure, cpu_clock_hz / cpu_clock_set return a u64 Hz and periph_clock_hz a u32 Hz,
// each with a 0 == cannot/unknown sentinel.

// A capability handle. 16 index bits + 16 generation bits, so a live handle spends the
// WHOLE 32-bit word and may have bit 31 set: `h < 0` is not an error test on a capability,
// and no call answers one in the word that carries its status.
typedef uint32_t kos_cap_t;

// A thread handle: 16 index bits + 16 generation bits over the THREAD pool, whose slots and
// generations are unrelated to kos_cap_t's. Both are plain 32-bit words, so the compiler
// will NOT catch a cap handle passed where a thread handle belongs; it just resolves against
// the wrong table. A slot aged past 32768 reclaims mints a handle with bit 31 set, so
// `h < 0` is not an error test here either.
typedef uint32_t kos_thread_t;

// "No thread". The thread pool never seats the all-ones index, so no generation can mint
// this word.
#define KOS_THREAD_NONE 0xFFFFFFFFu

// Bit 31 of a word the kernel waits on (a mutex's, a plain word's): a thread is or was parked
// on it, so the word's release or wake enters the kernel. A plain word's value is bits 30..0
// and a wake rewrites bit 31, so an update of the value masks to 31 bits and keeps bit 31.
#define KOS_WORD_WAITERS 0x80000000u

// A mutex is a word in the memory of the threads that share it, with no kernel object and no
// handle: bits 30..0 name its holder by the holder's lock id (an opaque value only the kernel
// decodes), 0 meaning free, and KOS_WORD_WAITERS says a thread is or was parked on it. Naturally
// aligned, in memory every sharer can write; a holder that died leaves its id, and the next taker
// answers -KOS_EOWNERDEAD. One given back as a dead holder's names no thread, and answers it again.
typedef struct kos_mutex
{
    uint32_t word;
} kos_mutex_t;
#define KOS_MUTEX_INIT {0u}

// A counting semaphore is a word in the memory of the threads that share it, with no kernel
// object and no handle: bits 30..0 hold its count, and KOS_WORD_WAITERS says a thread is or was
// parked on it. Naturally aligned, in memory every sharer can write, which a thread's stack is not
// for any other thread.
typedef struct kos_sem
{
    uint32_t word;
} kos_sem_t;
#define KOS_SEM_INIT(n) {(uint32_t)(n)}

// A condition variable is a word in the memory of the threads that share it, with no kernel
// object and no handle: bits 30..0 count its signals and broadcasts modulo 2^31, and
// KOS_WORD_WAITERS says a thread is or was parked on it. Naturally aligned, in memory every
// sharer can write. All zero is its initial state.
typedef struct kos_cond
{
    uint32_t word;
} kos_cond_t;
#define KOS_COND_INIT {0u}

// Time, each a count of nanoseconds in one int64_t, so a duration, a monotonic instant and a
// realtime instant never mix without a spelled conversion. kos_monotonic_t counts from boot, the
// epoch of std::chrono::steady_clock, and never moves with a set of the clock; kos_realtime_t
// counts from the Unix epoch, std::chrono::system_clock's, and moves with kos_realtime_set.
typedef struct
{
    int64_t ns;
} kos_duration_t;
typedef struct
{
    int64_t ns;
} kos_monotonic_t;
typedef struct
{
    int64_t ns;
} kos_realtime_t;

// The longest duration, the deadline that never comes, and the one that has always passed, each
// also as the brace form a C static initializer takes. A wait handed a passed deadline, or a
// sleep a duration of zero or less, never parks.
#define KOS_FOREVER_INIT {INT64_MAX}
#define KOS_NEVER_INIT {INT64_MAX}
#define KOS_POLL_INIT {0}
#ifdef __cplusplus
#define KOS_FOREVER (kos_duration_t KOS_FOREVER_INIT)
#define KOS_NEVER (kos_monotonic_t KOS_NEVER_INIT)
#define KOS_POLL (kos_monotonic_t KOS_POLL_INIT)
#else
#define KOS_FOREVER ((kos_duration_t)KOS_FOREVER_INIT)
#define KOS_NEVER ((kos_monotonic_t)KOS_NEVER_INIT)
#define KOS_POLL ((kos_monotonic_t)KOS_POLL_INIT)
#endif

static inline kos_duration_t kickos_duration_scaled(int64_t n, int64_t unit)
{
    kos_duration_t d;
    if (n > INT64_MAX / unit)
    {
        d.ns = INT64_MAX;
    }
    else if (n < INT64_MIN / unit)
    {
        d.ns = INT64_MIN;
    }
    else
    {
        d.ns = n * unit;
    }
    return d;
}
// Durations from a count of each unit, saturating at the int64_t range.
static inline kos_duration_t kos_ns(int64_t n)
{
    return kickos_duration_scaled(n, 1);
}
static inline kos_duration_t kos_us(int64_t n)
{
    return kickos_duration_scaled(n, 1000);
}
static inline kos_duration_t kos_ms(int64_t n)
{
    return kickos_duration_scaled(n, 1000000);
}
static inline kos_duration_t kos_s(int64_t n)
{
    return kickos_duration_scaled(n, 1000000000);
}

// `d` after `t`, saturating, so kos_after(t, KOS_FOREVER) is KOS_NEVER for any t from the clock.
static inline kos_monotonic_t kos_after(kos_monotonic_t t, kos_duration_t d)
{
    kos_monotonic_t r;
    if (d.ns > 0 and t.ns > INT64_MAX - d.ns)
    {
        r.ns = INT64_MAX;
    }
    else if (d.ns < 0 and t.ns < INT64_MIN - d.ns)
    {
        r.ns = INT64_MIN;
    }
    else
    {
        r.ns = t.ns + d.ns;
    }
    return r;
}

// `to` less `from`, saturating.
static inline kos_duration_t kos_between(kos_monotonic_t from, kos_monotonic_t to)
{
    kos_duration_t d;
    if (from.ns < 0 and to.ns > INT64_MAX + from.ns)
    {
        d.ns = INT64_MAX;
    }
    else if (from.ns > 0 and to.ns < INT64_MIN + from.ns)
    {
        d.ns = INT64_MIN;
    }
    else
    {
        d.ns = to.ns - from.ns;
    }
    return d;
}

// How a wait's limit crosses the trap: one 64-bit word in two halves (lo, hi), all ones for no
// limit, and, for the calls that name one, a kind word saying which clock it is read against.
// A deadline at or before the clock's reading is an immediate poll and never parks.
#define KOS_LIMIT_NONE UINT64_MAX
enum kos_limit_kind
{
    KOS_LIMIT_MONOTONIC = 0, // a kos_monotonic_t deadline
    KOS_LIMIT_REALTIME = 1,  // a kos_realtime_t deadline, moved by a set of the clock while it waits
    KOS_LIMIT_RELATIVE = 2   // a kos_duration_t from the kernel's clock reading at entry; sleep only
};
// The limit word for `ns` of a kos_duration_t, kos_monotonic_t or kos_realtime_t: INT64_MAX, the
// FOREVER and NEVER value, is no limit, and every negative count is 0, a poll.
static inline uint64_t kos_limit_word(int64_t ns)
{
    if (ns == INT64_MAX)
    {
        return KOS_LIMIT_NONE;
    }
    if (ns < 0)
    {
        return 0u;
    }
    return (uint64_t)ns;
}

// A task handle: 16 generation bits over a BIASED index into the task pool, whose slots are
// unrelated to either pool above. The bias is what makes the all-zero word unmintable.
typedef uint32_t kos_task_t;

// "No task": a task answer that names none, and kos_task_cores' own-task argument.
#define KOS_TASK_NONE 0u

// KOS_EXIT_FAULT, from <kickos/sys/exit_status.h>, is the exit code of a thread that a CPU fault or a
// stack pointer outside its stack ended: its task's status (kos_task_state), and the process status
// when it was the last thread live. A clean kos_exit(139) aliases it. KOS_EXIT_CANCELLED is the code a CANCELLED thread reports: the kernel ends it, so it
// never picks a code of its own. Also the status of a task whose members were all cancelled.
// KOS_EXIT_PANIC is the status of a task one of whose threads called kos_panic without
// KOS_AUTH_SYSTEM, and of one whose thread called abort().

// KOS_SYS_EXIT's scope: the calling thread (kos_exit), or its whole task (_exit, so exit(),
// abort() and a fatal signal).
#define KOS_EXIT_THREAD 0u
#define KOS_EXIT_TASK 1u

// Each line below gives a call's number and what its registers carry, in and out. What a call does,
// its refusals and their order stand on its function in <kickos/sys.h>; a call with none says it
// here. A struct or a flag further down says what its own fields refuse. An unknown number answers
// -KOS_EINVAL, and so does an unknown enum kos_limit_kind.
// A VALUE is a status and one 32-bit answer in the 64-bit result: the status in the low half, and
// where it is 0 the answer in the high half.
enum kos_syscall_nr
{
    KOS_SYS_KCONSOLE_WRITE = 1,  // (buf, len, flags) -> bytes
    KOS_SYS_YIELD = 2,           // ()
    KOS_SYS_SLEEP = 3,           // (limit lo, limit hi, enum kos_limit_kind) -> status
    KOS_SYS_THREAD_CREATE = 7,   // (kos_thread_params*, kos_thread_t* out) -> status
    KOS_SYS_EXIT = 8,            // (code, KOS_EXIT_THREAD or KOS_EXIT_TASK), no return. For the task,
                                 //   every other member is stopped as by a member's fault and `code`
                                 //   is the task's status
    KOS_SYS_IRQ_RAISE = 9,       // (irq_cap) -> status
    KOS_SYS_AMP_COUNT = 10,      // (node, enum kos_amp_count_id) -> VALUE count
    KOS_SYS_NOTIFY_CREATE = 11,  // () -> VALUE kos_cap_t
    KOS_SYS_MONOTONIC_NOW = 12,  // () -> ns (u64)
    KOS_SYS_RAM_ALLOC = 13,      // (size) -> pointer
    KOS_SYS_IRQ_CLAIM = 14,      // (line, flags) -> VALUE kos_cap_t
    KOS_SYS_NOTIFY_WAIT = 15,    // (accept mask, deadline lo, deadline hi) -> status in the low half
                                 //   and the consumed bits in the high half of the 64-bit result
    KOS_SYS_IRQ_ACK = 16,        // (irq_cap) -> status
    KOS_SYS_HANDLE_CLOSE = 17,   // (cap) -> status
    KOS_SYS_CPU_CLOCK_HZ = 22,   // () -> Hz (u64)
    KOS_SYS_MUTEX_LOCK = 24,     // (kos_mutex_t*, limit lo, limit hi, enum kos_limit_kind) -> status
    KOS_SYS_MUTEX_UNLOCK = 25,   // (kos_mutex_t*, 0, or 1 for kickos_mutex_unlock_dead) -> status
    KOS_SYS_ENDPOINT_CREATE = 26, // () -> VALUE kos_cap_t
    KOS_SYS_NOTIFY_BIND = 28,    // (notify_cap) -> status
    KOS_SYS_CONSOLE_PUBLISH = 29, // (endpoint cap, or KOS_CAP_NONE to undo one) -> status
    KOS_SYS_CPU_CLOCK_SET = 30,  // (kos_pstate_t as u32) -> Hz (u64)
    KOS_SYS_PERIPH_CLOCK_HZ = 32, // (window place) -> Hz (u32)
    KOS_SYS_PINMUX_SET = 33,     // (kos_pin_t, word) -> status
    KOS_SYS_SHUTDOWN = 36,       // (status, enum kos_shutdown_outcome) -> status, or no return
    KOS_SYS_MEM_SELF_GRANT = 37, // (base, size, kos_mem_flags) -> status
    KOS_SYS_TERMINAL_OUTCOME = 38, // (enum kos_shutdown_outcome) -> status
    KOS_SYS_PERIPH_ENABLE = 39,  // (window place) -> status
    KOS_SYS_CAP_NARROW = 40,     // (cap, mask) -> status
    KOS_SYS_PANIC = 41,          // (msg), no return
    KOS_SYS_PERIPH_REG_WRITE = 42, // (window place, offset, value, KOS_WINDOW_DEVICE or
                                 //   KOS_WINDOW_PORTS) -> status
    KOS_SYS_NOTIFY = 43,         // (notify_cap) -> status
    KOS_SYS_IRQ_DISCARD = 44,    // (irq_cap) -> status
    KOS_SYS_CALL = 46,           // (ep_cap, buf, kos_call_lens_pack(send_len, recv_cap), deadline lo,
                                 //   deadline hi) -> reply bytes or status
    KOS_SYS_NOTIFY_UNBIND = 47,  // (notify_cap) -> status
    KOS_SYS_THREAD_JOIN = 48,    // (kos_thread_t, deadline lo, deadline hi) -> VALUE the exit status
    KOS_SYS_SEND = 50,           // (cap, buf, len, deadline lo, deadline hi) -> bytes or status
    KOS_SYS_THREAD_CANCEL = 53,  // (kos_thread_t, enum kos_cancel) -> status
    KOS_SYS_TASK_SLAY = 54,      // (kos_task_t) -> status
    KOS_SYS_CALL_REG = 56,       // (ep_cap, kos_call_lens_pack(send_len, recv_cap), payload in the
                                 //   remaining argument registers) -> as KOS_SYS_CALL, the reply in
                                 //   registers too. INTERNAL: kos_call picks it on size alone. The
                                 //   trap-handler fastpath alone implements it; the generic
                                 //   dispatch answers KOS_CALL_REG_FALLBACK, the stub's cue to make
                                 //   the call again as KOS_SYS_CALL
    KOS_SYS_MEM_COUNT = 57,      // (enum kos_mem_count_id) -> VALUE count
    KOS_SYS_ASPACE_SELF = 58,    // () -> VALUE kos_cap_t
    KOS_SYS_FRAME_CREATE = 59,   // (bytes) -> VALUE kos_cap_t
    KOS_SYS_FRAME_MAP = 60,      // (frame cap, address-space cap, uintptr_t* va in-out, KOS_MEM_*)
                                 //   -> status
    KOS_SYS_FRAME_UNMAP = 61,    // (frame cap, address-space cap, virtual address) -> status
    KOS_SYS_THREAD_AFFINITY = 63, // (kos_thread_t, core mask or KOS_AFFINITY_QUERY) -> mask or status
    KOS_SYS_CORE_CURRENT = 65,   // () -> core
    KOS_SYS_TASK_CORES = 67,     // (kos_task_t) -> mask or status
    KOS_SYS_REPLY_RECV = 68,     // (reply address lo, buf, kos_call_lens_pack(reply_len, recv_cap),
                                 //   kos_reply_recv_opts* in-out, reply address hi) -> received
                                 //   bytes or status. A null opts is kos_reply
    KOS_SYS_NOTIFY_BADGE = 69,   // (source notify_cap, bit) -> VALUE kos_cap_t
    KOS_SYS_WINDOW_GET = 74,     // (index, struct kos_window* out) -> status
    KOS_SYS_TASK_STATE = 76,     // (kos_task_t) -> enum kos_task_state bits in the low half, with the
                                 //   status the task ended with in the high half where ENDED is
                                 //   set, or status
    KOS_SYS_THREAD_SET_PRIORITY = 77, // (priority) -> status
    KOS_SYS_PERIPH_DISABLE = 79, // (window place) -> status
    KOS_SYS_WITNESS_UACCESS = 80, // RESERVED for the uaccess witness (<kickos/sys/witness.h>):
                                 //   (op, uaddr, ns) -> the byte read, 0 after a write, or
                                 //   -KOS_EPERM (a caller without the whole authority word),
                                 //   -KOS_EINVAL (an unknown op, or a kernel not built for it),
                                 //   -KOS_ENOSYS (no address space to leave)
    KOS_SYS_WITNESS_REWINDS = 81, // RESERVED for the rewind witness (<kickos/sys/witness.h>): ()
                                 //   -> how many times the switcher has moved a stacked PC inside
                                 //   the user compare-and-swap's window back to its load since
                                 //   boot, or -KOS_EINVAL from a kernel not built for it
    KOS_SYS_WORD_WAIT = 82,      // (uint32_t* word, expected, limit lo, limit hi,
                                 //   enum kos_limit_kind) -> 1, 0 or status
    KOS_SYS_WORD_WAKE = 83,      // (uint32_t* word, n, units) -> waiters woken or status
    KOS_SYS_ENDPOINT_BADGE = 84, // (source endpoint cap, badge) -> VALUE kos_cap_t
    KOS_SYS_TASK_CREATE = 85,    // (declaration, struct kos_task_params*, kos_task_t* out, args,
                                 //   kos_task_args_pack(argc, size)) -> status. `args` is `size`
                                 //   bytes: argc + 1 words, the first argc each a string's offset
                                 //   in them, then the strings with their NULs
    KOS_SYS_REALTIME_NOW = 87,   // () -> ns (u64)
    KOS_SYS_REALTIME_SET = 88,   // (ns lo, ns hi) -> status
    KOS_SYS_WATCH = 89,          // (spec, source, notify_cap) -> status, or for an INSTANCE
                                 //   VALUE kos_cap_t
    KOS_SYS_PIN_TRIGGER_SET = 90, // (kos_pin_t, enum kos_pin_trigger) -> status
    KOS_SYS_DMA_GET = 91         // (window place, size, struct kos_dma_block* out) -> status
};
// The raw console write's number, refused in an app as kos_kconsole_write is (<kickos/sys.h>).
#if defined(KICKOS_APP_IMAGE)
#pragma GCC poison KOS_SYS_KCONSOLE_WRITE
#endif

// How KOS_SYS_SHUTDOWN ends the system, or KOS_SYS_TERMINAL_OUTCOME every other end. REBOOT and
// BOOTLOADER drain the kernel console and return only where the chip has no such entry, the
// system still running.
enum kos_shutdown_outcome
{
    KOS_SHUTDOWN_HALT = 0,
    KOS_SHUTDOWN_REBOOT = 1,
    KOS_SHUTDOWN_BOOTLOADER = 2
};

// KOS_SYS_KCONSOLE_WRITE's flags: the write never waits for room, and is answered -KOS_EAGAIN
// where it would.
#define KOS_KCONSOLE_NOWAIT 1u

// How KOS_SYS_THREAD_CANCEL ends a thread. A KILL is cooperative: a parked target is woken with
// -KOS_ECANCELED and the target ends at its next system call, so one that makes none is not
// reached. A SLAY is forced: the target runs no further instruction of its own and gets no
// cleanup window.
enum kos_cancel
{
    KOS_CANCEL_KILL = 0,
    KOS_CANCEL_SLAY = 1
};

// The mask KOS_SYS_THREAD_AFFINITY takes to read a thread's mask and set nothing. Bit 31 never
// names a core.
#define KOS_AFFINITY_QUERY 0x80000000u

// What KOS_SYS_TASK_STATE answers for the task a handle names, or for the caller's own.
enum kos_task_state
{
    KOS_TASK_LIVE = 1 << 0,  // it has members
    KOS_TASK_READY = 1 << 1, // a member has waited on its ready endpoint since it last emptied
    KOS_TASK_DEAD = 1 << 2,  // it is empty and every member's teardown is done: its death
    KOS_TASK_ENDED = 1 << 3  // its status is set and it takes no member; set by its death too
};

// KOS_SYS_WATCH's spec: the kind in bits 31-24, flags in 23-16 (none defined, each refused),
// the kind's events in 15-0.
enum kos_watch_kind
{
    KOS_WATCH_TASK = 1,    // source: a kos_task_t you created; events: KOS_TASK_READY, DEAD, ENDED
    KOS_WATCH_IRQ = 2,     // source: a line capability with KOS_CAP_WAIT; events: KOS_IRQ_FIRED
    KOS_WATCH_INSTANCE = 3 // source: a declaration's number (kos_instance_find); events:
                           // KOS_INSTANCE_STARTABLE
};
#define KOS_IRQ_FIRED 1u
#define KOS_INSTANCE_STARTABLE 1u

// What a pin raises its interrupt line on. The two edges are bits, and both of them is a trigger.
enum kos_pin_trigger
{
    KOS_PIN_TRIGGER_NONE = 0,
    KOS_PIN_TRIGGER_RISE = 1,
    KOS_PIN_TRIGGER_FALL = 2,
    KOS_PIN_TRIGGER_BOTH = 3,
    KOS_PIN_TRIGGER_HIGH = 4,
    KOS_PIN_TRIGGER_LOW = 8
};
#define KOS_WATCH_KIND_SHIFT 24
#define KOS_WATCH_FLAGS_SHIFT 16
#define KOS_WATCH_EVENTS_MASK 0xFFFFu

// What KOS_SYS_MEM_COUNT reads, each when the call runs.
enum kos_mem_count_id
{
    KOS_MEM_FRAMES_FREE = 0, // frames free in the pool, machine-wide
    KOS_MEM_SPACES_HELD = 1, // address spaces alive, machine-wide
    KOS_MEM_RANGES_FREE = 2, // free range slots in the caller's own task's space
    KOS_MEM_TABLES_HELD = 3  // pool frames held as translation tables, machine-wide
};

// What KOS_SYS_AMP_COUNT reads: one of a node's window counts, as that node last wrote it.
enum kos_amp_count_id
{
    KOS_AMP_COUNT_TOOK = 0,         // messages it took
    KOS_AMP_COUNT_DEPTH = 1,        // takes refused on the far head's depth
    KOS_AMP_COUNT_DEPTH_RESET = 2,  // rings resynchronised after repeated depth refusals
    KOS_AMP_COUNT_TAIL_RESET = 3,   // reply rings whose far tail it stopped believing
    KOS_AMP_COUNT_LENGTH = 4,       // slots refused on the far length
    KOS_AMP_COUNT_PORT = 5,         // slots refused on the far port
    KOS_AMP_COUNT_WRONG_CLASS = 6,  // a reply on the call ring, or the reverse
    KOS_AMP_COUNT_SENT = 7,         // messages it published
    KOS_AMP_COUNT_SEND_REFUSED = 8, // sends it refused
    KOS_AMP_COUNT_REPLY_RESERVE = 9, // calls left unread for want of a reply slot
    KOS_AMP_COUNT_SERVICED = 10,    // doorbell services that drained its inboxes
    KOS_AMP_COUNT_REPLY_DROP = 11,  // replies taken and then refused by the tag validation
    KOS_AMP_COUNT_REPLY_UNSENT = 12, // answers whose bytes were lost
    KOS_AMP_COUNT_DELIVER_FAULT = 13 // arrivals it could not put in a local thread's buffer
};

/* Slots in ONE ring of an ordered pair. */
#define KOS_AMP_RING_SLOTS 4

/* The window layer's own port, which every node mints and no node binds. Every OTHER port is
   the partition's: CONFIG_KICKOS_AMP_PORTS names which node serves which, and <kickos/amp.h> is
   how an app names the capability it was handed for one. */
enum
{
    KOS_AMP_PORT_REPLY = 1 /* a reply, routed to whatever local caller its tag names */
};

// The generic dispatch's answer for KOS_SYS_CALL_REG: retry through KOS_SYS_CALL. Outside the
// result range by construction, so it can never collide with a real answer.
#define KOS_CALL_REG_FALLBACK ((int32_t)0x80000000)

// Flags for KOS_SYS_IRQ_CLAIM. The trigger type is fixed at claim time and never changes for
// the binding's life.
enum kos_irq_claim_flags
{
    KOS_IRQ_EDGE = 0,      // default: latch-and-coalesce rearm (bare unmask)
    KOS_IRQ_LEVEL = 1 << 0 // rearm discards the latch first, then unmasks
};

// `flags` for the two calls that create a MAPPING of an arena block: KOS_SYS_MEM_SELF_GRANT
// and KOS_SYS_TASK_CREATE, for its block. They select the memory TYPE the region is committed with; access
// is always read-write and is not expressible here. An undefined bit is -KOS_EINVAL, never
// masked off.
// The flag belongs to the BLOCK: pass it identically to EVERY call that maps it, or two live
// mappings end up disagreeing about its type.
enum kos_mem_flags
{
    // Map the block Normal non-cacheable, for a block a bus master reads or writes. A chip whose
    // region descriptors carry no memory type and whose data cache sits over the arena REFUSES it
    // with -KOS_ENOTSUP; a chip with no cache in that path accepts it. A chip that TRANSLATES
    // accepts it where its page entry carries the type (armv8a, x86_64); where the entry carries
    // none (rv64) the type is the physical address's own, so it accepts it only inside a window
    // aperture the chip states and answers -KOS_ENOTSUP over RAM. The kernel's own copies into
    // and out of the block, IPC included, maintain the data cache around themselves, as a
    // translating chip's mapping does, so no line of the kernel's cacheable view of it is read in
    // place of memory or evicted over it.
    KOS_MEM_NOCACHE = 1u << 0
};
#define KOS_MEM_FLAGS_ALL (KOS_MEM_NOCACHE)

// What kos_recv_info.badge carries for a sender holding no badge, and so a badge no mint takes.
#define KOS_BADGE_NONE 0u

// A reply address: which call kos_reply answers. An opaque number, no capability: nothing holds a
// place for it and nothing is to be closed. No two calls ever have the same one.
typedef uint64_t kos_reply_t;

// "No call". A zeroed kos_recv_info names none.
#define KOS_REPLY_NONE 0ull

// Receive metadata. Receiving without it rejects calls with -KOS_ENOTSUP.
struct kos_recv_info
{
    kos_reply_t reply_to; // the call to answer, or KOS_REPLY_NONE for a plain send
    uint32_t badge;       // the badge of the capability the sender sent through, or
                          // KOS_BADGE_NONE for an unbadged one
    uint32_t rsv0;        // 0
};
KOS_STATIC_ASSERT(sizeof(struct kos_recv_info) == 16, "kos_recv_info must stay 16 bytes (ABI)");

// Receive flags; unknown bits return -KOS_EINVAL.
// KOS_RECV_NO_INFO leaves info untouched and rejects calls with -KOS_ENOTSUP.
#define KOS_RECV_NO_INFO 0x1u

// Arguments for KOS_SYS_REPLY_RECV. ep selects the receive endpoint.
// notify supplies the accepted badge bits on input and consumed bits on output, over
// whatever notification the caller is bound to. Zero accepts none; unaccepted bits remain
// pending. Restore the accepted mask before each call because the kernel overwrites it.
// With a mask accepted, the kernel writes 0 to notify before anything else is done
// (-KOS_EFAULT, nothing done, where it cannot), then writes the consumed bits over it and
// takes a bit only once written. A write of the consumed bits refused mid-call takes none:
// they stay pending, notify reads 0, and the call answers -KOS_EFAULT, or the byte count of
// a message it received.
// Every 64-bit field sits at a multiple of 8, so the layout is one on every target, RX's aligning
// to 4.
struct kos_reply_recv_opts
{
    kos_monotonic_t until;     // IN: the receive's deadline, KOS_NEVER for none
    kos_cap_t ep;              // IN: the endpoint to receive on (needs CAP_WAIT)
    uint32_t flags;            // IN: KOS_RECV_NO_INFO, or 0
    uint32_t notify;           // IN: accepted badge bits; zero accepts none
                               // OUT: consumed bits; unaccepted bits remain pending
    uint32_t rsv0;             // IN: 0, else -KOS_EINVAL
    struct kos_recv_info info; // OUT: the arrival, whole-struct
};
KOS_STATIC_ASSERT(sizeof(struct kos_reply_recv_opts) == 40,
                  "kos_reply_recv_opts must stay 40 bytes (ABI)");
KOS_STATIC_ASSERT(offsetof(struct kos_reply_recv_opts, ep) == 8,
                  "ep must sit at offset 8 (ABI)");
KOS_STATIC_ASSERT(offsetof(struct kos_reply_recv_opts, flags) == 12,
                  "flags must sit at offset 12 (ABI)");
KOS_STATIC_ASSERT(offsetof(struct kos_reply_recv_opts, notify) == 16,
                  "notify must sit at offset 16 (ABI)");
KOS_STATIC_ASSERT(offsetof(struct kos_reply_recv_opts, rsv0) == 20,
                  "rsv0 must sit at offset 20 (ABI)");
KOS_STATIC_ASSERT(offsetof(struct kos_reply_recv_opts, info) == 24,
                  "the nested kos_recv_info must sit at offset 24 (ABI)");

// Initialize receive options and clear outputs. No IRQ notifications are accepted
// by default; set notify before each call that should accept them.
static inline void kos_reply_recv_opts_init(struct kos_reply_recv_opts* o, kos_cap_t ep,
                                            uint32_t flags, kos_monotonic_t until)
{
    o->until = until;
    o->ep = ep;
    o->flags = flags;
    o->notify = 0u;
    o->rsv0 = 0u;
    o->info.reply_to = KOS_REPLY_NONE;
    o->info.badge = KOS_BADGE_NONE;
    o->info.rsv0 = 0u;
}

// P-state selector for KOS_SYS_CPU_CLOCK_SET, NOT a raw Hz: the landed Hz is the syscall's
// return value. Carried as a plain u32 in the syscall register, so the width is the stable
// ABI: append new states, never reorder.
enum kos_pstate_e
{
    KOS_PSTATE_MAX = 0, // full PLL (the boot clock: XMC 144 / K64F 120 MHz)
    KOS_PSTATE_MID,     // a reduced locked-PLL / staged point (chip rounds to nearest)
    KOS_PSTATE_LOW      // deep power saving (crystal/RC direct or a low staged point)
};
// The ABI type is the u32 and not the enum: an enum's own width is implementation-defined before
// C23 (arm-none-eabi short-enums this one to a single byte; GNURX does not), and a fixed
// underlying type is not ISO C11. A caller wanting -Wswitch exhaustiveness back switches on
// `(enum kos_pstate_e)x`.
typedef uint32_t kos_pstate_t;

// A pin of the chip, by the number its chip file gives it: KICKOS_PIN_<name> in
// <kickos/chip_limits.h>.
typedef uint32_t kos_pin_t;

// Shared payload bound: send REJECTS a len above this; recv clamps its capacity to it.
#define KOS_EP_MSG_MAX 256

// KOS_SYS_CALL packs both message lengths into ONE argument slot. Nine bits each, both being
// bounded by KOS_EP_MSG_MAX.
#define KOS_CALL_LEN_BITS 9
#define KOS_CALL_LEN_MASK ((1u << KOS_CALL_LEN_BITS) - 1u)
KOS_STATIC_ASSERT((unsigned)KOS_EP_MSG_MAX < KOS_CALL_LEN_MASK,
                  "KOS_EP_MSG_MAX must stay strictly below the packed field's saturation value");

// Saturates at the field width: a masked 512 would arrive as 0 and become a silent zero-length
// call, while a saturated 511 still trips the kernel's send_len > KOS_EP_MSG_MAX refusal.
static inline uintptr_t kos_call_len_field(size_t len)
{
    if (len > (size_t)KOS_CALL_LEN_MASK)
    {
        return (uintptr_t)KOS_CALL_LEN_MASK;
    }
    return (uintptr_t)len;
}
static inline uintptr_t kos_call_lens_pack(size_t send_len, size_t recv_cap)
{
    return (kos_call_len_field(recv_cap) << KOS_CALL_LEN_BITS) | kos_call_len_field(send_len);
}
static inline size_t kos_call_lens_send(uintptr_t packed)
{
    return (size_t)(packed & KOS_CALL_LEN_MASK);
}
static inline size_t kos_call_lens_recv(uintptr_t packed)
{
    return (size_t)((packed >> KOS_CALL_LEN_BITS) & KOS_CALL_LEN_MASK);
}

// KOS_SYS_CALL_REG's payload budget, in 32-bit words and in bytes. Five is what an rv32
// psABI leaves after (nr, ep_cap, lens) claim a0-a2; the reply comes back in a1-a5.
#define KOS_CALL_REG_WORDS 5
#define KOS_CALL_REG_BYTES (KOS_CALL_REG_WORDS * 4)

// The counting-semaphore ceiling: bits 30..0 of its word. kos_sem_init refuses an initial count
// above it with -KOS_EINVAL, and a post at it is refused with -KOS_EOVERFLOW.
#define KOS_SEM_COUNT_MAX 0x7FFFFFFF

// 64-bit ARGUMENTS are passed as two uintptr_t halves, identically on 32-bit (ARM M-class)
// and 64-bit (sim) targets: never rely on uintptr_t being 64 bits. A limit takes (lo, hi).
// On a 64-bit target an argument of a 32-bit type, a half included, fills its register
// zero-extended, or sign-extended for an int; the kernel reads its low 32 bits. The KOS_MEM_*
// flags are the exception: they are read whole, so a bit past the last flag is refused wherever it is.
// A 64-bit RESULT comes back whole in the psABI's long-long return register pair, so neither it
// nor a VALUE needs an out-pointer.
static inline uint32_t kos_u64_lo(uint64_t v)
{
    return (uint32_t)(v & 0xffffffffu);
}
static inline uint32_t kos_u64_hi(uint64_t v)
{
    return (uint32_t)(v >> 32);
}
static inline uint64_t kos_u64_join(uint32_t lo, uint32_t hi)
{
    return ((uint64_t)hi << 32) | (uint64_t)lo;
}

enum kos_policy
{
    KOS_POLICY_FIFO = 0,
    KOS_POLICY_RR = 1
};

// One entry of a spawn delegation list: hand the child a narrowed copy of the parent cap
// `source_cap`. A fresh child table has cap-gen 0, so the child's handle value EQUALS its
// index and is known a priori with no handoff.
//
// Table index of the FIRST delegated cap (i == 0) under DEFAULT placement: delegated cap
// i lands at KOS_SPAWN_DELEGATED_CAP0 + i.
#define KOS_SPAWN_DELEGATED_CAP0 KOS_CAP_FIRST_DYNAMIC
struct kos_cap_grant
{
    kos_cap_t source_cap; // a cap handle in the SPAWNING thread's table
    uint8_t rights_mask;  // subset of the source cap's rights (kos_cap_rights bits)
};

// What one window of a spawn's list reaches.
enum kos_window_kind
{
    // Device registers, R|W and never executable, inside a bus aperture the chip states, which
    // holds no RAM (-KOS_EINVAL), with one holder: overlapping a window a live thread holds, or
    // another device entry of the same list, is -KOS_EBUSY. Needs KOS_AUTH_MEMORY, and
    // KOS_AUTH_BUS_MASTER as well over a device its chip file marks `bus_master` (-KOS_EPERM).
    // Never a system call's buffer (-KOS_EFAULT). Takes no flag, and its place in the list is
    // what the kos_periph_* calls name.
    KOS_WINDOW_DEVICE = 0,
    // A block the spawner's task reserved with kos_ram_alloc, or any part on whole granules of
    // an AMP partition's user share where the spawner is in root's task (<kickos/amp.h>), at
    // the address kos_window_get answers; a list names a block in one window at most
    // (-KOS_EINVAL). The block keeps one memory type wherever it is mapped: a window asking
    // another is -KOS_EBUSY.
    KOS_WINDOW_MEMORY = 1,
    // An I/O port range, base the first port and size the count, on an arch with ports
    // (-KOS_ENOTSUP elsewhere): inside an aperture the chip states (-KOS_EINVAL), one holder as
    // for a device window, and reached by the holder's own in and out instructions.
    KOS_WINDOW_PORTS = 2
};

// A memory window's flags; a device window takes none (-KOS_EINVAL).
enum kos_window_flags
{
    KOS_WINDOW_RO = 1 << 0,      // reads only: a write faults the thread; on PMSAv8 a call
                                 // storing into the block while this thread's map is loaded
                                 // answers -KOS_EFAULT, and a receive's info so refused after
                                 // its payload landed wakes both ends -KOS_EFAULT, the message
                                 // lost
    KOS_WINDOW_UNCACHED = 1 << 1 // as KOS_MEM_NOCACHE; -KOS_ENOTSUP where the chip cannot
};

struct kos_window
{
    uintptr_t base;
    uint32_t size;
    uint8_t kind;  // enum kos_window_kind
    uint8_t flags; // enum kos_window_flags
};

// The DMA memory of a device, as kos_dma_get answers it.
struct kos_dma_block
{
    void* at;        // where the caller reaches it, uncached where the chip has a data cache
    size_t size;     // the whole block, at least what was asked
    uint64_t device; // the address to give this device
};

// Thread-creation parameters (kernel allocates TCB + stack from a static pool).
enum kos_thread_flags
{
    // The thread's end by any cause, its entry's return, kos_exit or a cancel, ends its task as a
    // fault does, the task's status KOS_EXIT_FAULT, unless the task has already ended.
    KOS_THREAD_ESSENTIAL = 1u << 0,
    // The thread starts at its creator's base priority, and `prio` is not read.
    KOS_THREAD_INHERIT_PRIO = 1u << 1
};

struct kos_thread_params
{
    void (*entry)(void* arg);
    void* arg;
    char const* name;
    uint8_t prio;
    uint8_t policy;      // enum kos_policy; any other value: -KOS_EINVAL
    uint8_t cap_count;   // number of entries in caps[]; under default placement they land
                         // at child indices 1..cap_count.
                         // Above KICKOS_MAX_SPAWN_GRANTS: -KOS_EINVAL. That bound is the
                         // spawn stager's, NOT the child table's ceiling.
    uint8_t flags;       // enum kos_thread_flags; a bit none names: -KOS_EINVAL
    // RR slice, in time the thread runs: one preempted comes back to the rest of it. 0 => none.
    // Below 0 or above UINT32_MAX nanoseconds: -KOS_EINVAL.
    kos_duration_t quantum;
    // The windows this thread holds, each its own and none its task's (0 => none), read
    // once at the spawn. More than KICKOS_MAX_THREAD_WINDOWS entries: -KOS_EINVAL.
    // A region backend refuses (-KOS_EINVAL) a child whose data, windows and stack overlap in a
    // way its MPU cannot decide as the kernel does: any overlap on ARMv8-M.
    struct kos_window const* windows;
    uint16_t window_count;
    // The thread's capability-table width; 0 => its task's declared width. Its task's CAP_SLOTS
    // budget is charged it rounded up to whole chunks. Below KOS_CAP_FIRST_DYNAMIC + cap_count:
    // -KOS_EINVAL. Past what that budget has left: -KOS_EAGAIN. Wider than any table the system
    // seats: -KOS_EINVAL.
    uint16_t cap_width;
    void* stack_base;    // caller-owned thread stack; 0 => kernel default (KICKOS_USER_STACK_SIZE).
                         // Must be a block the CALLER'S TASK reserved with kos_ram_alloc, a
                         // sibling task's included. Under translation it must ALSO be
                         // reachable in the task the child joins. App static data is neither,
                         // nor is the AMP user share: -KOS_EPERM.
                         // -KOS_EINVAL unless 16-aligned; where the thread pointer is SP masked
                         // (armv6m, armv7m, rxv3) and the image declares a thread_local, also
                         // unless it is KICKOS_TLS_STRIDE-aligned and stack_size is exactly one
                         // stride.
    uint32_t stack_size; // size of the caller stack (bytes); ignored when stack_base == 0.
                         // -KOS_EINVAL unless a multiple of 16 and at least KICKOS_MIN_STACK_SIZE
                         // plus the carve: the thread's libc state (KICKOS_REENT_CARVE) and the
                         // image's thread_local block rounded to 16.
    struct kos_cap_grant const* caps; // optional caps to delegate to the child (0 => none)
    // Optional uint16_t-aligned destination indices, parallel to caps.
    // Null or zero entries use default placement (grant i -> KOS_SPAWN_DELEGATED_CAP0 + i).
    // The reserved indices below KOS_CAP_FIRST_DYNAMIC are refused.
    // Reject duplicate destinations or indices outside the child table with EINVAL
    // before creating the thread.
    uint16_t const* cap_dest;
    // Allowed child cores. Zero selects task defaults, excluding isolated cores.
    // Explicit masks intersect the machine and task grant; isolated cores require
    // an explicit bit. No machine core returns EINVAL; no granted core returns EPERM.
    // Ignored by single-core kernels.
    uint32_t core_mask;
    // Authority bits (kos_cap_authority KOS_AUTH_*) to seat as the child's authority word;
    // 0 => none. Only a thread that already holds each bit may pass it: narrows, never
    // widens, like a cap_grant mask. A bit no authority names: -KOS_EINVAL.
    uint32_t authority;
};

// sizeof is NOT assertable here: the pointers make it width-dependent. What is
// width-independent is the PACKING, and that is the part a new field would move silently:
// prio, policy, cap_count and flags fill the word behind `name`,
// cap_width the padding behind window_count, and core_mask and authority are the two 32-bit
// words the tail carries with no padding between.
// The spawn stager copies the whole struct onto the syscall stack, so a field that grows it is
// bytes of every trap red zone.
KOS_STATIC_ASSERT(sizeof(((struct kos_thread_params*)0)->core_mask) == 4,
                  "the core mask is a 32-bit word at every ABI that carries one");
KOS_STATIC_ASSERT(sizeof(((struct kos_thread_params*)0)->authority) == 4,
                  "the authority word is 32 bits at every ABI");
KOS_STATIC_ASSERT(offsetof(struct kos_thread_params, authority)
                      == offsetof(struct kos_thread_params, core_mask) + 4,
                  "authority must sit immediately behind core_mask (ABI)");
KOS_STATIC_ASSERT(offsetof(struct kos_thread_params, cap_width)
                      == offsetof(struct kos_thread_params, window_count) + 2,
                  "cap_width must sit in the padding behind window_count (ABI)");
KOS_STATIC_ASSERT(offsetof(struct kos_thread_params, cap_count)
                      == offsetof(struct kos_thread_params, policy) + 1,
                  "cap_count must sit immediately behind policy (ABI)");
KOS_STATIC_ASSERT(offsetof(struct kos_thread_params, flags)
                      == offsetof(struct kos_thread_params, cap_count) + 1,
                  "flags must sit immediately behind cap_count (ABI)");
KOS_STATIC_ASSERT(offsetof(struct kos_thread_params, policy)
                      == offsetof(struct kos_thread_params, prio) + 1,
                  "prio, policy, cap_count and flags must share one word (ABI)");

// kos_task_create's parameters, all read at the call. The library reads `argv` and `instance`, which
// the kernel ignores.
struct kos_task_params
{
    // NULL-terminated, at most KICKOS_MAX_ARGC strings and KICKOS_ARGV_MAX bytes with their NULs,
    // copied to the entry thread's stack. NULL: the instance's name, then the `args` its
    // composition states.
    char const* const* argv;
    // A block the caller reserved, granted to every member, or NULL; `flags` its kos_mem_flags.
    void* block;
    uint32_t size;
    uint32_t flags;
    // The declared instance to start, or NULL for the lowest-numbered one the caller may start
    // that is not live.
    char const* instance;
    // Delegated into the entry thread's table and placed as kos_thread_params' are.
    struct kos_cap_grant const* caps;
    uint16_t const* cap_dest;
    // KOS_WINDOW_* windows of the entry thread, admitted as kos_thread_params' are.
    struct kos_window const* windows;
    // The pins the task holds until it, or a task that lent them, is dead, each a kos_pin_t the
    // creator's task holds and lends. A creator holding KOS_AUTH_PINS, the init, gives free pins
    // instead.
    uint16_t const* pins;
    // The entry thread's stack, as kos_thread_params' stack_base, or NULL for the kernel's.
    void* stack;
    uint32_t stack_size;
    uint16_t window_count;
    uint8_t cap_count;
    uint8_t pin_count;
};

// KOS_SYS_TASK_CREATE's argument count and the size of its argument bytes in one word.
#define KOS_TASK_ARGC_SHIFT 16
static inline uint32_t kos_task_args_pack(uint32_t argc, uint32_t size)
{
    return (argc << KOS_TASK_ARGC_SHIFT) | size;
}

// What the entry thread's argument points at, on its own stack: `argv` is the create's argument
// bytes, whose offsets the image's entry turns into addresses before anything reads them.
struct kos_task_args
{
    uintptr_t argc;
    uintptr_t decl;  // the declaration's number, its record's index in the table
    uintptr_t block; // the shared block kos_task_params named, or 0
    char* argv[];
};

#endif
