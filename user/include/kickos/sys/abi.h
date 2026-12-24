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
// and every capability-MINTING call returns a status and delivers the handle through an
// out-parameter.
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

// A program handle: a capability on a program of the image table, minted by kos_program_find and
// closed with kos_handle_close.
typedef kos_cap_t kos_program_t;

// KOS_EXIT_FAULT, from <kickos/sys/exit_status.h>, is the exit code a thread killed by a CPU fault
// reports: its task's status (kos_task_state), and the process status when it was the last
// thread live. A clean kos_exit(139) aliases it. KOS_EXIT_CANCELLED is the code a CANCELLED thread
// reports: the kernel ends it, so it never picks a code of its own. Also the status of a task
// whose members were all cancelled. KOS_EXIT_PANIC is the status of a task one of whose threads
// called kos_panic without KOS_AUTH_SYSTEM, and of one whose thread called abort().

// KOS_SYS_EXIT's scope: the calling thread (kos_exit), or its whole task (_exit, so exit(),
// abort() and a fatal signal).
#define KOS_EXIT_THREAD 0u
#define KOS_EXIT_TASK 1u

enum kos_syscall_nr
{
    KOS_SYS_KCONSOLE_WRITE = 1, // (buf, len, flags)     -> bytes written, WHICH CAN BE SHORT
                                //   where the console took part or a page went away
                                //   mid-stream, or with no input byte completed -KOS_EFAULT
                                //   (bad buffer), -KOS_EBUSY (a console was published, or a
                                //   panic took the device), -KOS_ECANCELED (cancelled while
                                //   waiting), -KOS_EINVAL (a flag other than
                                //   KOS_KCONSOLE_NOWAIT) or, with KOS_KCONSOLE_NOWAIT,
                                //   -KOS_EAGAIN where it would have to wait. Waits, with no
                                //   bound, for room in the console
    KOS_SYS_YIELD = 2,          // ()                    -> 0
    KOS_SYS_SLEEP = 3,          // (limit lo, limit hi, enum kos_limit_kind) -> 0, or -KOS_EINVAL
                                //   (an unknown kind). Yields for a passed deadline or a
                                //   relative 0, never parking; KOS_LIMIT_NONE sleeps until
                                //   cancelled
    KOS_SYS_HANDLE_CLOSE = 17,  // (cap)   -> 0, -KOS_EBADF (bad cap), -KOS_EPERM (a reserved
                                //   index)
    KOS_SYS_THREAD_CREATE = 7,   // (kos_thread_params*, kos_thread_t* out) -> 0, or -KOS_E*
                                //   (EINVAL/EFAULT/EPERM/EACCES/EBADF/EBUSY/ENOMEM/EAGAIN/
                                //   EOVERFLOW/ENOTSUP). A RAM range it names, data grant,
                                //   stack or memory window, answers ENOTSUP for a memory type
                                //   this chip cannot honour, then EINVAL where no one region
                                //   descriptor names it, then EPERM, then EBUSY. Across
                                //   arguments the first refusal answers, in the order:
                                //   priority, the stack, the data grant, the windows, the
                                //   authority word, the capabilities
    KOS_SYS_EXIT = 8,           // (code, scope)         -> does not return. Ends the calling
                                //   thread (KOS_EXIT_THREAD), or with KOS_EXIT_TASK its task
                                //   as a member's fault does, every other member stopped and
                                //   code the task's status. Ends the SYSTEM when the caller is
                                //   root, which needs KOS_AUTH_SYSTEM for it and panics
                                //   without
    KOS_SYS_IRQ_RAISE = 9,      // (irq_cap) -> 0, or -KOS_EBADF (no live line), -KOS_EACCES (cap
                                //   lacks SIGNAL), -KOS_ENOTSUP (a line the controller cannot
                                //   raise from software, or a banked one)
    KOS_SYS_AMP_COUNT = 10,     // (node, enum kos_amp_count_id, uint32_t* out) -> 0, or
                                //   -KOS_EINVAL (out, a node outside the partition, an unknown
                                //   id), -KOS_EFAULT (out). AMP nodes only.
    KOS_SYS_NOTIFY_CREATE = 11, // (kos_cap_t* out) -> 0, or -KOS_E* (ENOMEM notification
                                //   pool, EMFILE caller's cap table, EAGAIN task's
                                //   notification budget, EINVAL/EFAULT out-ptr, EPERM)
    KOS_SYS_MONOTONIC_NOW = 12,     // ()  -> monotonic nanoseconds (u64, in registers; cannot fail).
                                //   Where KICKOS_CLOCK_USER is set kos_monotonic_now reads the
                                //   same counter in user mode and does not make this call
    KOS_SYS_RAM_ALLOC = 13,     // (size)                -> user-RAM ptr, or 0/NULL on ANY failure
    KOS_SYS_IRQ_CLAIM = 14,     // (line, flags, kos_cap_t* out) -> 0, or -KOS_E*: EPERM (lacks
                                //   KOS_AUTH_IRQ, or the arch dispatches the line to a kernel
                                //   vector of its own and no holder ever frees it, or above one
                                //   core the caller is not pinned to the core it runs on), EINVAL
                                //   (line/flags/out-ptr), EFAULT (out-ptr), EBUSY (line owned),
                                //   EAGAIN (line still retiring from its last holder, or the
                                //   task's binding budget), ENOMEM (binding pool), EMFILE (cap
                                //   table)
    KOS_SYS_NOTIFY_WAIT = 15,   // (accept mask, deadline lo, deadline hi) -> 0 in the low
                                //   half with the consumed bits in the high half of the 64-bit
                                //   result, or -KOS_E*: EINVAL (an empty mask), EPERM (the
                                //   caller is bound to no notification, or above one core not
                                //   pinned exactly to its lines' claim core), EAGAIN (KOS_POLL
                                //   with no bit pending), ETIMEDOUT, ECANCELED. Waits on the
                                //   notification the caller is bound to
    KOS_SYS_IRQ_ACK = 16,       // (irq_cap) -> 0, or -KOS_EBADF / -KOS_EACCES (cap lacks WAIT)
                                //   / -KOS_EINVAL (the line signals no notification) / -KOS_EPERM
                                //   (above one core, a caller not pinned to the line's claim core)
    KOS_SYS_CPU_CLOCK_HZ = 22,  // ()  -> running core clock in Hz (u64), 0 if unknown (NO KOS_E*).
                                //   On x86_64 the timestamp counter's rate, the one the kernel's
                                //   clock and kos_monotonic_now scale by
    KOS_SYS_MUTEX_LOCK = 24,    // (kos_mutex_t*, limit lo, limit hi, enum kos_limit_kind) -> 0 held;
                                //   -KOS_EOWNERDEAD held, its holder having died;
                                //   -KOS_EBUSY (KOS_POLL found it held) / -KOS_ETIMEDOUT (any
                                //   other deadline ran out, or a passed one found it held) /
                                //   -KOS_EDEADLK (the caller holds it, or its wait would close a
                                //   cycle of waits without a limit) / -KOS_ECANCELED /
                                //   -KOS_EINVAL (misaligned, not
                                //   normal memory, the AMP share, a word disagreeing with the
                                //   waiters the kernel holds, a word threads wait on with
                                //   KOS_SYS_WORD_WAIT, or a kind other than MONOTONIC or
                                //   REALTIME) /
                                //   -KOS_EFAULT (a word the caller cannot write, or one whose
                                //   page went away while it waited) NOT held. A passed deadline
                                //   is a try. kos_mutex_lock enters only on contention
    KOS_SYS_MUTEX_UNLOCK = 25,  // (kos_mutex_t*, dead) -> 0, -KOS_EPERM (caller not the holder),
                                //   -KOS_EINVAL / -KOS_EFAULT (as the lock). `dead` is 0, or 1 to
                                //   give back unrepaired what a dead holder left: the next taker,
                                //   a waiter first, answers -KOS_EOWNERDEAD too. Never the death
                                //   point of a kill: the release completes, and the kill lands
                                //   at the next entry
    KOS_SYS_ENDPOINT_CREATE = 26, // (kos_cap_t* out) -> 0, or -KOS_E* (ENOMEM endpoint pool,
                                  //   EMFILE caller's cap table, EAGAIN task's endpoint
                                  //   budget, EINVAL/EFAULT)
    KOS_SYS_NOTIFY_BIND = 28,   // (notify_cap) -> 0, or -KOS_E*: EBADF, EACCES (cap lacks
                                //   WAIT), EBUSY (another thread is bound, or the caller is
                                //   already bound to a different object), EOVERFLOW (the
                                //   object's reference count is at its ceiling)
    KOS_SYS_CPU_CLOCK_SET = 30,  // (kos_pstate_t as u32) -> landed core Hz (u64); 0 == cannot-change
    KOS_SYS_PERIPH_CLOCK_HZ = 32, // (window place) -> the branch clock in Hz (u32) of the device
                                  //   window at that place of the caller's spawn list, 0 if
                                  //   unknown or no device window there (NO KOS_E*)
    KOS_SYS_PINMUX_SET = 33,  // (kos_pin_t, word) -> 0, or the first of: -KOS_ENOSYS (a chip that
                              //   numbers no pin), -KOS_EINVAL (no such pin), -KOS_EACCES (a pin
                              //   the caller's task does not hold), -KOS_EINVAL (a function the
                              //   pin has not) or -KOS_EACCES (one of a device the task does not
                              //   hold), -KOS_EINVAL (a word the chip does not define)
    KOS_SYS_SHUTDOWN = 36,    // (status, enum kos_shutdown_outcome) -> does not return, or
                              //   -KOS_EPERM (no KOS_AUTH_SYSTEM, or KOS_AUTH_BOOTLOADER for that
                              //   outcome, or a reset asked on an AMP node that does not own it),
                              //   -KOS_EINVAL (an unknown outcome), -KOS_ENOSYS (an outcome
                              //   this chip has no entry for)
    KOS_SYS_MEM_SELF_GRANT = 37, // (base, size, kos_mem_flags) -> 0, or -KOS_E*
                              //   (EPERM/EINVAL/ENOMEM/ENOTSUP/EBUSY/EAGAIN). ENOTSUP is a
                              //   memory type this chip cannot honour; EINVAL an undefined flag
                              //   bit, or a range overlapping the caller's own regions in a way
                              //   its MPU cannot decide (any overlap on ARMv8-M); EBUSY the
                              //   range mapped elsewhere with another type; EAGAIN the page
                              //   tables the map needs, past the task's page budget.
    KOS_SYS_TERMINAL_OUTCOME = 38, // (enum kos_shutdown_outcome) -> 0, or -KOS_EPERM (no
                              //   KOS_AUTH_SYSTEM or no KOS_AUTH_BOOTLOADER, or a reset on an
                              //   AMP node that does not own it), -KOS_EINVAL (an unknown
                              //   outcome), -KOS_EALREADY (set once per boot, and set)
    KOS_SYS_PERIPH_ENABLE = 39, // (window place) -> 0, -KOS_EBADF (no device window at that
                                //   place of the caller's spawn list), -KOS_EBUSY (a block the
                                //   kernel holds), -KOS_EIO (the block never left reset),
                                //   -KOS_ENOTSUP (a block the chip cannot gate, or no backend).
                                //   Gated on the window, not on an authority bit.
    KOS_SYS_CAP_NARROW = 40,   // (cap, mask) -> 0, -KOS_EBADF (the caller holds no authority
                               //   to give up, or the cap names nothing), -KOS_EPERM (a
                               //   reserved index). Intersects the
                               //   authority word, or any cap's rights. UNGATED by authority.
    KOS_SYS_PANIC = 41,        // (msg) -> does not return. Ends the system for root and for
                               //   a holder of KOS_AUTH_SYSTEM; ends the caller's task with
                               //   KOS_EXIT_PANIC otherwise. msg is copied into kernel
                               //   memory bounded + byte-checked; a message the kernel
                               //   cannot read is replaced, never dereferenced.
    KOS_SYS_PERIPH_REG_WRITE = 42, // (window place, offset, value) -> 0, -KOS_EBADF (no device
                               //   window at that place of the caller's spawn list), -KOS_EINVAL
                               //   (a misaligned offset, or a word not whole inside the
                               //   window), -KOS_EPERM (a register off
                               //   this chip's allowlist, or a value bit outside its mask),
                               //   -KOS_EIO (a block clock gated or held in reset),
                               //   -KOS_ENOTSUP (no backend). Gated on the window, not on an
                               //   authority bit.
    KOS_SYS_NOTIFY = 43,       // (notify_cap) -> 0, -KOS_EALREADY (this capability's badge bit
                               //    was already set and the raise had no effect), or
                               //    -KOS_EBADF/-KOS_EACCES (missing SIGNAL). Raises the bit
                               //    without touching any controller.
    KOS_SYS_IRQ_DISCARD = 44,  // (irq_cap) -> 0, or -KOS_EBADF / -KOS_EACCES (cap lacks WAIT)
                               //   / -KOS_EPERM (above one core, a caller not pinned to the
                               //   line's claim core).
                               //   Drops whatever the controller has latched for the line.
                               //   Neither masks nor unmasks.
    KOS_SYS_CALL = 46,         // (ep_cap, buf, kos_call_lens_pack(send_len, recv_cap),
                               //   deadline lo, deadline hi) -> reply bytes (>= 0), or -KOS_E*
                               //   (EINVAL/EFAULT/
                               //   EBADF/EACCES/ENOTSUP, ECONNREFUSED the endpoint dead
                               //   for good, and nothing was sent, EPIPE the
                               //   server died holding the request, EMFILE the SERVER's cap
                               //   table has no slot for the reply cap, EAGAIN KOS_POLL and
                               //   nothing was sent, ETIMEDOUT no reply came in time).
                               //   KOS_LIMIT_NONE waits forever
    KOS_SYS_NOTIFY_UNBIND = 47, // (notify_cap) -> 0, or -KOS_E*: EBADF, EACCES (cap lacks
                               //   WAIT), EPERM (the caller is not the bound thread). Unconsumed
                               //   bits are LEFT pending for the next server.
    KOS_SYS_THREAD_JOIN = 48,  // (kos_thread_t, deadline lo, deadline hi) -> 0 (the target is gone,
                               //   INCLUDING a target that had already exited),
                               //   -KOS_EBUSY (KOS_POLL, still running), -KOS_ETIMEDOUT,
                               //   -KOS_ECANCELED (the CALLER was cancelled
                               //   while waiting), -KOS_EBADF (never allocated / reclaimed
                               //   under this handle), -KOS_EPERM (another task's thread
                               //   the caller did not spawn), -KOS_EDEADLK (naming yourself).
    KOS_SYS_SEND = 50,         // (cap, buf, len, deadline lo, deadline hi) -> bytes transferred,
                               //   or -KOS_E*:
                               //   EINVAL (len above KOS_EP_MSG_MAX, rejected and never
                               //   clamped), EFAULT (bad buffer), EBADF/EACCES (bad cap / no
                               //   SIGNAL right), ECONNREFUSED (the endpoint dead for good,
                               //   no WAIT or HANDOUT holder left, at once or on waking when
                               //   it dies), EAGAIN (KOS_POLL wherever the send would wait,
                               //   which a far send always does); nothing sent. ETIMEDOUT
                               //   where any other deadline passed with no receiver taking it,
                               //   at once for a passed one, which never parks.
                               //   KOS_LIMIT_NONE parks until a receiver takes it.
                               //   EFAULT also answers a
                               //   rendezvous copy refused at either end, and the receiver's
                               //   info refused after the payload landed, the message lost
                               //   (sys.h)
    KOS_SYS_THREAD_CANCEL = 53, // (kos_thread_t, enum kos_cancel) -> 0 (the cancel raised, never
                               //    waiting), -KOS_EBADF (bad, stale or exited handle),
                               //    -KOS_EPERM (different parent), -KOS_EINVAL (self, idle, or an
                               //    unknown kind)
    KOS_SYS_TASK_SLAY = 54,    // (kos_task_t) -> 0 (every live member stopped, never waiting;
                               //   the creator's hold goes at the death, so the handle names
                               //   nothing afterwards), -KOS_EBADF (never
                               //   created / freed under this handle / an idle or root task, which is
                               //   unnameable), -KOS_EPERM (the caller did not create it).
    KOS_SYS_CALL_REG = 56,     // (ep_cap, kos_call_lens_pack(send_len, recv_cap), payload in
                               //   the remaining argument registers) -> as KOS_SYS_CALL, with
                               //   the reply delivered in registers too. INTERNAL:
                               //   kos_call selects it on size alone. Implemented
                               //   ONLY in the trap-handler fastpath; the generic dispatch
                               //   answers KOS_CALL_REG_FALLBACK, the stub's cue to re-issue
                               //   as KOS_SYS_CALL.
    KOS_SYS_MEM_COUNT = 57,    // (enum kos_mem_count_id, uint32_t* out) -> 0, or -KOS_EPERM (no
                               //   AUTH_MEMORY), -KOS_EINVAL (out, an unknown id, or
                               //   KOS_MEM_RANGES_FREE with no address space), -KOS_EFAULT
                               //   (out). Translating boards only.
    KOS_SYS_ASPACE_SELF = 58,  // (kos_cap_t* out) -> 0, or -KOS_EINVAL (out), -KOS_EFAULT
                               //   (out), -KOS_EMFILE (cap table). Translating boards only.
    KOS_SYS_FRAME_CREATE = 59, // (bytes, kos_cap_t* out) -> 0, or -KOS_EPERM (no
                               //   AUTH_MEMORY), -KOS_EINVAL (out, a caller with no address
                               //   space, bytes 0 or past a run), -KOS_EFAULT (out), -KOS_EAGAIN
                               //   (the task's run budget), -KOS_ENOMEM (the run pool, or no
                               //   cleared run that long), -KOS_EMFILE (cap table). Translating
                               //   boards only.
    KOS_SYS_FRAME_MAP = 60,    // (frame cap, address-space cap, uintptr_t* va, KOS_MEM_*)
                               //   -> 0 with *va where the run was mapped, or -KOS_EPERM
                               //   without AUTH_MEMORY, -KOS_EINVAL (a null or misaligned va,
                               //   an address off a page boundary, an undefined flag),
                               //   -KOS_EFAULT (va), -KOS_EBADF on a cap that does not
                               //   resolve, -KOS_ENOMEM when the space cannot take the range
                               //   there, -KOS_EBUSY while another mapping of the run carries
                               //   another memory type, -KOS_ENOTSUP for a memory type the
                               //   chip cannot honour over the run's frames, -KOS_EAGAIN when
                               //   the page tables the map needs pass the page budget of the
                               //   space's task. *va 0 maps at the run's own address.
    KOS_SYS_FRAME_UNMAP = 61,  // (frame cap, address-space cap, virtual address) -> 0, or
                               //    -KOS_EBADF for an invalid cap, -KOS_EINVAL for a nontranslating space,
                               //    -KOS_EPERM for a range not mapped through KOS_SYS_FRAME_MAP,
                               //    -KOS_EBUSY while its map is unfinished, -KOS_ENOMEM when the
                               //    backend refuses the unmap.
                               //    Receivers using the unmapped range are woken with -KOS_EFAULT.
    KOS_SYS_THREAD_AFFINITY = 63, // (kos_thread_t, core mask or KOS_AFFINITY_QUERY) -> the mask the
                               //   thread now runs on (>= 0), or -KOS_EPERM (no allowed core or
                               //   another task's thread), -KOS_EINVAL (nonzero mask with no
                               //   machine core), -KOS_EBADF (bad or exited handle). Zero selects
                               //   the task default; a nonzero mask intersects the machine and
                               //   task grant and may include isolated cores; KOS_AFFINITY_QUERY
                               //   sets nothing. Above one kernel core only: the stub answers
                               //   -KOS_ENOSYS without trapping.
    KOS_SYS_CORE_CURRENT = 65, // () -> the kernel core the caller ran on; cannot fail. Above
                               //   one kernel core only: the stub answers 0 without trapping.
                               //   On armv8a and x86_64 kos_core_current reads a register the
                               //   kernel seats per core and does not make this call
    KOS_SYS_TASK_CORES = 67,   // (kos_task_t, KOS_TASK_NONE for the caller's) -> the task's core
                               //   grant, or -KOS_EBADF, -KOS_EPERM (a task the caller did not
                               //   create). Above one kernel core only, as above.
    KOS_SYS_REPLY_RECV = 68,   // (reply_cap, buf, kos_call_lens_pack(reply_len, recv_cap),
                               //   kos_reply_recv_opts* in-out) -> received bytes, or
                               //   -KOS_ENOTIFY (a notification and no message), -KOS_EINVAL,
                               //   -KOS_EFAULT, -KOS_EPERM, -KOS_EACCES, -KOS_EBADF,
                               //   -KOS_ESRCH, -KOS_EMFILE, -KOS_ENOTSUP, -KOS_EPIPE,
                               //   -KOS_EAGAIN (KOS_POLL with nothing to receive),
                               //   -KOS_ETIMEDOUT, -KOS_ECANCELED. A null opts replies and
                               //   receives nothing: 0, or -KOS_EBADF (bad / non-reply cap),
                               //   -KOS_ESRCH (stale caller), -KOS_EFAULT (bad buffer)
    KOS_SYS_NOTIFY_BADGE = 69, // (source notify_cap, bit, kos_cap_t* out) -> 0, or -KOS_E*:
                               //   EBADF, EINVAL (bit at or above 32, or a bad out-ptr),
                               //   EFAULT (out-ptr), EACCES (a badged source cannot mint),
                               //   EMFILE (caller's cap table), EOVERFLOW (the object's
                               //   reference count). MINTS a second name for the same object,
                               //   badged with `bit` and carrying the source's rights.
    KOS_SYS_WINDOW_GET = 74,   // (index, struct kos_window* out) -> 0 with *out the index-th
                               //   window of the caller's spawn list, its base where the caller
                               //   reaches it, or -KOS_EFAULT (out: null, misaligned or
                               //   unwritable), -KOS_EBADF (no window at that index).
    KOS_SYS_PORT_REG_WRITE = 75, // (window place, offset, value) -> 0, or -KOS_EBADF (no port
                               //   window at that place of the caller's spawn list), -KOS_EINVAL
                               //   (an offset past the window, a port the chip does not keep
                               //   for this write, a value outside its mask or past a byte),
                               //   -KOS_ENOSYS (an arch with no ports).
    KOS_SYS_TASK_STATE = 76,   // (kos_task_t, KOS_TASK_NONE for the caller's, int* status or
                               //   NULL) -> enum kos_task_state bits,
                               //   with *status the status the task ended with where ENDED is
                               //   set and status is not NULL, or -KOS_EBADF (stale task),
                               //   -KOS_EPERM (not the creator), -KOS_EINVAL / -KOS_EFAULT
                               //   (status).
    KOS_SYS_THREAD_SET_PRIORITY = 77, // (priority) -> 0, or -KOS_EINVAL (outside
                               //   KICKOS_PRIO_MIN to KICKOS_PRIO_MAX), -KOS_EPERM (above the
                               //   calling task's priority ceiling). The caller's OWN base
                               //   priority; an inherited boost above it stays.
    KOS_SYS_PERIPH_DISABLE = 79, // (window place) -> 0, -KOS_EBADF (no device window at that
                                //   place of the caller's spawn list), -KOS_EBUSY (a block the
                                //   kernel holds), -KOS_EIO (a block that would not stop),
                                //   -KOS_ENOTSUP (a block the chip cannot gate).
                                //   KOS_SYS_PERIPH_ENABLE's undo, gated the same way
    KOS_SYS_WITNESS_UACCESS = 80, // RESERVED for the uaccess witness (<kickos/sys/witness.h>):
                                //   (op, uaddr, ns) -> the byte read, 0 after a write, or
                                //   -KOS_EPERM (a caller without the whole authority word),
                                //   -KOS_EINVAL (an unknown op), -KOS_ENOSYS (no address space
                                //   to leave). Any kernel not built for the witness answers
                                //   -KOS_EINVAL, as for an unknown number
    KOS_SYS_WITNESS_REWINDS = 81, // RESERVED for the rewind witness (<kickos/sys/witness.h>):
                                //   () -> how many times the switcher has moved a stacked PC
                                //   inside the user compare-and-swap's window back to its load
                                //   since boot. Any kernel not built for the witness answers
                                //   -KOS_EINVAL
    KOS_SYS_WORD_WAIT = 82,     // (uint32_t* word, expected, limit lo, limit hi,
                                //   enum kos_limit_kind) -> 1 woken with a unit, 0 woken
                                //   without one, -KOS_EAGAIN (the word is not `expected`,
                                //   nothing parked), -KOS_ETIMEDOUT (at once for a passed
                                //   deadline),
                                //   -KOS_ECANCELED, -KOS_EFAULT (a word the caller cannot write,
                                //   or whose reach it lost while parked), -KOS_EINVAL
                                //   (misaligned, not normal memory, the AMP share, a word threads
                                //   wait on as a mutex, or a kind other than MONOTONIC or
                                //   REALTIME). A plain word: no owner, no priority inheritance
    KOS_SYS_WORD_WAKE = 83,     // (uint32_t* word, n, units) -> k, the waiters woken: the
                                //   min(n, parked) highest, FIFO among equals, the first
                                //   min(units, k) handed a unit (their wait answers 1). Units no
                                //   waiter takes are added to bits 30..0, only once no waiter is
                                //   left, and KOS_WORD_WAITERS is cleared when none is. Refused
                                //   with nothing done: -KOS_EINVAL (units > n, or as the wait),
                                //   -KOS_EFAULT, and -KOS_EOVERFLOW (the count would carry out
                                //   of bit 30). Never a death point of a cancel
    KOS_SYS_ENDPOINT_BADGE = 84, // (source endpoint cap, badge, kos_cap_t* out) -> 0, or -KOS_E*:
                                //   EINVAL (badge KOS_BADGE_NONE, or a bad out-ptr), EFAULT
                                //   (out-ptr), EBADF, EACCES (the source lacks SIGNAL or HANDOUT,
                                //   as every badged copy does), EMFILE (caller's cap table),
                                //   EOVERFLOW (the
                                //   endpoint's reference count). MINTS a copy carrying `badge`,
                                //   with the source's SIGNAL and TRANSFER and nothing else
    KOS_SYS_TASK_CREATE = 85,   // (kos_program_t, struct kos_task_params*, kos_task_t* out) -> 0,
                                //   or -KOS_E*: EFAULT (the params, a string, the vector or the
                                //   out-pointer), EBADF (no program handle), ENOENT (no declared
                                //   instance of that name), EPERM (no KOS_AUTH_TASKS, an `init`
                                //   instance and a caller other than the init, a declared
                                //   authority bit, ceiling or core the caller does not hold, a
                                //   declared device without KOS_AUTH_MEMORY, line without
                                //   KOS_AUTH_IRQ or console without KOS_AUTH_CONSOLE, a line the
                                //   kernel owns, or the block, stack and windows as
                                //   KOS_SYS_THREAD_CREATE), EBUSY (the named instance is live, a
                                //   declared line or window held, a pin the init gives held, the
                                //   console handing over, or the block mapped elsewhere with
                                //   another memory type), ENOMEM
                                //   (every instance the caller may start is live, or a pool
                                //   full), EINVAL (a pin the chip has not, the params, the pins
                                //   or the vector misaligned, argv past KICKOS_ARGV_MAX bytes or
                                //   KICKOS_MAX_ARGC strings, a ready endpoint or a lines'
                                //   notification missing from the caps, windows passed to a
                                //   packaged driver's declaration, more windows than
                                //   KICKOS_MAX_THREAD_WINDOWS (the caller's, or a declaration's
                                //   device windows), or the rest as a spawn),
                                //   EAGAIN (the last incarnation ended and not yet dead, a
                                //   declared line still retiring from its last holder, an IRQ
                                //   binding the last incarnation released still retiring; or as
                                //   KOS_SYS_THREAD_CREATE), EACCES (a pin the creator's task does
                                //   not hold, or as KOS_SYS_THREAD_CREATE), ENOSYS (pins on a chip
                                //   that numbers none), EOVERFLOW, ENOTSUP and EMFILE
                                //   as KOS_SYS_THREAD_CREATE. Never waits: a KOS_WATCH_INSTANCE
                                //   watch reports when the instance can start again. A packaged
                                //   driver's declaration publishes its console through the
                                //   creator's capability at `ready`, which keeps WAIT, then claims
                                //   its lines for the entry thread, bound to the notification at
                                //   `notify`, and seats its device windows on it. Starts the
                                //   instance's entry thread. With no instance named and none
                                //   startable, the refusal <kickos/sys.h> states.
    KOS_SYS_PROGRAM_FIND = 86,  // (char const* name, kos_program_t* out) -> 0, or -KOS_E*:
                                //   ENOENT (no program of that name), EFAULT (the name or the
                                //   out-pointer), EINVAL (a name past KICKOS_ARGV_MAX), EMFILE
                                //   (caller's cap table). MINTS a program capability with
                                //   TRANSFER
    KOS_SYS_REALTIME_NOW = 87,  // () -> Unix-epoch nanoseconds (u64, in registers; cannot
                                //   fail): the monotonic clock plus the offset the last
                                //   KOS_SYS_REALTIME_SET stored, none before it
    KOS_SYS_REALTIME_SET = 88,  // (ns_lo, ns_hi) -> 0, or -KOS_EPERM (no KOS_AUTH_REALTIME).
                                //   The realtime clock reads ns from now on
    KOS_SYS_WATCH = 89          // (spec, source, notify_cap, arg,
                                //   kos_cap_t* out) -> 0, or -KOS_E*, the first that applies in
                                //   this order: EINVAL and EFAULT (INSTANCE: the out-pointer null
                                //   or misaligned, or unwritable), EINVAL (kind 0 or unknown, an
                                //   event bit the kind does not define, a flag bit, arg not 0 for
                                //   TASK or IRQ, arg 0 or events 0 for INSTANCE, a TASK disarm
                                //   naming a notification), EBADF (a stale task, a capability
                                //   naming nothing of the kind), EPERM (TASK: not the creator;
                                //   INSTANCE: no KOS_AUTH_TASKS), EFAULT and EINVAL (INSTANCE: the
                                //   name unreadable, or past KICKOS_ARGV_MAX), ENOENT (INSTANCE:
                                //   no such instance in that program), EPERM (INSTANCE: a create
                                //   of it would be refused the caller's admission, or a
                                //   declaration that starts once has started), EINVAL (TASK:
                                //   READY of a task whose declaration names no ready endpoint),
                                //   EACCES (IRQ: the line's capability lacks WAIT), ENOTSUP (IRQ:
                                //   a disarm), EBUSY (IRQ: the line already signals something),
                                //   EALREADY (INSTANCE: nothing is in the way of a create, and
                                //   nothing is armed), EBADF and EACCES (the notification: no such
                                //   capability, or it lacks SIGNAL), EPERM (IRQ: the notification
                                //   carries a line claimed on another core), EAGAIN (IRQ: a
                                //   holding task's notification budget), EOVERFLOW (the
                                //   notification's reference count), EMFILE (INSTANCE: the
                                //   caller's capability table). Raises notify_cap's badge bit on
                                //   each event asked. TASK (kos_task_t): replaces the task's one
                                //   watch, raises at once for an event already reported, events 0
                                //   with KOS_CAP_NONE disarms. IRQ (line capability): ONE-WAY and
                                //   once per line, holding a reference on the notification. TASK
                                //   and IRQ never read `out`. INSTANCE (program capability, arg
                                //   the instance's name): raised ONCE, when no past incarnation is
                                //   in the way of a create any more; MINTS the watch capability at
                                //   `out`, holding a reference on the notification, whose close
                                //   disarms it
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
    KOS_TASK_LIVE = 1 << 0,    // it has members
    KOS_TASK_READY = 1 << 1,   // a member has waited on its ready endpoint since it last emptied
    KOS_TASK_DEAD = 1 << 2,    // it is empty and every member's teardown is done: its death
    KOS_TASK_ENDED = 1 << 3,   // its status is set and it takes no member; set by its death too
    KOS_TASK_ORPHANED = 1 << 4 // no creator holds it: the thread that created it died, or none did
};

// KOS_SYS_WATCH's spec: the kind in bits 31-24, flags in 23-16 (none defined, each refused),
// the kind's events in 15-0.
enum kos_watch_kind
{
    KOS_WATCH_TASK = 1,    // source: a kos_task_t you created; events: KOS_TASK_READY, DEAD, ENDED
    KOS_WATCH_IRQ = 2,     // source: a line capability with KOS_CAP_WAIT; events: KOS_IRQ_FIRED
    KOS_WATCH_INSTANCE = 3 // source: a kos_program_t; arg: the instance's name; events:
                           // KOS_INSTANCE_STARTABLE
};
#define KOS_IRQ_FIRED 1u
#define KOS_INSTANCE_STARTABLE 1u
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

/* Slots in ONE ring of an ordered pair. The reply-record band the thread pool reserves is sized
   by it, so a second spelling would size that band against a ring the window does not have. */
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

// Receive metadata: 8 bytes, aligned to 4. Plain sends have KOS_CAP_NONE;
// calls supply a one-shot reply cap that the receiver must reply to or close.
// Receiving without metadata rejects calls with -KOS_ENOTSUP.
struct kos_recv_info
{
    uint32_t badge;      // the badge of the capability the sender sent through, or
                         // KOS_BADGE_NONE for an unbadged one
    kos_cap_t reply_cap; // KOS_CAP_NONE for a plain send; else a one-shot CAP_REPLY handle
                         // in the receiver's table. Test it against KOS_CAP_NONE: a live
                         // reply cap can have bit 31 set, so no sign test works.
};
KOS_STATIC_ASSERT(sizeof(struct kos_recv_info) == 8, "kos_recv_info must stay 8 bytes (ABI)");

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
// The deadline leads so the layout is one on every target, RX's int64_t aligning to 4.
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
KOS_STATIC_ASSERT(sizeof(struct kos_reply_recv_opts) == 32,
                  "kos_reply_recv_opts must stay 32 bytes (ABI)");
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
    o->info.badge = 0u;
    o->info.reply_cap = KOS_CAP_NONE;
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
// zero-extended, or sign-extended for an int. Any other word is refused -KOS_EINVAL, but by
// KOS_SYS_EXIT and KOS_SYS_CPU_CLOCK_SET, which have no refusal and narrow it.
// A 64-bit RESULT comes back whole in the psABI's long-long return register pair, so it
// needs no out-pointer.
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
    // RR slice; 0 => none. Below 0 or above UINT32_MAX nanoseconds: -KOS_EINVAL.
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

// kos_task_create's parameters. Each pointer is read once, at the call.
struct kos_task_params
{
    // NULL-terminated, at most KICKOS_MAX_ARGC strings and KICKOS_ARGV_MAX bytes with their NULs,
    // copied to the entry thread's stack. NULL: { the instance's name, NULL }.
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

// What the entry thread's argument points at, on its own stack: argv[argc] is NULL and the
// strings follow the vector.
struct kos_task_args
{
    uintptr_t argc;
    uintptr_t decl;  // the declaration's index in its image
    uintptr_t block; // the shared block kos_task_params named, or 0
    char* argv[];
};

#endif
