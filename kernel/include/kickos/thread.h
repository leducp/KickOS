// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#ifndef KICKOS_THREAD_H
#define KICKOS_THREAD_H

#include <stdint.h>
#include <stddef.h>

#include <kickos/arch/arch.h>
#include <kickos/cap.h>
#include <kickos/config.h>
#include <kickos/endpoint.h> // EP_SERVED_NONE
#include <kickos/list.h>
#include <kickos/lock_id.h>
#include <kickos/mpuset.h>
#include <kickos/pools.h>
#include <kickos/notify.h> // KOS_NOTIFY_UNBOUND, and the Notification the wait edge names
#include <kickos/slotpool.h> // the handle codec, slot_index_of
#include <kickos/task.h>

#include <kickos/sys/abi.h> // KOS_THREAD_NONE, KOS_AMP_RING_SLOTS

// The partition's width, which the reply-record band below is sized by. A standalone TU has no
// board config, and one node is the width at which no record crosses a kernel boundary.
#ifndef KICKOS_AMP_NODES
#define KICKOS_AMP_NODES 1
#endif
#include <kickos/sys/atomic.h>
#include <kickos/held.h>

namespace kickos
{
    struct Endpoint;   // kickos/endpoint.h
    struct Notification; // kickos/notify.h
    struct WordRecord; // kickos/word_record.h
    struct Task;       // kickos/task.h

    enum class ThreadState : uint8_t
    {
        INACTIVE, // not yet added
        READY,    // on a ready list
        RUNNING,
        BLOCKED,  // parked: on a wait queue, on the timer delta list, or on neither
        EXITED,
#if KICKOS_KERNEL_CORES > 1
        // Runnable and on no ready structure: staged toward queue_core, which alone links it.
        HANDED
#endif
    };

    enum class Policy : uint8_t
    {
        FIFO,
        RR
    };

    // A thread is CALL_NONE unless it is mid-kos_call: CALL_SEND_WAIT while parked on an
    // endpoint's send_waiters before a receiver has taken its request, CALL_REPLY_WAIT while
    // parked queue-less waiting for the reply. Zero == CALL_NONE, so the thread_create kmemset
    // leaves a fresh TCB call-idle.
    enum CallState : uint8_t
    {
        CALL_NONE = 0,
        CALL_SEND_WAIT,
        CALL_REPLY_WAIT
    };

    // What a parked thread waits for, and the object owning the list it is on. Set at every park
    // and cleared at every unpark: a cancel dispatches on it, and a mis-tagged park unwinds the
    // wrong list. WAIT_JOIN, WAIT_CONSOLE and WAIT_EP_FAR_SEND are on no list at all, so the tag
    // is the only thing that finds them.
    enum WaitKind : uint8_t
    {
        WAIT_NONE = 0,
        WAIT_MUTEX,     // wait_obj: the word's PI WordRecord. The PI chain-walk edge.
        WAIT_NOTIFY, // wait_obj: the Notification; one bound waiter, no queue
        WAIT_EP_SEND,   // wait_obj: the Endpoint; on its send_waiters
        WAIT_EP_RECV,   // wait_obj: the Endpoint; on its recv_waiters
        WAIT_EP_REPLY,  // wait_obj: the SERVER thread; queue-less on its reply_waiters
        // wait_obj: none; queue-less on no list at all. No server thread exists to name, the
        // receiver being in another kernel, and ipc.far_node tells which. The endpoint is not
        // named: a publish may free a standard output under a writer waiting here.
        WAIT_EP_FAR_REPLY,
        // wait_obj: none; queue-less on no list at all, waiting for a slot of lane ipc.far_lane of
        // the call ring toward ipc.far_node. Nothing is published yet.
        WAIT_EP_FAR_SEND,
        WAIT_SLEEP,     // wait_obj: none; on the timer delta list
        WAIT_JOIN,      // wait_obj: the TARGET thread; queue-less on no list at all
        WAIT_CONSOLE,    // wait_obj: none; queue-less, a user kernel console write waiting to offer again
        WAIT_WORD,       // wait_obj: the word's PLAIN WordRecord; on its waiters
    };

    // Has this thread been asked to die, and how. Zero == CANCEL_NONE, so the thread_create
    // kmemset leaves a fresh TCB un-cancelled. Test against CANCEL_NONE and never for one kind:
    // the death point (kernel/syscall/syscall.cc) and the re-block refusal (park_cancel_pending,
    // at each park site) are total over the non-zero values.
    enum CancelKind : uint8_t
    {
        CANCEL_NONE = 0,
        CANCEL_KILL = 1, // cooperative: dies at its next syscall entry, keeps its window
        // Its resume is claimed: from its next switch-in it executes no further unprivileged
        // instruction, switch_to rebuilding the incoming context before arch_switch. A victim
        // running on a core is taken off it by that core's next pass.
        CANCEL_SLAY = 2
    };

    // What a thread's exit, by any cause, does to its task.
    enum TaskRole : uint8_t
    {
        TASK_ROLE_MEMBER = 0, // nothing
        // The first member a non-member seats: the task ends with its code.
        TASK_ROLE_ENTRY = 1,
        // KOS_THREAD_ESSENTIAL: the task ends as a fault ends it.
        TASK_ROLE_ESSENTIAL = 2
    };

    struct Thread;

    // Thread::state. BLOCKED is written by park_queueless alone, which only a ParkToken
    // reaches (sync.h): a park that skipped park_cancel_pending would strand a thread cancelled
    // after its syscall entry.
    class ThreadStateCell
    {
    public:
        // Pure, or `s == A or s == B` stops folding into one range test and the branch
        // layout moves.
        [[gnu::pure]] operator ThreadState() const
        {
            return v_;
        }

        template <ThreadState V>
        void to()
        {
            static_assert(V != ThreadState::BLOCKED, "BLOCKED is park_queueless's to write");
            v_ = V;
        }

    private:
        friend uint32_t park_queueless(Thread* c, WaitKind kind, void* obj, Held held);

        void block()
        {
            v_ = ThreadState::BLOCKED;
        }

        ThreadState v_ = ThreadState::INACTIVE;
    };

    // Kernel-owned bounded copy of a thread name (never aliases a user pointer).
    constexpr size_t KICKOS_THREAD_NAME_MAX = 16;

    // Per-Kernel monotonic thread identity (telemetry). idle is created first, so
    // idle == KICKOS_TID_IDLE; KICKOS_TID_NONE is the never-assigned "no thread" sentinel.
    // trace::TRACE_NO_THREAD aliases KICKOS_TID_NONE and ktrace.cc static_asserts the two
    // stay equal.
    constexpr uint16_t KICKOS_TID_NONE = 0xFFFF;
    constexpr uint16_t KICKOS_TID_IDLE = 0;

    struct Thread
    {
        // Every member below needs an initialiser holding exactly the value .bss zeroing gives
        // it, or the implicit default constructor stops being constexpr and the constinit idle
        // TCB and Kernel (kmain.cc, instance.cc) stop compiling.
        arch_context ctx{}; // saved machine context (opaque)

        // ready-list XOR wait-queue XOR reply-donor membership (shared node; see list.h)
        ListNode link;
        // The wait queue we are parked on, or nullptr. Null does not mean "not parked": a
        // WAIT_EP_REPLY caller is parked queue-less, and wait_kind below is its only edge.
        List* wait_queue = nullptr;

        // timer delta-list membership (singly linked, sorted by deadline); separate
        // from `link` so a timed wait can be on the timer list and a wait queue at once.
        Thread* tnext = nullptr;

        // Where uint64_t aligns to 8 this is the padding word before deadline_ns; moving it
        // grows every TCB. Advanced by switch_to for the incoming thread, read by
        // wq_confirm_resume on the thread itself; the RELEASE/ACQUIRE pair publishes what the
        // waker wrote under the block lock.
        Atomic<uint32_t, Order::ACQUIRE | Order::RELEASE> switch_count = 0;

#if KICKOS_LIBC_REENT
        // This thread's struct _reent: the base of its stack, or libc's shared state for idle.
        // Where libc reads one word, switch_book stores it there; nothing in the kernel
        // dereferences it. It is the second half of the pad before deadline_ns; anywhere below
        // costs 8.
        void* reent = nullptr;
#endif

        uint64_t deadline_ns = 0;
        uint8_t on_timer : 1 = 0;
        // deadline_ns is a realtime deadline, which a set of the wall clock moves.
        uint8_t timer_wall : 1 = 0;
        // Printed a whole fault record, which its exit is to end (krecord_close). Here for the spare
        // bit, written as the two above under IrqLock.
        uint8_t console_kept : 1 = 0;

        // Assigned in thread_create (KICKOS_TID_* above); 0 is idle-only after wrap.
        uint16_t id = 0;

        char name[KICKOS_THREAD_NAME_MAX] = {};
        uint8_t prio = 0;      // Effective priority. Sole writer is sched::set_prio. Above one
                               // core a ready list is keyed on rq_prio instead.
        uint8_t base_prio = 0; // assignment anchor; PI raises `prio` above it, never below
        Policy policy = Policy::FIFO;
        ThreadStateCell state;
        bool privileged = false;
        // Set where a slay claim rebuilds the context, or at the top of exit_current, and never
        // cleared: this thread is on its way into its own capability teardown. `state` cannot
        // serve as the marker, the sweep releasing IrqLock between chunks. Gates the
        // cross-thread reply mint and the wake-during-teardown switch deferral, which is
        // priority-conditional: sched::wake admits a strictly higher peer.
        bool dying = false;
        // Count of CAP_IRQ entries in this thread's table; cap_teardown's pre-pass is the only
        // reader and releases nothing at zero. Fits the padding before quantum_ns; moving it
        // grows every TCB.
        uint8_t cap_irq_live = 0;
        // A TaskRole, set at spawn: whether this thread's exit ends its group (task_end).
        uint8_t task_role = 0;

#if KICKOS_KERNEL_CORES > 1
        // Allowed cores: one bit pins the thread, multiple bits allow migration.
        // Always nonempty and within task_core_set(task) for a live thread.
        // Spawn validates through sched_admit_mask; zero at the ABI selects task defaults.
        // A task grant cannot narrow once it has members. A zero field means an unused slot.
        uint32_t affinity = 0;
        // The core whose ready structure holds this thread, its home, or the core a HANDED
        // thread is staged toward. `affinity` says where a thread may run, this says where its
        // scheduler state lives, and placement keeps it there unless the placement invariant
        // moves it; the two coincide only when the mask is one bit. Written by the scheduler's
        // publish alone (sched.cc), inside `affinity` when written. While blocked it names the
        // core the thread parked on, whose delta list holds its deadline: a write must follow
        // the deadline's removal.
        uint8_t queue_core = 0;
        // The priority the linking core keyed this thread's ready list on. `prio` runs ahead of
        // it while a request to that core is in flight.
        uint8_t rq_prio = 0;
        // Whether a RESEAT entry naming this pool slot is in some ring. It belongs to the SLOT,
        // so a zeroing for the next occupant keeps it: such an entry may outlive the previous
        // occupant in a ring.
        uint8_t reseat_owed = 0;
        // Set where exit_current leaves its task's space, ahead of its task_release, and never
        // cleared: a switch back in seats the boot root. Not `dying`, which a slay claim sets
        // while the stub's ustack_free still owes the space.
        bool left_space = false;
        static_assert(KICKOS_KERNEL_CORES <= 32,
                      "a core set is a 32-bit mask, as the doorbell's core mask is "
                      "(arch_ipi_send) and as an AMP node mask is (kickos/ampwindow.h). "
                      "Widen all three together or a mask silently truncates");
#endif

        // Round-robin: quantum_ns == 0 means no slicing (pure FIFO within prio).
        uint32_t quantum_ns = 0;
        // The notification this thread is bound to, by generational handle biased by one, so
        // the zero a fresh TCB carries means none (kickos/notify.h says why zero and not -1).
        // Written under IrqLock.
        int32_t notify_bound = KOS_NOTIFY_UNBOUND;
        // CapAuthority (AUTH_*) bits, read by cap_check_authority without IrqLock (cap.h), so it
        // stays one aligned word: seated before the thread first runs, then only narrowed. It
        // takes the padding before slice_deadline_ns wherever uint64_t aligns to 8; RXv3 pays
        // its four bytes.
        uint32_t authority = 0;
        uint64_t slice_deadline_ns = 0;

        void* stack_base = nullptr;
        size_t stack_size = 0;
        // stack_base was demand-allocated by the kernel and must be harvested onto the free
        // list when this slot is reclaimed. A caller-owned stack is never harvested.
        bool kstack_owned = false;
        // Cancellation request (KOS_SYS_THREAD_CANCEL), a CancelKind. One-way: set by the
        // killer, never cleared, honoured at the target's own death point, its next syscall
        // entry. CANCEL_SLAY is the exception: its claim is a switch into the target, so it
        // reaches a thread that never re-enters the kernel (thread_slay_claim_pending).
        uint8_t cancel_kind = CANCEL_NONE;
        // Who may cancel this thread: the kill tag of the thread that spawned it, or
        // KILL_TAG_NONE, which is 0 (ThreadPool is declared below this struct). It is the whole
        // of the kill gate and must never alias; see kill_tag_of and the orphaning in
        // ThreadPool::reclaim.
        uint16_t spawner_tag = 0;
        // ThreadPool::lock_id_for at create, 0 outside the pool (idle).
        uint32_t lock_id = 0;
        // kstack_owned, cancel_kind and spawner_tag fit the padding before `task`, and lock_id
        // too on a 64-bit target; moving them grows every TCB.

        // The task this thread belongs to, owner of the memory domain the group shares. That
        // domain's regions are copied into `mpu` below at create, plus this thread's own private
        // regions, its stack and any DEV window it asked for. Keep it a pointer: an index beside
        // it would land past the saturated padding above and cost 8 bytes on every 32-bit TCB.
        Task* task = nullptr;
        MpuSet mpu;

        intptr_t wait_result = 0; // wake-status channel (mutex: 0 / -KOS_EOWNERDEAD;
                                  // endpoint: byte count >= 0, or -KOS_EPIPE); the waker
                                  // writes it before sched::wake, the sleeper reads it
                                  // after wq_block returns. Timed wait shares it.

        // Valid ONLY while this thread is parked on an endpoint waitq (send_waiters /
        // recv_waiters), or as WAIT_EP_FAR_SEND. The arriving peer reads it privileged under the
        // lock to copy into or out of this thread's buffer, which was bound-checked at park entry.
        // As WAIT_EP_FAR_REPLY it names the far call's slot and holds no buffer.
        struct IpcDesc
        {
            union
            {
                uintptr_t buf;        // this thread's own message buffer (already bound-checked)
                uintptr_t far_ticket; // WAIT_EP_FAR_SEND: its place in the order of the parks
                uintptr_t far_at;     // WAIT_EP_FAR_REPLY: the index its call was published at
            };
            union
            {
                size_t len;      // sender: bytes to send; receiver: buffer capacity
                size_t far_node; // WAIT_EP_FAR_SEND and _REPLY: the node of that call ring
            };
            union
            {
                uintptr_t badge_out; // receiver: where to store the badge (0 => none)
                uint32_t badge;      // sender: the badge of the capability it sends through
                uint32_t far_lane;   // WAIT_EP_FAR_SEND and _REPLY: the lane of that ring
            };
        };
        IpcDesc ipc = {};

        // Valid while parked in a kos_call. call_rx_cap is the reply capacity in place; call_seq
        // is bumped per call and its low 8 bits ride the minted reply cap as the one-shot
        // late-reply ABA guard. Written by the caller before parking and by the popper/replier
        // under IrqLock, single-writer at every stage.
        size_t call_rx_cap = 0;
        uint16_t call_seq = 0;
        // One bitfield byte, and it has to stay one: the four bytes here are saturated against
        // `wait_obj`'s alignment, so a separate byte for a flag would cost every TCB four.
        // CallState spends two bits; the console's flags take spare ones without growing any TCB.
        uint8_t call_state : 2 = CALL_NONE;
        // Set only by the trap-handler IPC fastpath, which parks a caller with no kernel
        // continuation: nothing reads wait_result on that thread's behalf, so the switch that
        // resumes it stores the result into the saved frame. Cleared there, by the one writer.
        uint8_t call_frame_parked : 1 = 0;
        // Inside the kernel console's chip-writer bracket in thread context, which a slay can end
        // before its leave (kconsole_slain). Written under IrqLock by the thread itself.
        uint8_t console_writing : 1 = 0;
        // Inside its own fault record, from the record's first line to krecord_close or the slay
        // (kconsole_slain): the record holds the console line ahead of every other thread's.
        // Written under IrqLock by the thread itself.
        uint8_t console_record : 1 = 0;
        // Slain by kickos_fault_contain_wild_stack, so its slay exit announces it. Written once,
        // under IrqLock, while the thread runs nowhere.
        uint8_t wild_stack_contained : 1 = 0;
        // Its fault was taken inside an exception entry it caused and recorded there, so its slay
        // claim (thread_slay_claim_pending) is owed and its slay exit is the fault exit. Written
        // once, under IrqLock, by the fault handler on its own core.
        uint8_t fault_deferred : 1 = 0;
        // Parked on send_waiters by a send or call on KOS_CAP_STDOUT, not on a capability of its
        // own. Written before that park, under IrqLock.
        uint8_t sent_to_stdout : 1 = 0;
        WaitKind wait_kind = WAIT_NONE;
#if KICKOS_AMP_NODE
        // The amp hold this thread must land or give back, biased by one so a fresh TCB holds
        // none. Written by the doorbell service while the thread is parked and by the thread
        // alone afterwards; every exit gives it back (cap_teardown), a slain thread never
        // reaching the receive or call that would have landed it.
        uint32_t far_hold = 0;
#endif

        // The object the wait edge names, valid only for the kinds that document one.
        // Read it through the accessors below and never raw: an untagged cast is how a
        // mis-tagged park reaches the wrong type.
        void* wait_obj = nullptr;
        // While parked on a user word, the address this thread named it by: a death hands the
        // word over through it, and a call removing this thread's reach of it ends the wait.
        uintptr_t wait_va = 0;
        // Head of the mutex records this thread OWNS, linked through WordRecord::next_held;
        // thread_effective_prio scans it. Touched only under IrqLock at the mutex
        // block/unblock sites.
        WordRecord* held_list = nullptr;

        // Callers parked in CALL_REPLY_WAIT on a reply cap THIS thread holds: one entry per live
        // CAP_REPLY in its table, linked through the caller's own `link`. The donor enumeration
        // for thread_effective_prio. The reply, close and teardown arms all empty it, so a dying
        // server never strands a donor.
        HeadList reply_waiters;

        // Its task's member list (task_member_join), and its spawner slot's `children`. `reclaim`
        // holds its capability run on its task's run list from the attach to the end of its
        // sweep (task_run_join), then the slot on the thread pool's reclaimable list while it is
        // EXITED (ThreadPool::retire).
        ListNode member;
        ListNode reclaim;
        ListNode child;
        // The threads this slot's occupant spawned, through their `child`.
        HeadList children;

        // Per-THREAD capability table (cap.h): its slot's directory row, null for idle. The run
        // is reserved from the slab by the CALLER before thread_create, so an exhausted slab
        // fails the spawn instead of leaving a half-built thread. Every scan site must be
        // bounded by thread_cap_capacity: capacities differ per thread and 0 is legal.
        CapEntry** caps = nullptr;
        // Head of the run's free-slot list (cap.h), a slot index biased by one. KCAP_FREE_NONE
        // is 0, so the thread_create kmemset leaves it EMPTY and not "slot 0": a thread whose
        // list was never threaded refuses every mint.
        uint16_t cap_free_head = KCAP_FREE_NONE;
        // This thread's addressable capacity, 0 when it holds no run: root's the init's width,
        // another's its task's declared width or the one its spawn asked, so no reader may assume
        // one.
        uint16_t cap_width = 0;
        // Live inbound CAP_REPLY entries, bounded by KICKOS_CAP_REPLY_MAX. Keep the uint16_t
        // group CONTIGUOUS after `caps`.
        uint16_t cap_reply_live = 0;
        // Endpoints where ep->server == this thread, chained through Endpoint::next_served
        // (endpoint.h). The SEND_WAIT donor enumeration for thread_effective_prio, which runs
        // interrupt-masked and may walk neither the capability table nor the endpoint pool.
        // EP_SERVED_NONE is 0, so the thread_create kmemset leaves it empty.
        uint16_t served_head = EP_SERVED_NONE;

        // The one teardown writer for the edge wq_block and park_queueless establish. All
        // three go unconditionally: a partial clear leaves the tag and the queue disagreeing
        // about where this thread is parked. A caller's own unlink must run BEFORE this, since
        // the unlink reads wait_queue.
        void clear_wait_edge()
        {
            wait_queue = nullptr;
            wait_kind = WAIT_NONE;
            wait_obj = nullptr;
        }

        // The wait edge, narrowed to one kind each. TOTAL: every other kind answers
        // nullptr, which is what terminates the PI chain walk at a non-mutex park.
        WordRecord* wait_mutex() const
        {
            if (wait_kind != WAIT_MUTEX)
            {
                return nullptr;
            }
            return static_cast<WordRecord*>(wait_obj);
        }
        WordRecord* wait_word() const
        {
            if (wait_kind != WAIT_WORD)
            {
                return nullptr;
            }
            return static_cast<WordRecord*>(wait_obj);
        }
        Endpoint* wait_endpoint() const
        {
            if (wait_kind != WAIT_EP_SEND and wait_kind != WAIT_EP_RECV)
            {
                return nullptr;
            }
            return static_cast<Endpoint*>(wait_obj);
        }
        Thread* wait_server() const
        {
            if (wait_kind != WAIT_EP_REPLY)
            {
                return nullptr;
            }
            return static_cast<Thread*>(wait_obj);
        }
        Thread* wait_join_target() const
        {
            if (wait_kind != WAIT_JOIN)
            {
                return nullptr;
            }
            return static_cast<Thread*>(wait_obj);
        }
        Notification* wait_notify() const
        {
            if (wait_kind != WAIT_NOTIFY)
            {
                return nullptr;
            }
            return static_cast<Notification*>(wait_obj);
        }
    };

    // The TCB budget; a deliberate TCB change lands by editing the scalar literal below.
    //
    // Measure on a 32-bit target. A uint16_t added to Thread costs 8 bytes on armv6m and 0 on
    // the host: the padding before `task` is saturated on 32-bit and there is no tail padding.

    // ctx through switch_count, the word that saturates the padding before deadline_ns and the
    // last whose offset the target's context size can shift.
    constexpr size_t thread_head_bytes()
    {
        size_t members = sizeof(arch_context) + sizeof(ListNode) + sizeof(List*)
                         + sizeof(Thread*) + sizeof(uint32_t);
#if KICKOS_LIBC_REENT
        members = members + sizeof(void*); // Thread::reent
#endif
        return members + (alignof(uint64_t) - members % alignof(uint64_t)) % alignof(uint64_t);
    }

    // deadline_ns onwards, minus the MPU set and the capability directory pointer, on one
    // kernel core. RXv3, which aligns uint64_t to 4, measures the same as every other 32-bit
    // target.
    constexpr size_t thread_scalar_bytes()
    {
        size_t bytes = 148;
        if (sizeof(void*) == 8)
        {
            bytes = 232;
        }
        // cap_width + cap_reply_live, which a 64-bit TCB holds in tail padding it has anyway.
        if (sizeof(void*) == 4)
        {
            bytes = bytes + 2 * sizeof(uint16_t);
        }
#if KICKOS_KERNEL_CORES > 1
        // Thread::affinity and the core bytes after it. The RXv3 figure is derived from the
        // alignment and not witnessed: no multicore RXv3 preset exists to measure.
        bytes = bytes + alignof(uint64_t);
#endif
#if KICKOS_AMP_NODE
        // Thread::far_hold, in padding before wait_obj where a pointer is 8. A 32-bit TCB pays its
        // width, which the tail padding after the capability group then absorbs.
        if (sizeof(void*) == 4)
        {
            bytes = bytes + sizeof(uint32_t);
        }
#endif
        return bytes;
    }

    // Rounded to the TCB's alignment: a 16-byte-aligned host TCB leaves an alignment tail the
    // measured scalar bytes do not carry.
    constexpr size_t thread_members_bytes =
        thread_head_bytes() + sizeof(MpuSet) + sizeof(CapEntry**) + thread_scalar_bytes();
    constexpr size_t KICKOS_THREAD_EXPECTED_SIZE =
        (thread_members_bytes + alignof(Thread) - 1) / alignof(Thread) * alignof(Thread);

#if defined(KICKOS_ARCH_THREAD_SIZE_CEILING)
    // An arch whose context carries a large save area pins a ceiling, which catches an
    // accidental growth without pricing every member to the byte (context.h).
    static_assert(sizeof(Thread) <= KICKOS_ARCH_THREAD_SIZE_CEILING,
                  "sizeof(Thread) passed the arch's ceiling: drop the member that grew the TCB, "
                  "or raise KICKOS_ARCH_THREAD_SIZE_CEILING where the arch states it");
#else
    static_assert(sizeof(Thread) == KICKOS_THREAD_EXPECTED_SIZE,
                  "sizeof(Thread) moved. Either drop the member that grew the TCB, or re-measure "
                  "on a 32-BIT target and edit thread_scalar_bytes: a host measurement prices a "
                  "uint16_t at 0 and is blind to this");
#endif
    // The last member must close the struct up to its ALIGNMENT and no further; exact equality is
    // wrong, a 64-bit single-chunk build leaving four bytes of alignment tail. Anything past
    // alignof is a hole a reordered member opened.
    static_assert(offsetof(Thread, served_head) + sizeof(Thread::served_head)
                      > sizeof(Thread) - alignof(Thread),
                  "Thread grew tail padding beyond its alignment: the last member no longer "
                  "closes the struct, so the TCB now has slack a new member would land in for "
                  "free");
    // One CAP_IRQ entry occupies one slot, so a thread's count is bounded by its own table.
    static_assert(KCAP_WIDTH_CEILING <= UINT8_MAX,
                  "a thread could hold more CAP_IRQ entries than Thread::cap_irq_live can "
                  "count, and cap_teardown's pre-pass would skip a release it owes. The field "
                  "is a byte because that is what the TCB padding holds");

    // A thread's capability-table capacity: the width it was seated with if it holds a run,
    // else 0.
    inline uint32_t thread_cap_capacity(Thread const* t)
    {
        return t->cap_width; // 0 == no run: attach and detach keep the two in step
    }

    // Return t's run to the slab and clear everything that travels with it: a stale width
    // answers thread_cap_capacity for a table that no longer exists, and a stale reply count
    // makes the slot's next occupant refuse its first caller. Caller holds IrqLock.
    inline void thread_cap_release(Thread* t)
    {
        cap_slab_detach(t->caps, &t->cap_free_head, &t->cap_width);
        t->cap_reply_live = 0;
    }

    // Whether `t`'s slay claim is still OUTSTANDING: it has been slain, or its fault deferred,
    // and the claim, which is a switch INTO it (kernel/sched/sched.cc, switch_book), has not
    // fired. `dying` is what declines, being set once the claim has rebuilt the victim's
    // context. This must stay the one copy: the placement answer, the switch that owes the pass
    // and the redirect that takes it have to agree, and a second spelling beside them is the copy
    // that goes stale.
    [[gnu::hot]]
    inline bool thread_slay_claim_pending(Thread const* t)
    {
        return (t->cancel_kind == CANCEL_SLAY or t->fault_deferred != 0) and not t->dying;
    }

    // Null-safe: null for a null thread and for a task holding no domain.
    inline Domain* thread_domain(Thread const* t)
    {
        if (t == nullptr)
        {
            return nullptr;
        }
        return task_domain(t->task);
    }

    // Recover the TCB owning a ready/wait list node (nullptr-safe).
    inline Thread* thread_of(ListNode* n)
    {
        if (n == nullptr)
        {
            return nullptr;
        }
        return KICKOS_CONTAINER_OF(n, Thread, link);
    }

    struct ThreadAttr
    {
        char const* name = "thread";
        uint8_t prio = KICKOS_PRIO_MIN;
        Policy policy = Policy::FIFO;
        uint32_t quantum_ns = 0;
        // Default false: an attr struct that forgets the field must not mint privilege.
        bool privileged = false;
        // Bytes at the stack's top the initial stack pointer starts below: a create's argv.
        uint16_t arg_bytes = 0;
#if KICKOS_KERNEL_CORES > 1
        // Cores the new thread may run on, already admitted against `task`'s core set by the
        // caller: it is stored as the affinity verbatim, so a mask reaching outside that set
        // breaks the Thread::affinity invariant. 0 asks for the task's default set, which is
        // what an attr struct that forgets the field gets.
        uint32_t core_mask = 0;
#endif
        // The spawn's window list, already staged and admitted by thread_create_call. Each
        // lands in this thread's own region set and never in its task's domain, and a device
        // window's region is the whole of its holder's possession record.
        kos_window const* windows = nullptr;
        uint16_t window_count = 0;
        // Pre-resolved task: thread_create_call sets it so a task- or domain-pool exhaustion fails
        // the spawn before anything is built. null => thread_create resolves one from privileged,
        // which only idle and root do.
        Task* task = nullptr;
        // Who is allowed to cancel the new thread (a kill tag). thread_create_call seats the
        // caller's; idle and root leave it NONE and are so un-killable. A handle DOES name
        // root, so this is the whole of its protection.
        uint16_t spawner_tag = 0;
        // The stack passed to thread_create was demand-allocated by the kernel and is owned by
        // the free list (harvest at reclaim). false for caller-owned and for the
        // arena-allocated idle/root stacks.
        bool kstack_owned = false;
        // The new thread's TaskRole (Thread::task_role).
        uint8_t task_role = 0;
        // The new thread's slot's directory row, its run pre-reserved (cap_slab_attach): an
        // exhausted slab must fail the spawn BEFORE anything is built. Null, or an empty row, is
        // legal and means the thread holds no capabilities. The free-list head and the seated
        // capacity travel with it: a run seated without its head refuses every mint.
        CapEntry** cap_dir = nullptr;
        uint16_t cap_free_head = KCAP_FREE_NONE;
        uint16_t cap_width = 0;
#if KICKOS_MEMORY_ENFORCED and KICKOS_HAVE_MPU and not KICKOS_HAVE_ASPACE
        // The region set staged and judged for this thread: thread_regions_stage for a spawn,
        // thread_regions_boot for idle and root. thread_create seats it as staged.
        MpuSet const* regions = nullptr;
#endif
    };

#if KICKOS_KERNEL_STACKS
    // The per-slot kernel-stack instrumentation. `index` is a POOL index; idle holds its TCB
    // outside the pool and has no stack here.
    //
    // Per slot and since boot. The block is armed once at init and never re-armed when a slot
    // changes hands: re-arming would erase the record of an overflow that had already happened.
    void kstack_arm(int index);
    bool kstack_canary_intact(int index);
#if defined(KICKOS_WITNESS_KSTACK) && KICKOS_WITNESS_KSTACK
    // Bytes above the canary written since the arm. A measurement over what actually ran,
    // never a bound on what could.
    size_t kstack_high_water(int index);
#endif
#endif

    // The thread-slot pool, its TCBs, generations and links in the pools' storage
    // (<kickos/pools.h>). Bump-allocated, then reclaimed from the list of EXITED slots, the one that
    // exited last first. Liveness is INTRINSIC: a slot is free iff its TCB state is EXITED, and retire()
    // is where that is published. The per-slot generation bumps at RECLAIM and not at exit, so a
    // handle to a just-exited-but-not-yet-reused slot still gen-matches and reuse invalidates it.
    // Caller serializes (IrqLock).
    //
    // The pool holds root's slot beside every spawnable one: kmain claims it before any spawn
    // can run.
    struct ThreadPool
    {
        static constexpr int INDEX_BITS = HANDLE_INDEX_BITS;
        static_assert(handle_index(KOS_THREAD_NONE) == HANDLE_INDEX_MASK,
                      "KOS_THREAD_NONE must carry the reserved all-ones index");

        // A far caller's reply record is named through a band of indices this pool never seats:
        // a reply capability for a peer's caller is an ordinary CAP_REPLY whose handle index
        // lies here, the reservation KOS_THREAD_NONE already makes for one index widened to one
        // record per held call slot.
        //
        // Squared in the node count: under the shared image this kernel serves every node of
        // the partition, so a record is keyed by the RECEIVING node as well as the sending one.
        static constexpr uint32_t FAR_REPLY_RECORDS =
            static_cast<uint32_t>(KICKOS_AMP_NODES) * static_cast<uint32_t>(KICKOS_AMP_NODES)
            * KOS_AMP_RING_SLOTS;
        static constexpr uint32_t FAR_REPLY_BASE = HANDLE_INDEX_MASK - FAR_REPLY_RECORDS;

        // cap_reply_thread refuses an index at or above `next`, so a band handle resolves to no
        // thread only while the pool stays below the band. A pool grown into it stops
        // discriminating silently, on the one path where a mistake completes a stranger's call.
        // The band lies below the all-ones index and the boot kill tag, so this bound is theirs
        // too: KOS_THREAD_NONE stays unmintable by ANY generation, and no slot's tag is idle's.
        static_assert(KICKOS_THREAD_SLOT_CEILING < FAR_REPLY_BASE,
                      "the thread pool reaches into the reply-record band, so a far reply "
                      "capability could resolve to a local thread, or the pool would seat the "
                      "index KOS_THREAD_NONE reserves");

        // The generation half carries the RECORD's own, not the capability's. A ring
        // resynchronisation destroys the slot a record IS while the capability naming it is
        // still live, and the table slot is reseated by the next call to land there, so the
        // window layer compares this half. Only the index half is a range check, which is why
        // far_reply_is masks to it.
        static constexpr uint32_t far_reply_handle(uint32_t record)
        {
            return handle_pack(handle_gen(record), FAR_REPLY_BASE + handle_index(record));
        }

        static constexpr bool far_reply_is(uint32_t handle)
        {
            uint32_t const index = handle_index(handle);
            return index >= FAR_REPLY_BASE and index < FAR_REPLY_BASE + FAR_REPLY_RECORDS;
        }

        static constexpr uint32_t far_reply_record(uint32_t handle)
        {
            return handle_pack(handle_gen(handle), handle_index(handle) - FAR_REPLY_BASE);
        }

        // Kill-gate identity, DERIVED from the slot index. KILL_TAG_BOOT names idle and only
        // idle, the one TCB outside the pool: every other thread, root included, has a slot and
        // so a tag of its own.
        static constexpr uint16_t KILL_TAG_NONE = 0;
        static constexpr uint16_t KILL_TAG_BOOT = 0xFFFFu;

        static constexpr uint16_t kill_tag_for_index(int index)
        {
            return static_cast<uint16_t>(index + 1);
        }

        // The TCBs.
        Thread* slots() const
        {
            return pool_local(kickos_kernel_pools.threads);
        }
        // Each slot's generation, of which a handle carries all 16 bits.
        uint16_t* gen() const
        {
            return pool_local(kickos_kernel_pools.thread_gen);
        }
        // The high half of a 32-bit generation whose low half is gen(): step and revert the two
        // only through gen_step and gen_unstep.
        uint16_t* gen_hi() const
        {
            return pool_local(kickos_kernel_pools.thread_gen_hi);
        }
        int count() const
        {
            return kickos_kernel_pools.thread_slots;
        }
        PoolSpan<Thread> all() const
        {
            return pool_span(kickos_kernel_pools.threads, count());
        }

        int next = 0;

        // A CAP_REPLY carries this handle in CapEntry::obj, whole and unmasked (cap.h). At
        // 16 + 16 the fit is EXACT: a widening would truncate the GENERATION from the top and
        // collapse cap_reply_caller's late-reply guard with nothing at runtime to report it.
        static_assert(INDEX_BITS + 8 * sizeof(uint16_t) <= 8 * sizeof(CapEntry::obj),
                      "a thread handle no longer fits CAP_REPLY's obj word");

        // Free list of reclaimed kernel-default stacks: a SINGLE size class
        // (KICKOS_USER_STACK_SIZE), so it cannot fragment and the link lives in the dead block
        // itself. A block enters the list only at the exited-slot reclaim point (alloc, below),
        // where its former owner is provably off-CPU.
        void* stack_free_list = nullptr;
        static_assert(KICKOS_USER_STACK_SIZE >= sizeof(void*),
                      "a reclaimed stack block must be able to hold the free-list link");
        // A kernel-default stack has no caller to refuse it: a spawn passing stack_base ==
        // nullptr takes the constant below unconditionally, so this is the only place the floor
        // can be enforced. It is the arch's measured red zone, not a preference.
        static_assert(KICKOS_USER_STACK_SIZE >= KICKOS_MIN_STACK_SIZE,
                      "KICKOS_USER_STACK_SIZE is below the arch's syscall stack floor: raise "
                      "it in the board defconfig, or the default spawn makes threads that "
                      "cannot make a syscall");

        void stack_push(void* block)
        {
            *reinterpret_cast<void**>(block) = stack_free_list;
            stack_free_list = block;
        }
        void* stack_pop()
        {
            void* block = stack_free_list;
            if (block != nullptr)
            {
                stack_free_list = *reinterpret_cast<void**>(block);
            }
            return block;
        }

        // Each slot's created-task head.
        ThreadLinks* links() const
        {
            return pool_local(kickos_kernel_pools.thread_links);
        }

        // Publish `t` EXITED, which makes its slot reclaimable, root's excepted. EXITED is the
        // only admissible key: published with the kernel lock held through the swap that parks
        // the dying thread's frame, so a holder of that lock reads it only with the occupant
        // off-CPU. O(1).
        void retire(Thread* t)
        {
            t->state.to<ThreadState::EXITED>();
            int const s = index_of(t);
            // Root's slot is retired, not free. Reclaiming it would hand root's index-derived
            // kill tag and its is_root identity to a stranger, and would push root's
            // KICKOS_ROOT_STACK_SIZE block onto a free list whose one size class is
            // KICKOS_USER_STACK_SIZE.
            if (s < 0 or s == ROOT_INDEX)
            {
                return;
            }
            reclaimable.push(&t->reclaim);
        }

        // Claim a slot charged to `charged`'s THREADS budget: reclaim the EXITED one that
        // exited last (bumping its generation to kill stale handles) or bump-allocate a fresh
        // one. Returns the index, SLOT_OVER_BUDGET when the budget refuses, or -1 if full.
        // O(1) past the admission, plus the reclaimed slot's own children.
        [[nodiscard]] int alloc(Task const* charged)
        {
            if (not task_admit(charged, BudgetKind::THREADS, 1))
            {
                return SLOT_OVER_BUDGET;
            }
            return claim();
        }

        // Root's slot, which kmain claims before root's task has a member: the init's THREADS
        // budget is that slot.
        [[nodiscard]] int claim_boot()
        {
            return claim();
        }

    private:
        [[nodiscard]] int claim()
        {
            ListNode* const n = reclaimable.pop();
            if (n != nullptr)
            {
                int const s = static_cast<int>(KICKOS_CONTAINER_OF(n, Thread, reclaim) - slots());
                reclaim(s);
                gen_step(s);
                return s;
            }
            if (next >= count())
            {
                return -1;
            }
            return next++;
        }

    public:
        // Undo a slot claimed by alloc() when the spawn fails AFTER the claim. Must NOT burn a
        // generation and must NOT leave a hole alloc() would never revisit, so it mirrors
        // alloc()'s two cases:
        //   * a reclaimed EXITED slot: revert alloc()'s generation bump, so the prior occupant's
        //     join-by-handle still resolves, and leave it EXITED and first to be reclaimed.
        //   * a fresh bump slot, always the last one under the spawn lock: un-bump `next`, else
        //     it becomes a permanent hole.
        void release(int i)
        {
            if (slots()[i].state == ThreadState::EXITED)
            {
                gen_unstep(i);
                child_link(slots()[i].spawner_tag, i);
                reclaimable.push(&slots()[i].reclaim);
                return;
            }
            if (i == next - 1)
            {
                next--;
            }
        }

        // Slot `child`, whose occupant `tag` spawned, joins that spawner slot's children. A tag
        // naming no slot (KILL_TAG_NONE, the boot tag) links nothing. O(1).
        void child_link(uint16_t tag, int child)
        {
            if (tag == KILL_TAG_NONE or tag > count())
            {
                return;
            }
            slots()[tag - 1].children.push(&slots()[child].child);
        }

        // Index of a TCB in this pool, or -1 if it is not a pool slot (idle).
        // Out of line, one body for the whole image.
        [[gnu::hot]]
        __attribute__((noinline, noclone)) int index_of(Thread const* t) const
        {
            return slot_index_of<Thread>(slots(), count(), t);
        }

        // Root's slot: kmain claims it before any spawn can run, so it is index 0 on every
        // board and every boot (kmain asserts it). Root MAY reach EXITED, and the slot is
        // still root's afterwards: retire never lists it, so no successor can answer this
        // compare. Do NOT identify root by spawner_tag == KILL_TAG_NONE instead: a reclaim
        // clears the reclaimed slot's children to NONE, so that test names every orphan too.
        static constexpr int ROOT_INDEX = 0;

        bool is_root(Thread const* t) const
        {
            return t == &slots()[ROOT_INDEX];
        }

        // The kill tag naming `t`: kill_tag_for_index of its slot if it is one of ours, else
        // the boot tag. Never KILL_TAG_NONE, so a thread with no spawner matches nobody.
        __attribute__((noinline, noclone)) uint16_t kill_tag_of(Thread const* t) const
        {
            int const index = index_of(t);
            if (index < 0)
            {
                return KILL_TAG_BOOT;
            }
            return kill_tag_for_index(index);
        }

        // The opaque handle for a live slot index, carrying its current generation.
        kos_thread_t handle_for(int index) const
        {
            return handle_pack(gen()[index], static_cast<uint32_t>(index));
        }

        // The lock id of a live slot index, carrying its current generation.
        uint32_t lock_id_for(int index) const
        {
            return lock_id_pack(wide_gen(index), static_cast<uint32_t>(index));
        }

        // A live slot index's whole generation, of which a handle carries the low 16 bits.
        uint32_t wide_gen(int index) const
        {
            return (static_cast<uint32_t>(gen_hi()[index]) << 16) | gen()[index];
        }

        void gen_step(int i)
        {
            uint16_t* const g = gen();
            g[i]++;
            if (g[i] == 0)
            {
                gen_hi()[i]++;
            }
        }

        void gen_unstep(int i)
        {
            uint16_t* const g = gen();
            if (g[i] == 0)
            {
                gen_hi()[i]--;
            }
            g[i]--;
        }

        // nullptr for a slot never allocated, or reclaimed under this handle. An EXITED slot
        // still resolves: the generation bumps at reclaim, not at exit. Caller holds IrqLock.
        Thread* resolve(kos_thread_t handle)
        {
            uint32_t const index = handle_index(handle);
            if (index >= static_cast<uint32_t>(next) or gen()[index] != handle_gen(handle))
            {
                return nullptr;
            }
            return &slots()[index];
        }

        // Slot `child` leaves its spawner slot's children, if it is listed there. O(1).
        void child_unlink(int child)
        {
            Thread& c = slots()[child];
            uint16_t const tag = c.spawner_tag;
            if (tag == KILL_TAG_NONE or tag > count())
            {
                return;
            }
            HeadList& siblings = slots()[tag - 1].children;
            if (siblings.holds(&c.child))
            {
                siblings.unlink(&c.child);
            }
        }

        // The reclaim-point actions, each needing the occupant off-CPU and its sweep done.
        void reclaim(int s)
        {
            Thread& t = slots()[s];
            // Only by now is the thread provably off-CPU, so writing the free-list link into its
            // stack cannot race the final context save. Ownership moves to the list, so a later
            // reclaim never double-pushes.
            if (t.kstack_owned)
            {
                stack_push(t.stack_base);
                t.kstack_owned = false;
            }
            child_unlink(s);
            // A slot's kill tag is index-derived and outlives its occupant: a child still naming
            // this tag is orphaned before the slot changes hands, or the new occupant inherits
            // cancel authority over threads it never spawned.
            ListNode* n = t.children.pop();
            while (n != nullptr)
            {
                KICKOS_CONTAINER_OF(n, Thread, child)->spawner_tag = KILL_TAG_NONE;
                n = t.children.pop();
            }
        }

        // The EXITED slots, the one that exited last first.
        HeadList reclaimable;
    };
}

#endif
