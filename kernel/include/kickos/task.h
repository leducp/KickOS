// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Tasks: the set of threads that share one memory domain. A task owns a Domain* and counts the
// live threads that joined it; the domain is refcounted by its live TASKS, so it returns to its
// pool when the last task holding it dies.
//
// Two ways in. A spawn is pthread_create: the child is a thread of the SPAWNER's task and spends
// no slot here. A program's create (task_create_declared) seats a declaration's instance, whose
// entry thread is its first member. The kernel's own idle and root take theirs through task_for.
//
// Three deaths end the group from a member's own exit: a FAULT, a task-scope exit (_exit), and the
// death by any cause of the task's ENTRY thread, the first member a non-member seats. The first of
// them gives the task its status, and an ended task takes no member. A cancel of any other member
// ends that member alone; a caller that wants the group calls task_cancel_group itself.
//
// A task owns its device and memory windows, the blocks it granted itself and its DMA memory: each
// of its threads reaches them. The last thread that leaves closes the windows.

#ifndef KICKOS_TASK_H
#define KICKOS_TASK_H

#include <stddef.h>
#include <stdint.h>

#include <kickos/arch/arch.h> // KICKOS_KERNEL_CORES, KICKOS_CORE_SET_ALL
#include <kickos/budget.h>
#include <kickos/config.h>
#include <kickos/held.h>
#include <kickos/cap.h>     // CapTable
#include <kickos/list.h>
#include <kickos/mpuset.h>
#include <kickos/pools.h>    // ThreadLink
#include <kickos/slotpool.h> // the handle codec

#include <kickos/sys/abi.h> // kos_task_t, KOS_TASK_NONE
#include <kickos/sys/atomic.h>

namespace kickos
{
    struct Domain; // kickos/domain.h: the shared region set this task's threads see
    struct Thread; // kickos/thread.h: a member

    // A count of thread-pool slots, or a slot's kill tag: as wide as the thread-slot ceiling
    // needs.
    using TaskThreads = ThreadLink;

    // What links one task slot, in the pools' storage (<kickos/pools.h>): the next task its
    // creator holds, its index plus one, 0 for none. Kept across a declaration's incarnations:
    // the frame runs, the domains and the first RAM owner record it is charged for, the
    // declaration's record paying for each while it lives, and the thread slot, plus one, whose
    // system call holds a copy of the image's data staged for its next space.
    struct TaskLinks
    {
        uint8_t created_next;
        // The tasks this one's threads created that are not gone: each may hold a window on its
        // memory, so its next incarnation waits for zero.
        uint8_t children;
#if KICKOS_HAVE_ASPACE
        HeadList runs;
        HeadList domains;
        ThreadLink image_stager;
#endif
#if not KICKOS_HAVE_ASPACE
        uint16_t ram;
        uintptr_t ram_base; // its range of the arena (ramown.h), 0 for none
#endif
#if KICKOS_KERNEL_CORES > 1
        HeadList irq_retiring;
#endif
    };

    struct Task
    {
        // Read from outside task.cc through the accessors below only. EVERY member must
        // stay ZERO-initialised: a non-zero initialiser anywhere in Kernel moves the whole
        // constinit instance out of .bss and into .data.
        Domain* domain = nullptr;
        // The task pool's free list (task.cc), and this task's threads until each one's teardown is
        // over, through their Thread::member.
        ListNode free_node;
        HeadList members;
        TaskThreads refcount = 0; // live threads
        // The kill tag of the thread that created the task, or KILL_TAG_NONE for a kernel task.
        // Both the creator gate and the reservation: a slot with a creator is not free even at
        // refcount 0, which is what lets a created task exist before its first thread.
        TaskThreads creator_tag = 0;
        // Bumped when the slot is freed, so a handle to a dead task stops resolving.
        uint16_t gen = 0;
        // THE SCHEDULING GRANT. Checked once, where it is given, which is what lets a task
        // play freely with its own scheduling afterwards and consult no capability. Read
        // through the total accessors below and never raw: a stored 0 is the WHOLE grant, and
        // that is what keeps every member here zero-initialised.
        //
        // The ceiling is UNCONDITIONAL where the core set is not: without it any unprivileged
        // thread can take the top of the run queue, a starvation hole on a one-core board too.
        uint8_t prio_ceiling = 0;
        // TASK_MARK_* bits (task.cc): the ready endpoint has been waited on since the task last
        // emptied; the task has ended and its status is set; it is dead, every member swept; it
        // serves the published console.
        uint8_t marks = 0;
        // The creator's watch (kos_watch): the bit to raise, the arming capability's badge, as an
        // index in the low bits, and the events it asks for above them (task.cc).
        uint8_t watch_bit = 0;
        // Members released and still in their teardown, the last one's sweep of `caps` included:
        // the death is reported once the task is empty and this is back to zero.
        TaskThreads sweeping = 0;
        // The image whose code and data its threads run (<kickos/image.h>).
        uint8_t image = 0;
        // The task whose thread created this one, by pool slot plus one, until this one is gone; 0
        // for none.
        uint8_t parent = 0;
#ifdef KICKOS_CHIP_PIN_COUNT
        // Where this task's pins go at its end: 0 while it was given none, 1 for no task, else the
        // task that lent them, by pool slot plus two. Read only while a pin came through this task:
        // the lender's end takes them all and leaves this as it is.
        uint8_t pin_lender = 0;
#endif
#if KICKOS_KERNEL_CORES > 1
        uint32_t core_set = 0;
#endif
        // The notification the watch raises, by generational object handle biased by one
        // (notify_bound_store), 0 for none. Never held: freeing the notification zeroes it.
        int32_t watch_notify = 0;
        // The declaration's ready endpoint, whose first receive means ready, biased the same way,
        // 0 where it names none; compared only.
        int32_t watch_ep = 0;
        // The status the task ended with, which kos_task_state answers once it has ended.
        int32_t exit_status = 0;
#if KICKOS_HAVE_ASPACE
        // Table frames reserved for maps into spaces this task pays for, not yet linked.
        uint32_t tables_reserved = 0;
#endif
        // Its image's word the switch seats with the running thread's libc state, null where
        // libc asks for its state instead (reent_seat in <kickos/sys/image.h>).
        void* reent_seat = nullptr;
        // Its capabilities, for each of its threads: attached with its entry thread, swept by the
        // last thread that leaves.
        CapTable caps;
        // CapAuthority (AUTH_*) bits of every thread of the task: seated before the first runs, then
        // only narrowed. cap_check_authority reads it with no lock, against a sibling's narrow.
        Atomic<uint32_t, Order::RELAXED> authority = 0;
        // What each of its threads reaches beside its own stack.
        MpuSet set;
#if KICKOS_ARCH_HAS_PORTS
        // Its port windows, which a switch opens for each of its threads.
        struct arch_port_set ports = {};
#endif
    };

    // The set of a thread that has left its task.
    extern MpuSet const task_no_regions;

#if KICKOS_HAVE_ASPACE
    // `n` more (`more`) or fewer table frames reserved for `t`'s PAGES, where `t` is still the
    // incarnation `gen` names. Inline: kickos_frame_alloc's chain prices every frame. Caller
    // holds IrqLock.
    inline void task_tables_reserved(Task const* t, uint16_t gen, uint32_t n, bool more)
    {
        if (t == nullptr or t->gen != gen)
        {
            return;
        }
        Task* const w = const_cast<Task*>(t);
        if (more)
        {
            w->tables_reserved = w->tables_reserved + n;
        }
        else if (w->tables_reserved >= n)
        {
            w->tables_reserved = w->tables_reserved - n;
        }
        else
        {
            w->tables_reserved = 0;
        }
    }
#endif

    // No no-tail-padding assert to match Thread's: Domain*'s alignment leaves 4 bytes after
    // `gen` on the host and none on 32-bit, so such an assert cannot hold on both.

    // Handle codec. The index is stored BIASED BY ONE so that no live task is ever named by
    // the all-zero word: KOS_TASK_NONE is 0.
    constexpr int TASK_INDEX_BITS = HANDLE_INDEX_BITS;

    // Boot: clear the pool. Reads nothing from the domain pool, so it carries no ordering
    // constraint against domain_init.
    void task_init(void);

    // The domain this task's threads share, or null for a task holding nothing. Null-safe.
    Domain* task_domain(Task const* t);

    // Seat the kernel's own task of idle or root, its domain resolved through domain_for. Takes no
    // reference on either the task or the domain: task_ref, from thread_create, is the commit.
    //
    // `caller` is domain_for's posture word (DOM_CALLER_*), resolved by the caller and never read
    // from sched::current() here.
    //
    // Returns null on refusal and writes the reason to *err (never null; 0 on success). Every code
    // is domain_for's, forwarded unflattened, plus:
    //   KOS_ENOMEM  the task pool is full.
    Task* task_for(uint32_t caller, int* err);

    // Resolve a handle to a created task, or null. The kernel's own tasks are unnameable: idle's
    // carries the kernel domain, so a resolvable handle to it would let an unprivileged spawn
    // join the whole arena.
    Task* task_resolve(kos_task_t handle);
    kos_task_t task_handle(Task const* t);
    // The creator gate. False for a kernel task and for KILL_TAG_NONE, so a thread with
    // no spawner matches nobody, exactly as the thread kill gate answers.
    bool task_created_by(Task const* t, uint16_t tag);
    // The task `task` names, created by `c`'s task; else null with *err KOS_EBADF or KOS_EPERM.
    Task* task_resolve_created(Thread* c, kos_task_t task, int* err);

    // Release the creator's hold, which ends the task: every member is slain, one its create has
    // not started yet started slain, the group is no longer nameable, and the slot and its domain
    // go back as soon as the last member leaves (at once, if there is none). Caller holds IrqLock.
    void task_drop_hold(Task* t, Held held);
    // task_stop, and the hold dropped at once where no member is left, else at the death's
    // report (task_report_death); once slain, a second call does nothing.
    void task_stop_for_slay(Task* t, Held held);

    // The TASK watch's halves (kernel/notify/watch.cc). Caller holds IrqLock.
    // Whether `t`'s declaration names a ready endpoint.
    bool task_watch_ready_named(Task const* t);
    void task_watch_disarm(Task* t, Held held);
    // Replace `t`'s watch with one raising bit `bit` of notification `notify_obj` at each of
    // `events` (KOS_TASK_READY, DEAD, ENDED), at once for one already reported.
    void task_watch_arm(Task* t, int notify_obj, uint32_t bit, uint32_t events, Held held);
    // `p`, or the priority of the waiter parked on the bit `t`'s watch raises at its death, where
    // `t` has ended and that is higher. Caller holds IrqLock.
    uint8_t task_watch_lend(Task const* t, uint8_t p);
    // Owes a recompute to every ended task whose watch raises into notification `notify_obj` at
    // its death (task_watch_lend_owe): whether there was one. O(the task pool). Caller holds
    // IrqLock.
    bool task_watch_owe_into(int notify_obj);
    // Marks `t`'s threads owed a recompute of what the watches on its death lend them, which
    // pi_drain_deaths takes (Kernel::watch_lend_owed). Caller holds IrqLock.
    void task_watch_lend_owe(Task* t);
    // Whether `t` was owed one, which it no longer is. Caller holds IrqLock.
    bool task_watch_lend_owed_take(Task* t);
    // The task `th`, dying, was in at its exit, which it may name no more: its record stays that
    // task's until the end of th's teardown. Null for a thread that was in none.
    Task* task_left_by(Thread const* th);

    // The image whose code and data `t`'s threads run (<kickos/image.h>): its declaration's for
    // a declared instance, and image 0, the init's, for a task the boot seats. Null-safe: image 0.
    size_t task_image(Task const* t);

    // Declaration `decl`'s own task record, which every incarnation of its instance reuses:
    // 0 when a create may seat it, after ending a dead incarnation's creator hold, whose handle
    // then answers -KOS_EBADF; task_decl_in_the_way's refusal, a binding's grace that has
    // elapsed reclaimed first; -KOS_EPERM once one started of a declaration with neither
    // KOS_DECL_RESTARTS nor KOS_DECL_ON_REQUEST. Caller holds IrqLock.
    int task_decl_state(size_t decl);
    // What of `decl`'s past incarnations is in the way of a create by `asker`: -KOS_EAGAIN while
    // the last one's members die or sweep, a task it created is not gone, or an IRQ binding it
    // released retires at its record's charge; -KOS_EBUSY while one is live, its entry thread not seated yet, or a create other
    // than `asker`'s holds a copy of its data staged, any create's where `asker` is null; else 0.
    // Reads only. Caller holds IrqLock.
    int task_decl_in_the_way(size_t decl, Thread const* asker);
    // Whether a line declaration `decl` names still retires, whoever released it: false at one
    // kernel core. Caller holds IrqLock.
    bool task_decl_lines_retiring(size_t decl);
    // Neither of the two: nothing is in the way of a create of `decl` by `asker`.
    bool task_decl_clear(size_t decl, Thread const* asker);
    // Whether `decl` starts once and has started.
    bool task_decl_spent(size_t decl);

    // Seats declaration `decl`'s instance in its own record, held by `creator_tag`, running
    // image `image`: domain_for's refusals, a free record being task_decl_state's 0. Caller
    // holds IrqLock.
    Task* task_create_declared(size_t decl, size_t image, uint16_t creator_tag, void* mem_base,
                               size_t mem_size, uint32_t mem_attr, Domain* donor, int* err,
                               Held held);
    // `t`, a declaration's record task_create_declared seated, has started its entry thread: its
    // create can no longer be refused. The pins it was lent lose their lender's triggers here, and
    // keep them where it never comes to this. Caller holds IrqLock. O(the chip's pins).
    void task_mark_started(Task* t);
    // The endpoint a member's first receive on makes `t` ready, from its create on, whether or
    // not a watch is armed yet. Caller holds IrqLock.
    void task_ready_seat(Task* t, int ep_obj);
    // The notification `notify_handle` names is freed: no watch raises it from here on, so a slot
    // seated again is never raised into. Caller holds IrqLock.
    void task_watch_notify_gone(int notify_handle);
    // KOS_TASK_LIVE | READY | DEAD | ENDED for the task `task` names, KOS_TASK_NONE for the
    // caller's own, with *status the status it ended with where ENDED is set, or -KOS_EBADF /
    // -KOS_EPERM.
    int task_state_call(kos_task_t task, int32_t* status);
    // The task ends, its entry thread having died by any cause, or a member faulted or exited
    // with the task scope: it takes no member from here on, a watch asking for ENDED is raised, and
    // `code` is its status when `latch` holds, the ending thread being uncancelled; otherwise it
    // keeps KOS_EXIT_CANCELLED. A later end raises and latches nothing. Every other member is
    // slain (CANCEL_SLAY), with or without a creator.
    void task_end(Task* t, int code, bool latch, Held held);
    // Kill and slay: `t` ends now, before its members have run to their deaths, and every member
    // is stopped.
    void task_stop(Task* t, Held held);
    // Whether `t` has ended, which refuses it a new member. Null-safe: false.
    inline bool task_ended(Task const* t)
    {
        return t != nullptr and (t->marks & KOS_TASK_ENDED) != 0;
    }
    // `t` serves the published console from here on, and no other task does: its end, or its
    // slot going back, is the console's death (cap_console_task_ended). Caller holds IrqLock.
    void task_console_serve(Task* t);
    // Whether `t` serves the published console, its task not yet ended. Null-safe: false.
    bool task_serves_console(Task const* t);
    // Whether the task serving the console is ended by a death under way: that of the thread that
    // created it, or of one further up, or of a creator's whole task, `ending` counted as ended.
    // O(the task pool). Caller holds IrqLock.
    bool task_console_ending(Task const* ending = nullptr);
    // Whether the declaration `t` runs takes the console. Null-safe: false.
    bool task_declares_console(Task const* t);
    // A member released from `t` ends its teardown: true when that leaves the record empty with
    // no member in its own, also where the slot was freed during the sweep, its creator's hold
    // gone. Caller holds IrqLock.
    bool task_sweep_done(Task* t);
    // The task emptied and every member's sweep ran: mark it ended and dead and raise the
    // watch, once, if `t` is still the task of generation `gen` or its slot was freed during the
    // sweep, whose watch is then cleared; a slain task's creator's hold is dropped there too.
    // Then raise each INSTANCE watch nothing is in the way of any more (start_watch_poke). Caller
    // holds IrqLock.
    void task_report_death(Task* t, uint16_t gen, Held held);
    uint16_t task_gen(Task const* t); // null-safe: 0

    // A member of `t` is waiting to receive on the endpoint `ep_obj` names: raise the watch
    // the first time that is the armed endpoint, without a reschedule, since the receive has
    // not parked yet. Answers the creator woken to run first, for the receive's deferred wake,
    // or null. Caller holds IrqLock.
    Thread* task_note_receive(Task* t, int ep_obj);

    // End one task a dying creator holds and drop its hold: false once it holds none. Keyed on the
    // tag, which kill_tag_for_index derives from the pool slot: a hold left behind would be creator
    // authority a recycled slot never earned. O(the task's members): its caller opens the
    // interrupts between two. Caller holds IrqLock.
    bool task_end_created_by(uint16_t tag, Held held);

    // The declaration whose own record `t` is, or -1 for a record the boot seats. Null-safe.
    int task_decl_of(Task const* t);
#if KICKOS_HAVE_ASPACE
    // The list of frame runs `t`'s record pays for, which outlives the record's incarnations;
    // null for a task outside the pool.
    HeadList* task_runs_head(Task const* t);
    // The list of domains `t`'s record pays for, as task_runs_head.
    HeadList* task_domains_head(Task const* t);
    // The thread slot, plus one, holding a staged copy of the data of `t`'s record's next space
    // (TaskLinks::image_stager); null for a task outside the pool.
    ThreadLink* task_image_stager(Task const* t);
#endif
    // Declaration `decl`'s own record, or null past the declarations.
    Task* task_decl_record(size_t decl);
    // Owes a recompute (task_watch_lend_owe) to declaration `decl`'s record while its incarnation
    // has ended with a member still running or sweeping, and to each task it created that is
    // still ending: whether there was one. Caller holds IrqLock.
    bool task_decl_dying_owe(size_t decl);
    // The declaration whose restart waits for `t` to be gone, `t` a task its ended incarnation
    // created, or -1. Caller holds IrqLock.
    int task_creator_decl_of(Task const* t);
#if KICKOS_KERNEL_CORES > 1
    // The IRQ bindings `t`'s record pays for between their last capability's release and their
    // reclamation; null for a task outside the pool.
    HeadList* task_irq_retiring(Task const* t);
    // A binding left `t`'s list of retiring bindings: a record that held nothing else is free
    // again. Caller holds IrqLock.
    void task_irq_retired(Task* t);
#endif
#if not KICKOS_HAVE_ASPACE
    // The head of the chain of RAM owner records `t`'s record pays for, as task_runs_head.
    uint16_t* task_ram_head(Task const* t);
    // Where `t`'s range of the arena starts, 0 for a task with none; null for a task outside the
    // pool.
    uintptr_t* task_ram_base(Task const* t);
    // RAM_BYTES or RAM_BLOCKS of every record on that chain. O(the record's blocks). Caller holds
    // IrqLock.
    uint32_t task_ram_usage(Task const* t, BudgetKind kind);
#endif

    // The scheduling grant, TOTAL over a zero-initialised or absent task: a stored 0 is the
    // whole grant, so idle and root answer the machine's full width without an
    // initialiser. Null-safe.
    uint8_t task_prio_ceiling(Task const* t);
#if KICKOS_KERNEL_CORES > 1
    uint32_t task_core_set(Task const* t);

    // The cores a member takes when it asks for none: the grant less the isolated ones, which
    // is what keeps automatic placement off them. A grant naming nothing else answers itself,
    // so this is never empty where the grant is not.
    uint32_t task_default_cores(Task const* t);
#endif

    // Narrow `t`'s grant. `ceiling` 0 and `cores` 0 each mean "leave that half alone", which is
    // what a caller naming only one of them passes. Returns 0, -KOS_EPERM for a request wider
    // than the grant it is narrowing, which is refused and never clamped, or -KOS_EINVAL for
    // one naming no core this kernel schedules.
    int task_sched_narrow(Task* t, uint8_t ceiling, uint32_t cores);

    // A new task takes its creator's grant WHOLE, both halves together; task_sched_narrow is
    // what moves it afterwards. A task that defaulted to the full machine would be a way to
    // widen a grant by creating a group.
    inline void task_sched_inherit(Task* child, Task const* from)
    {
        child->prio_ceiling = task_prio_ceiling(from);
#if KICKOS_KERNEL_CORES > 1
        child->core_set = task_core_set(from);
#endif
    }

    // Whether two threads belong to one task. THE tree's answer to that question. A task is one
    // SCHEDULING DOMAIN: its threads share a single grant, so a placement gated on this predicate
    // stays inside that grant. False when either side holds no task.
    bool task_same_group(Thread const* a, Thread const* b);

    // The thread a create built and has not started, by its handle: null once it was started or
    // its slot freed. Caller holds IrqLock.
    Thread* task_built(int handle);

    // Whether every member of `t` is dying: no thread can reach what it holds again.
    // Null-safe: false. Caller holds IrqLock.
    bool task_sheds(Task const* t);

    // Gives `t` pin `pin` until its death is reported or its slot freed. With a null `from` the
    // pin must be free, and is free again after. Otherwise `from` must hold it and lends it, until
    // either ends: at `t`'s end it is `from`'s again, and at `from`'s end it leaves `t`, or the task
    // `t` lent it on to, for where `from` had it. Every pin of one `t` comes the same way.
    // 0, -KOS_ENOSYS on a chip that numbers no pin, -KOS_EINVAL for a number no pin has,
    // -KOS_EBUSY for a pin held where it must be free, or -KOS_EACCES for one `from` does not
    // hold. Caller holds IrqLock. O(1).
    int task_pin_claim(Task* t, uint32_t pin, Task const* from);
    // 0 where `t` holds pin `pin`, -KOS_ENOSYS on a chip that numbers no pin, -KOS_EINVAL for a
    // number no pin has, else -KOS_EACCES. Caller holds IrqLock. O(1).
    int task_pin_check(Task const* t, uint32_t pin);
    // Whether the chip has a pin `pin`. O(1).
    bool task_pin_exists(uint32_t pin);
    // Whether no task holds pin `pin`, which exists. Caller holds IrqLock. O(1).
    bool task_pin_free(uint32_t pin);

    // Attaches `t`'s capability table, as wide as its CAP_SLOTS budget: false where the slab is
    // short of it. Caller holds IrqLock.
    [[nodiscard]] bool task_caps_attach(Task* t);

    // Live members. Null-safe (0).
    TaskThreads task_member_count(Task const* t);
    // Released members whose teardown has not finished. Null-safe (0).
    TaskThreads task_sweeping(Task const* t);

    // No thread of `t` reaches the device window based at `base` any more: the device off and its
    // gate shut, then the record that refused every other holder. Caller holds IrqLock.
    void task_device_drop(Task* t, uintptr_t base);

    // `th`, pool slot `slot` (-1 for a TCB outside the pool, which no list holds), names `t` as
    // its task and joins its member list. Caller holds IrqLock. O(1).
    void task_member_join(Task* t, Thread* th, int slot);
    // `th`, pool slot `slot`, names no task and leaves the member list of `t`, the one it joined;
    // nothing for a thread on none. Caller holds IrqLock. O(1).
    void task_member_leave(Task* t, Thread* th, int slot);
    // Every thread of `t`, released members still in their teardown included: the first one's
    // Thread::member, nullptr for none, each node's `next` giving the next. The last one out
    // stays on the list to its end though it names no task any more.
    ListNode* task_members(Task const* t);

    void task_ref(Task* t); // a thread joins; the first one acquires the domain
    // A thread leaves, and counts as sweeping until its task_sweep_done. A created task outlives
    // its members until its creator drops the hold, and the last one out then releases the domain
    // and frees the slot, which free_slot seats again only once every sweep under it is done. TRUE when THIS call emptied the group; the transition happens
    // once and only its cause can see it.
    bool task_release(Task* t, Held held);

    // Mark every live member CANCEL_SLAY and ask a peer core running one off it, with no park
    // ended and no pass taken. A caller that can switch before task_cancel_parks runs this
    // first, or a member switched in meanwhile runs its own code.
    void task_cancel_mark(Task* t, Held held);
    // End the park of every member whose slay claim is pending, an earlier walk's marks
    // included, then take one pass after the last. Marks nothing: the caller ran
    // task_cancel_mark on a task that has ended since, so no member joins unmarked.
    void task_cancel_parks(Task* t, Held held);
    // Slay every live member: task_cancel_mark, then task_cancel_parks, so a member's next resume
    // is claimed and it reaches its own death point. The group dies by ONE rule: there is no
    // exception argument, and the mark already refuses a dying thread.
    void task_cancel_group(Task* t, Held held);
}

#endif
