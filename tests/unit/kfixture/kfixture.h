// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Host fixture using the real kernel state, scheduler, capability teardown
// and task pool, with architecture hooks from karch_seam.cc.
// Keep GTest out of this header: fixture and test code use different
// exception/RTTI flags. Use kseam_test.h for GTest helpers.
//
// arch_switch records a request and returns without changing machine context.
// After rescheduling, Kernel::current names the selected thread; tests must
// restore the caller explicitly if needed. Blocking tests must install a
// nonblocking waker with wake_next_park. wait_result is poisoned until written.
//
// run_exit returns by longjmp from the final idle park. Never use it while
// holding IrqLock or inside a capability-sweep gap, where run_exit_in_gap
// is the form. reset clears global capability state and rejects an
// unfinished sweep.

#ifndef KICKOS_TESTS_UNIT_KFIXTURE_KFIXTURE_H
#define KICKOS_TESTS_UNIT_KFIXTURE_KFIXTURE_H

#include "../common/seam_pools.h"

#include <stdint.h>

#include <kickos/domain.h>
#include <kickos/endpoint.h>
#include <kickos/instance.h>
#include <kickos/sched.h>
#include <kickos/task.h>
#include <kickos/thread.h>

#include <kickos/sys/image.h>

namespace kickos
{
    namespace testfix
    {
        // The fixture's own mint of a slot, which the kernel takes only from its seams.
        constexpr KernelCore core_at(uint32_t core)
        {
            return static_cast<KernelCore>(core);
        }

        // The fixture's own BLOCKED write, for a thread no park ran for.
        inline void seat_blocked(Thread* t)
        {
            *reinterpret_cast<ThreadState*>(&t->state) = ThreadState::BLOCKED;
        }

        // What arch_in_isr answers, and how many times it was asked with no bracket open.
        extern bool g_in_isr;
        extern uint32_t g_in_isr_unmasked;
        extern uint64_t g_now_ns;
        // The monotonic deadline `ns` past the fixture's clock.
        inline uint64_t deadline_in(uint64_t ns)
        {
            return g_now_ns + ns;
        }
        // Defined only over the real time.cc (KFIXTURE_REAL_TIME): each core's comparator as its
        // last arch_timer_arm left it, UINT64_MAX after an arch_timer_disarm, 0 before either.
        // Reset clears it.
        extern uint64_t g_comparator[KICKOS_KERNEL_CORES];
        // What installing a thread's MPU set, or its address space, moves the clock by.
        extern uint64_t g_seat_cost_ns;
        // The loads of a region set since reset(), and the last one's stack and device regions.
        extern uint32_t g_loads;
        extern void const* g_loaded_stack;
        extern uint32_t g_loaded_devices;
        // Comparator writes, arms and disarms alike, and interrupt saves, since reset().
        extern uint32_t g_timer_writes;
        extern uint32_t g_irq_saves;

        // Separate creator and member references. Reserve one more domain than task
        // slots so task-pool exhaustion can be tested after successful admission.
        constexpr int FIXTURE_DOMAIN_SLOTS = KICKOS_SEAM_TASKS + 1;
        extern Domain g_domains[FIXTURE_DOMAIN_SLOTS];
        extern uint16_t g_domain_refs[FIXTURE_DOMAIN_SLOTS];
        extern bool g_domain_live[FIXTURE_DOMAIN_SLOTS];
        // -1 for null and for anything outside the pool.
        int domain_index(Domain const* d);
        uint16_t domain_refs(Domain const* d);

        extern uint32_t g_switches;
        // The kernel records held for the published console: [g_held_off, g_held_len) of
        // g_held is what console_held_ready and console_held_data answer. Arms seed it; reset clears it.
        extern char g_held[128];
        extern uint32_t g_held_len;
        extern uint32_t g_held_off;
        extern uint32_t g_console_noted;
        // The room the last refused writer asked the console's ring for.
        extern uint32_t g_room_wanted;
        extern uint32_t g_console_reclaimed;
        // The formats kprintf_fault was handed, oldest first, past the last one dropped. Reset
        // clears them.
        constexpr uint32_t FAULT_FMT_MAX = 8;
        extern char const* g_fault_fmt[FAULT_FMT_MAX];
        extern uint32_t g_fault_fmts;
        // What console_window_held answers. Reset clears it.
        extern bool g_console_window_held;
        // The thread inside its publish, then the task console_handed_over_by answers for. Reset
        // clears both.
        extern Task const* g_handover_task;
        extern Thread const* g_handed_over_by;
        // Run once by the next domain_for, as a sibling on another core would act while a create
        // builds its task. Reset clears it.
        extern void (*g_domain_for_probe)();
        extern uint32_t g_parked;
        // arch_periph_disable's calls: the first PERIPH_RECORD_MAX bases in order, the count,
        // and how many found the base still a device window of the current thread; and what it
        // answers. Reset clears them and answers 0.
        constexpr uint32_t PERIPH_RECORD_MAX = 4;
        extern int g_periph_disable_rc;
        extern uintptr_t g_periph_disabled[PERIPH_RECORD_MAX];
        extern uint32_t g_periph_disables;
        extern uint32_t g_periph_disables_held;
        // Run by each of its calls. Reset clears it.
        extern void (*g_periph_disable_probe)();
        // What console_window_served answers. Reset clears it.
        extern bool g_console_window_served;

        // Fixture-owned TCB storage outside ThreadPool.
        constexpr int MAX_TEST_THREADS = 8;

        struct Fixture
        {
            Thread idle;
            Thread t[MAX_TEST_THREADS];
        };

        extern Fixture g_fx;

        // Compare ordered traces as strings to detect reordered operations.
        char const* trace();
        __attribute__((format(printf, 1, 2))) void trace_add(char const* fmt, ...);
        void trace_reset();

        // --- the seam's recorders ------------------------------------------------------
        Thread* thread_of_context(struct arch_context* c);
        void note_switch(Thread* from, Thread* to);
        // Record context rebuild order without changing machine state.
        void note_ctx_redirect(Thread* t, void (*entry)(void* arg), void* base, size_t size);
        // The last rebuild's arguments. Null / 0 until one happens; cleared by reset().
        extern Thread* g_redirect_target;
        extern void (*g_redirect_entry)(void* arg);
        extern uintptr_t g_redirect_stack_top;
        extern uint32_t g_redirects;
        void note_park();
#if KICKOS_HAVE_ASPACE
        // Domain-release hook for translating fixtures; used by deathspace.
        void note_member_release();
#endif
        void note_irq_save();
        void note_irq_restore();
        // Brackets currently open, counted by the seam's save and restore.
        uint32_t irq_depth();

        // Whether each line's last mask or unmask was an unmask, and that answer for the line
        // arch_irq_route was last handed, taken when it was handed it: -1 for never called.
        extern bool g_line_armed[KICKOS_MAX_IRQ];
        extern int g_routed_armed;
        // arch_irq_clear_pending calls per line.
        extern uint32_t g_line_clears[KICKOS_MAX_IRQ];

#if KICKOS_KERNEL_CORES > 1
        // Simulate switch completion and release the kernel lock after parking.
        // IMMEDIATE parks in arch_switch; DEFERRED waits until arch_idle_wait.
        // Set before rescheduling; reset restores IMMEDIATE.
        enum class SwapMode
        {
            IMMEDIATE,
            DEFERRED
        };
        void set_swap_mode(SwapMode m);
        // A DEFERRED swap's exception exit, as the calling core: parks the outgoing frame if a
        // switch was booked and ends the lock span the booking left owed.
        void exception_exit();

        extern uint32_t g_core;

        bool klock_held();
        void note_klock_acquire();
        void note_klock_release();

        // Committed parks and parks that found the lock free.
        extern uint32_t g_parks_committed;
        extern uint32_t g_parks_without_lock;
        // Count lock releases that expose EXITED before the outgoing frame is saved.
        extern uint32_t g_exit_window_opened;
        // The thread the last committed park saved, and the state it carried there.
        extern Thread* g_park_from;
        extern ThreadState g_park_from_state;

        // Cross-core raises and the peers they named, and raises a core made on itself.
        extern uint32_t g_ipi_sends;
        extern uint32_t g_ipi_send_mask;
        extern uint32_t g_ipi_self_raises;
#endif

        // The waker runs as the selected thread with the parked wait_result poisoned.
        // It must not block: the callback is cleared before invocation.
        using ParkWaker = void (*)(Thread* parked);
        // Set the one-shot waker for the next park.
        void wake_next_park(ParkWaker fn);

        // Run fn once at the next switch, as the incoming thread, once the outgoing frame is
        // parked (above one core, IMMEDIATE mode, with the kernel lock released). One-shot;
        // reset disarms it.
        using SwitchAction = void (*)();
        void run_at_next_switch(SwitchAction fn);

        // Run fn at the specified lock-free gap and trace gaps as gap<n>.
        // Capability teardown opens gaps before and after chunks. Ignore nested gaps
        // inside fn. One-shot; reset disables it.
        using GapAction = void (*)();
        void run_in_chunk_gap(GapAction fn, uint32_t ordinal);
        // Gaps traced since the last run_in_chunk_gap.
        uint32_t gaps_seen();

        // Reset the kernel and start the scheduler with one idle thread. Image 0 then declares
        // nothing.
        void reset();
        // Every pool back to its boot state (tests/unit/common/pools_seam.cc).
        void pools_reset();
        // Image 0's declarations, which image_decl answers, until the next reset.
        void declare(kos_task_decl const* decls, size_t count);
        // Image 0's program, `name`, whose declared tasks' entry threads start at `decl_start`,
        // until the next reset.
        void decl_start(uintptr_t entry);
        // Takes a READY thread off its ready list, or a HANDED one out of every ring entry naming
        // it, by hand. A fixture shortcut no kernel path takes: the kernel parks only a running
        // thread.
        void detach_ready(Thread* t);
#if KICKOS_KERNEL_CORES > 1
        // Rewrites every ring without the HANDOFF entries naming `t`, published ones staying
        // published. Returns whether any did.
        bool unstage(Thread const* t);
#endif
        // A thread the scheduler knows about, READY at `prio`, in fixture storage.
        Thread* spawn(int slot, uint8_t prio);
        // Use ThreadPool storage so exit_current can find the TCB.
        Thread* seat_pool(int slot, uint8_t prio);
        // Poison value for wait_result until the waker supplies a result.
        constexpr intptr_t WAIT_RESULT_POISON = -424242;
        // WAIT_JOIN is parked on no list at all; the tag is the only edge back.
        void park_join(Thread* w, Thread* target);
        Endpoint* endpoint();
        // `t`'s task: one of its own, outside the pool and holding nothing, where no case joined it
        // to one. join_task moves what a case seated on it to the task joined.
        Task* task_of(Thread* t);
        // Attach a real capability table to `t`'s task, unless it has one as wide; fail if the slab
        // cannot supply it.
        void attach_caps(Thread* t, uint32_t width);
        // Seat the authority word of `t`'s task.
        void seat_authority(Thread* t, uint32_t auth);
        // The teardown of `t`, dying, as the last thread of its task.
        void sweep(Thread* t);
        // The task that owns what no case's thread created: it has no thread, and never ends.
        Task* fixture_init();

        // Create a task owned by `creator`'s in the lowest-numbered free declaration record, as a
        // program's create seats one; null and *err KOS_ENOMEM where every record is taken. A
        // creator in no record of the pool is seated in one of its own first (seat_task).
        // Caller holds the lock `held` names.
        Task* task_held(Thread* creator, int* err, Held held);
        // `t`'s task, `t` first joined to a free record in the middle of the pool where its task is
        // in none.
        Task* seat_task(Thread* t);
        // Create a held task in pool slot `slot`, with real holds and references; fail if that
        // slot is taken.
        Task* task(int slot);
        // Join through task_ref and store the task pointer used by membership scans.
        void join_task(Thread* t, Task* tk);
        // A sleeper on the timer delta list. On no wait queue, so the tag is the only edge.
        void park_sleeper(Thread* w, uint64_t deadline_ns);
        // Park a plain sender without CALL_SEND_WAIT priority donation.
        void park_plain_sender(Thread* w, Endpoint* ep);
        // The record of the host word `word` held by `owner`, as a first contended lock leaves
        // it: the word names the owner with KOS_WORD_WAITERS set. A record lives only while it
        // has a waiter, so park one on it before the kernel next acts on it.
        WordRecord* own_mutex(Thread* owner, uint32_t* word);
        // Parked through the word's own address, which is its key at this posture.
        void park_mutex_waiter(Thread* w, WordRecord* m);
        // The plain record of the host word `word`, as a first park leaves it: KOS_WORD_WAITERS
        // set in the word, its count kept. Park a waiter on it before the kernel next acts on it.
        WordRecord* plain_word(uint32_t* word);
        // Parked as KOS_SYS_WORD_WAIT parks, through the word's own address.
        void park_word_waiter(Thread* w, WordRecord* m);
        // Arms a watch of `t` raising bit `bit` of notification `obj` at each of `events`, held by
        // `holder`'s task, seated in the pool (seat_task) and given a capability table where it has
        // none: the watch's handle.
        uint32_t watch_for(Thread* holder, Task* t, int obj, uint32_t bit, uint32_t events);
        // Parked in a notification wait on bit 0 of a notification of its own, which a DEAD watch
        // of `t` raises, `t` marked ended with its members' waits left standing, a state no
        // syscall reaches: lending nothing yet, the next recompute of `t`'s threads lends.
        void park_watch_waiter(Thread* w, Task* t);
        // A notification of `t`'s with one capability to wait counted and none installed, its
        // object handle in *obj.
        Notification* notification_for(Task const* t, int* obj);
        // `w`, not current, parked on `n` for the bits of `mask`, lending nothing.
        void park_on_notification(Thread* w, Notification* n, uint32_t mask);
        // The pending bits of the notification `cap` names in `t`'s table.
        uint32_t pending_on(Thread* t, uint32_t cap);
        // The bits a raise handed `w` that its wait has not answered.
        uint32_t handed_to(Thread const* w);
        // At a translating posture every hold of word_seam.cc fails while set, as a vanished
        // page's does. Reset clears it.
        extern bool g_word_fault;
        // Run sched::exit_current until its final park.
        void run_exit(int code);
        // run_exit for `t` from inside a run_in_chunk_gap action, as another core's or a
        // preempting member's exit runs during a sweep's gap: the outer exit's park arm and
        // the core's current thread are restored after it.
        void run_exit_in_gap(Thread* t, int code);
        // Exit as a contained fault, without a cancellation kind.
        void run_exit_faulted(int code);
        void run_exit_as(int code, sched::ExitCause cause);
        // Run fn, which must reach sched::exit_current, until the final park. The frames the
        // longjmp skips hold brackets the death path has already ended.
        void run_noreturn(void (*fn)());

        // Use only in a GTest death-test child. Redirect panic output to the existing
        // stderr capture pipe without replacing that pipe.
        void fold_stdout_into_stderr();
    }
}

#endif
