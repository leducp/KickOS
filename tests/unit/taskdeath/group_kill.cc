// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Death scoped by kind, and the group kill.
//
// Three claims, and only one of them is a counter:
//   * the SCOPE boundary. A FAULT ends the whole group, because siblings share the address
//     space the faulting thread was writing and no caller is watching a fault, and so do a
//     task-scope exit and the entry's death by any cause; each slays every other member. A
//     non-entry member's cancel ends that member alone; the caller that wants the group has
//     kos_task_kill, which cancels every member itself. Both directions are asserted: a
//     boundary tested one way passes with the group cancel deleted, and tested the other way
//     passes with it unconditional.
//   * the REACH of a cancel. Every park has to end, whatever the primitive under it, or a
//     group kill is only a kill of the threads that happened to park somewhere cancellable.
//   * the ORDER of a member's death against its peers'. Asserted through the fixture's
//     ordered trace, because a counter oracle cannot fail on a reordering, and the thing
//     that would go wrong here is a wake landing before or after the wrong step.
//
// What this gate CANNOT witness: the death POINT. A cancelled thread ends at its next syscall
// entry (kernel/syscall/syscall.cc), and no syscall boundary exists on the host side of the
// K-seam. The arms below assert that a peer is marked and made RUNNABLE; that it then dies is
// the sim's sim_driver_death and the selftest's task arms.

#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/notify.h>
#include <kickos/sched.h>
#include <kickos/sync.h>
#include <kickos/task.h>

#include <kickos/sys/errno.h>

#include "kseam_test.h"

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            class TaskDeath : public KSeam
            {
            };

            // Pool slots, not fixture storage: the group scan and the exit sweep both walk
            // kernel().threads, so a member outside the pool is a member nothing can find. Not
            // ROOT_INDEX, whose thread's end is its task's.
            constexpr int SLOT_DYING = 1;
            constexpr int SLOT_PEER = 2;
            constexpr int SLOT_OTHER = 3;

            // Below the dying thread's, so a wake inside exit_current does NOT switch and the
            // trace stays about the cancel rather than about scheduling.
            constexpr uint8_t PRIO_LOW = 4;
            constexpr uint8_t PRIO_MID = 5;
            constexpr uint8_t PRIO_HIGH = 6;

            uint32_t g_word = 0;

            // `peer` parked on a plain word, as KOS_SYS_WORD_WAIT parks it.
            WordRecord* park_on_word(Thread* peer)
            {
                g_word = 0;
                WordRecord* const m = plain_word(&g_word);
                park_word_waiter(peer, m);
                return m;
            }
        }

        // The SCOPE claim: even a death that ends its whole group reaches that group only.
        TEST_F(TaskDeath, a_lone_member_takes_nobody)
        {
            Task* const alone = task(0);
            Task* const other = task(1);
            Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
            Thread* const stranger = seat_pool(SLOT_OTHER, PRIO_LOW);
            join_task(c, alone);
            join_task(stranger, other);
            kernel().current(kickos_kernel_core()) = c;

            run_exit_faulted(0);

            EXPECT_EQ(stranger->cancel_kind, CANCEL_NONE)
                << "a thread in a DIFFERENT task must not be cancelled by this exit";
            EXPECT_NE(stranger->state, ThreadState::EXITED) << "the stranger keeps running";
        }

        // --- the SCOPE boundary --------------------------------------------------------
        // An ORDINARY RETURN ends one thread. A sibling is a thread of the same process and
        // its own return is what ends it; the task ends when the last member leaves. This is
        // the arm that fails if the group cancel is unconditional, which is what it was while
        // every spawn was alone in its task and the two readings could not be told apart.
        TEST_F(TaskDeath, an_ordinary_return_spares_its_peers)
        {
            Task* const group = task(0);
            Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
            Thread* const peer = seat_pool(SLOT_PEER, PRIO_LOW);
            join_task(c, group);
            join_task(peer, group);
            (void)park_on_word(peer);
            kernel().current(kickos_kernel_core()) = c;

            run_exit(0);

            EXPECT_EQ(peer->cancel_kind, CANCEL_NONE)
                << "a sibling's ordinary return is not a request for this thread to die";
            EXPECT_EQ(peer->state, ThreadState::BLOCKED) << "and it is left parked where it was";
            EXPECT_EQ(peer->wait_kind, WAIT_WORD) << "with its wait edge intact";
            EXPECT_EQ(task_member_count(group), 1u) << "the group outlives the member that left";
        }

        // A COOPERATIVE CANCEL of a member other than the entry ends that member alone:
        // kos_task_kill is the verb for the group and marks every member itself, so propagating
        // here would make a single-thread cancel unexpressible.
        TEST_F(TaskDeath, a_cooperative_cancel_spares_its_peers)
        {
            Task* const group = task(0);
            Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
            Thread* const peer = seat_pool(SLOT_PEER, PRIO_LOW);
            join_task(c, group);
            join_task(peer, group);
            (void)park_on_word(peer);
            c->cancel_kind = CANCEL_ASK;
            kernel().current(kickos_kernel_core()) = c;

            run_exit(0);

            EXPECT_EQ(peer->cancel_kind, CANCEL_NONE)
                << "cancelling a thread does not cancel its peers";
            EXPECT_EQ(peer->state, ThreadState::BLOCKED) << "and leaves them parked";
        }

        // A SLAY of a member other than the entry ends that member alone. The thread and the task
        // slay are two syscalls, and the second cancels every member itself; making
        // a member's slay reach the group would collapse them into one and leave "stop this
        // worker" unexpressible by its own parent.
        TEST_F(TaskDeath, a_slain_member_spares_its_peers)
        {
            Task* const group = task(0);
            Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
            Thread* const peer = seat_pool(SLOT_PEER, PRIO_LOW);
            join_task(c, group);
            join_task(peer, group);
            (void)park_on_word(peer);
            c->cancel_kind = CANCEL_SLAY;
            kernel().current(kickos_kernel_core()) = c;

            run_exit(0);

            EXPECT_EQ(peer->cancel_kind, CANCEL_NONE)
                << "slaying one member is not slaying the group";
            EXPECT_EQ(peer->state, ThreadState::BLOCKED) << "and leaves it parked";
        }

        // A FAULT ends the group, and this is the fault-isolation property: the faulting
        // thread's siblings share the address space it was writing when it died. Each is slain,
        // where a creator holds the task as much as where none does.
        TEST_F(TaskDeath, a_fault_ends_the_whole_task)
        {
            Task* const group = task(0);
            Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
            Thread* const peer = seat_pool(SLOT_PEER, PRIO_LOW);
            join_task(c, group);
            join_task(peer, group);
            (void)park_on_word(peer);
            kernel().current(kickos_kernel_core()) = c;

            run_exit_faulted(0);

            EXPECT_EQ(peer->cancel_kind, CANCEL_SLAY)
                << "a contained fault slays the group it was contained to";
            EXPECT_NE(peer->state, ThreadState::BLOCKED) << "and the park ends";
        }

        // A fault by a thread already cancelled still ends its task: the task takes no member
        // from there on, which is what the spawn path asks, but the cancel was the canceller's
        // doing, so the fault's code is not the task's status.
        TEST_F(TaskDeath, a_cancelled_faulter_ends_the_task_without_a_status)
        {
            Task* const group = task(0);
            Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
            Thread* const peer = seat_pool(SLOT_PEER, PRIO_LOW);
            join_task(c, group);
            join_task(peer, group);
            (void)park_on_word(peer);
            kernel().current(kickos_kernel_core()) = c;
            c->cancel_kind = CANCEL_ASK;
            int32_t const before = group->exit_status;

            run_exit_faulted(KOS_EXIT_FAULT);

            EXPECT_EQ(peer->cancel_kind, CANCEL_SLAY) << "the group is slain";
            EXPECT_EQ(group->exit_status, before) << "and the fault's code is not its status";
            EXPECT_TRUE(task_ended(group)) << "but the task has ended, so a spawn is refused";
        }

        // The ENTRY's own exit ends the task as a process ends when main returns: a peer
        // running no system call, READY here and parked nowhere, is slain, its next resume
        // claimed, and the status the entry exited with is latched.
        TEST_F(TaskDeath, an_entry_exit_slays_a_running_peer_and_latches_its_status)
        {
            Task* const group = task(0);
            Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
            Thread* const peer = seat_pool(SLOT_PEER, PRIO_LOW);
            join_task(c, group);
            join_task(peer, group);
            c->task_role = kickos::TASK_ROLE_ENTRY;
            kernel().current(kickos_kernel_core()) = c;

            run_exit(5);

            EXPECT_EQ(peer->cancel_kind, CANCEL_SLAY)
                << "the peer is slain, its creator holding the task";
            EXPECT_EQ(g_redirect_target, peer)
                << "the exit's pass resumes it in its death stub, so it runs no further "
                   "instruction of its own";
            EXPECT_TRUE(task_ended(group));
            EXPECT_EQ(group->exit_status, 5) << "the entry's code is the task's status";
        }

        // A TASK-SCOPE exit of a member other than the entry, the C library's _exit, ends the
        // task as a fault does, and its code is the task's status: abort() from a worker reads
        // 128 + SIGABRT.
        TEST_F(TaskDeath, a_task_scope_exit_slays_its_peers_and_latches_its_status)
        {
            constexpr int ABORT_STATUS = 134;
            Task* const group = task(0);
            Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
            Thread* const peer = seat_pool(SLOT_PEER, PRIO_LOW);
            join_task(c, group);
            join_task(peer, group);
            (void)park_on_word(peer);
            kernel().current(kickos_kernel_core()) = c;

            run_exit_as(ABORT_STATUS, sched::EXIT_TASK);

            EXPECT_EQ(peer->cancel_kind, CANCEL_SLAY)
                << "a worker's task-scope exit slays the group";
            EXPECT_NE(peer->state, ThreadState::BLOCKED) << "and the peer's park ends";
            EXPECT_TRUE(task_ended(group)) << "the task has ended, so a spawn is refused";
            EXPECT_EQ(group->exit_status, ABORT_STATUS) << "the exit's code is the task's status";
        }

        // A cancelled ENTRY ends its task as its return would: the peer is slain, and the task
        // answers KOS_EXIT_CANCELLED, the cancel being the canceller's doing.
        namespace
        {
            void expect_a_cancelled_entry_ends_the_task(uint8_t kind)
            {
                Task* const group = task(0);
                Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
                Thread* const peer = seat_pool(SLOT_PEER, PRIO_LOW);
                join_task(c, group);
                join_task(peer, group);
                (void)park_on_word(peer);
                c->task_role = kickos::TASK_ROLE_ENTRY;
                c->cancel_kind = kind;
                kernel().current(kickos_kernel_core()) = c;

                run_exit(0);

                EXPECT_EQ(peer->cancel_kind, CANCEL_SLAY) << "the entry's death slays the group";
                EXPECT_NE(peer->state, ThreadState::BLOCKED) << "and the peer's park ends";
                EXPECT_TRUE(task_ended(group)) << "the task has ended, so a spawn is refused";
                EXPECT_EQ(group->exit_status, KOS_EXIT_CANCELLED)
                    << "a cancelled entry's code is not the task's status";
            }
        }

        // An ESSENTIAL thread's end by any cause fails its task: the peer is slain and the task
        // answers KOS_EXIT_FAULT, whatever code the thread left with.
        namespace
        {
            void expect_an_essential_end_fails_the_task(uint8_t kind)
            {
                Task* const group = task(0);
                Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
                Thread* const peer = seat_pool(SLOT_PEER, PRIO_LOW);
                join_task(c, group);
                join_task(peer, group);
                (void)park_on_word(peer);
                c->task_role = kickos::TASK_ROLE_ESSENTIAL;
                c->cancel_kind = kind;
                kernel().current(kickos_kernel_core()) = c;

                run_exit(0);

                EXPECT_EQ(peer->cancel_kind, CANCEL_SLAY) << "an essential thread's death slays the group";
                EXPECT_TRUE(task_ended(group));
                EXPECT_EQ(group->exit_status, KOS_EXIT_FAULT) << "the task fails, its clean exit included";
            }
        }

        // --- a bit handed to the dying thread ------------------------------------------
        namespace
        {
            constexpr uint32_t HANDED_BIT = 1u << 3;

            Thread* g_dying = nullptr;
            bool g_ended_at_switch = false;

            // The peer runs and gives the core back.
            void note_the_end_and_resume()
            {
                g_ended_at_switch = task_ended(g_dying->task);
                kernel().current(kickos_kernel_core()) = g_dying;
            }

            struct Handed
            {
                Task* group;
                Thread* dying;
                Thread* peer;     // of the dying thread's task, above it
                Thread* stranger; // of another task, below it
                Notification* note;
            };

            // `dying` current, handed HANDED_BIT and not run since. Its peer and a stranger wait
            // for that bit.
            Handed hand_a_bit()
            {
                Handed h{};
                h.group = task(0);
                h.dying = seat_pool(SLOT_DYING, PRIO_MID);
                h.peer = seat_pool(SLOT_PEER, PRIO_HIGH);
                h.stranger = seat_pool(SLOT_OTHER, PRIO_LOW);
                join_task(h.dying, h.group);
                join_task(h.peer, h.group);
                Task* const other = task(1);
                join_task(h.stranger, other);
                int obj = 0;
                h.note = notification_for(other, &obj);
                park_on_notification(h.stranger, h.note, HANDED_BIT);
                park_on_notification(h.peer, h.note, HANDED_BIT);
                h.dying->notify_on = h.note;
                h.dying->notify_bits = HANDED_BIT;
                kernel().current(kickos_kernel_core()) = h.dying;
                g_dying = h.dying;
                g_ended_at_switch = false;
                run_at_next_switch(note_the_end_and_resume);
                return h;
            }
        }

        // The peer above the dying thread runs only once the task has ended, and the bit goes to
        // the task that lives on.
        TEST_F(TaskDeath, a_bit_given_back_by_a_death_that_ends_the_task_passes_its_peers_by)
        {
            Handed const h = hand_a_bit();

            run_exit_faulted(0);

            EXPECT_TRUE(g_ended_at_switch) << "a peer ran before its task was ended";
            EXPECT_EQ(h.peer->cancel_kind, CANCEL_SLAY);
            EXPECT_EQ(h.peer->wait_result, -KOS_ECANCELED) << "the peer's wait was answered";
            EXPECT_EQ(handed_to(h.peer), 0u) << "the bit went to a thread the death ends";
            EXPECT_EQ(handed_to(h.stranger), HANDED_BIT) << "and not to the one that lives on";
            EXPECT_EQ(h.note->pending, 0u);
        }

        // A death that ends its thread alone gives the bit to the highest waiter, its peer.
        TEST_F(TaskDeath, a_bit_given_back_by_a_lone_death_goes_to_its_peer)
        {
            Handed const h = hand_a_bit();

            run_exit(0);

            EXPECT_EQ(h.peer->cancel_kind, CANCEL_NONE);
            EXPECT_EQ(handed_to(h.peer), HANDED_BIT);
            EXPECT_EQ(h.stranger->state, ThreadState::BLOCKED);
            EXPECT_EQ(h.note->pending, 0u);
        }

        // The end's own wake frees the notification before the bit is given back.
        TEST_F(TaskDeath, a_notification_freed_while_the_task_ends_takes_no_bit_back)
        {
            static int s_obj;
            Task* const group = task(0);
            Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
            Thread* const peer = seat_pool(SLOT_PEER, PRIO_HIGH);
            join_task(c, group);
            join_task(peer, group);
            (void)park_on_word(peer);
            Notification* const n = notification_for(task(1), &s_obj);
            c->notify_on = n;
            c->notify_bits = HANDED_BIT;
            kernel().current(kickos_kernel_core()) = c;
            g_dying = c;
            run_at_next_switch([] {
                notify_ref_drop(s_obj);
                note_the_end_and_resume();
            });

            run_exit_faulted(0);

            EXPECT_EQ(kernel().notifies.resolve(s_obj), nullptr) << "fixture: nothing freed it";
            EXPECT_EQ(c->notify_on, nullptr);
            EXPECT_EQ(n->pending, 0u) << "the bit went to a freed slot";
        }

        TEST_F(TaskDeath, an_essential_thread_s_exit_fails_its_task)
        {
            expect_an_essential_end_fails_the_task(CANCEL_NONE);
        }

        TEST_F(TaskDeath, a_killed_essential_thread_fails_its_task)
        {
            expect_an_essential_end_fails_the_task(CANCEL_ASK);
        }

        TEST_F(TaskDeath, a_slain_essential_thread_fails_its_task)
        {
            expect_an_essential_end_fails_the_task(CANCEL_SLAY);
        }

        // Cancelled by its task's end, an essential thread leaves the status the end latched.
        TEST_F(TaskDeath, an_essential_thread_ended_with_its_task_keeps_the_task_s_status)
        {
            Task* const group = task(0);
            Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
            Thread* const peer = seat_pool(SLOT_PEER, PRIO_LOW);
            Thread* const stranger = seat_pool(SLOT_OTHER, PRIO_LOW);
            join_task(c, group);
            join_task(peer, group);
            join_task(stranger, task(1));
            c->task_role = kickos::TASK_ROLE_ENTRY;
            peer->task_role = kickos::TASK_ROLE_ESSENTIAL;
            kernel().current(kickos_kernel_core()) = c;
            run_exit(5);
            ASSERT_EQ(group->exit_status, 5);

            kernel().current(kickos_kernel_core()) = peer;
            run_exit(0);

            EXPECT_EQ(group->exit_status, 5) << "the end the entry latched is kept";
        }

        TEST_F(TaskDeath, a_killed_entry_ends_the_task)
        {
            expect_a_cancelled_entry_ends_the_task(CANCEL_ASK);
        }

        TEST_F(TaskDeath, a_slain_entry_ends_the_task)
        {
            expect_a_cancelled_entry_ends_the_task(CANCEL_SLAY);
        }

        // --- the REACH of the cancel ---------------------------------------------------
        // Two members, one exit. The peer is marked AND made runnable, which is what carries
        // it to its own death point.
        TEST_F(TaskDeath, a_member_exit_cancels_its_peer)
        {
            Task* const group = task(0);
            Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
            Thread* const peer = seat_pool(SLOT_PEER, PRIO_LOW);
            join_task(c, group);
            join_task(peer, group);
            (void)park_on_word(peer);
            kernel().current(kickos_kernel_core()) = c;

            run_exit_faulted(0);

            EXPECT_NE(peer->cancel_kind, CANCEL_NONE)
                << "a task-mate is cancelled by its peer's exit";
            EXPECT_NE(peer->state, ThreadState::BLOCKED)
                << "the peer is off its wait queue and runnable, not left parked";
            EXPECT_EQ(peer->wait_kind, WAIT_NONE) << "the wait edge is cleared by the waker";
        }

        // A plain word park: the cancel must reach it, free the record it empties, and leave the
        // word alone, so a later wake still hands its unit to a genuine waiter.
        TEST_F(TaskDeath, a_word_park_is_reached_and_its_word_untouched)
        {
            Task* const group = task(0);
            Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
            Thread* const peer = seat_pool(SLOT_PEER, PRIO_LOW);
            join_task(c, group);
            join_task(peer, group);
            (void)park_on_word(peer);
            uint32_t const parked = g_word;
            kernel().current(kickos_kernel_core()) = c;

            run_exit_faulted(0);

            EXPECT_EQ(g_word, parked) << "the cancel wrote the word";
            EXPECT_EQ(kernel().word_active, nullptr) << "the emptied record was kept";
            EXPECT_EQ(peer->wait_result, -KOS_ECANCELED)
                << "the waker writes the reason even where the primitive cannot report it";
        }

        // An ENDPOINT park unwinds through the endpoint layer, which is a different code path
        // from the plain-queue kinds above.
        TEST_F(TaskDeath, an_endpoint_park_is_reached)
        {
            Task* const group = task(0);
            Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
            Thread* const peer = seat_pool(SLOT_PEER, PRIO_LOW);
            join_task(c, group);
            join_task(peer, group);
            Endpoint* const ep = endpoint();
            park_plain_sender(peer, ep);
            kernel().current(kickos_kernel_core()) = c;

            run_exit_faulted(0);

            EXPECT_TRUE(ep->send_waiters.head == nullptr)
                << "the sender is unlinked from send_waiters";
            EXPECT_EQ(peer->wait_result, -KOS_ECANCELED) << "the sender learns it was cancelled";
            EXPECT_NE(peer->state, ThreadState::BLOCKED) << "and it is no longer parked";
        }

        // A SLEEPER is on the timer delta list and on no wait queue, so the deadline is the
        // thing that has to be dropped. A cancelled sleeper left on the list would be woken a
        // second time by the timer, into a thread that is already dying.
        TEST_F(TaskDeath, a_sleeping_peer_leaves_the_timer_list)
        {
            Task* const group = task(0);
            Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
            Thread* const peer = seat_pool(SLOT_PEER, PRIO_LOW);
            join_task(c, group);
            join_task(peer, group);
            park_sleeper(peer, 1000000u);
            kernel().current(kickos_kernel_core()) = c;

            run_exit_faulted(0);

            EXPECT_FALSE(peer->on_timer) << "the cancel drops the sleeper's deadline";
            EXPECT_NE(peer->state, ThreadState::BLOCKED) << "the sleeper is no longer parked";
            EXPECT_EQ(peer->wait_kind, WAIT_NONE) << "and its wait edge is cleared";
        }

        // A MUTEX waiter donated its priority to the owner. Cancelling it must revert that, or
        // an owner stays boosted by a waiter that is gone, a priority inversion with no
        // waiter to justify it, and the kind of leak nothing later corrects.
        TEST_F(TaskDeath, cancelling_a_mutex_waiter_reverts_the_owners_boost)
        {
            Task* const group = task(0);
            Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
            Thread* const peer = seat_pool(SLOT_PEER, PRIO_HIGH);
            Thread* const owner = seat_pool(SLOT_OTHER, PRIO_LOW);
            join_task(c, group);
            join_task(peer, group);
            uint32_t word = 0;
            WordRecord* const m = own_mutex(owner, &word);
            park_mutex_waiter(peer, m);
            // The donation the real mutex_lock would have made.
            {
                IrqLock lock;
                sched::set_prio(owner, PRIO_HIGH, lock);
            }
            kernel().current(kickos_kernel_core()) = c;

            run_exit_faulted(0);

            EXPECT_EQ(owner->prio, PRIO_LOW)
                << "the owner falls back to its base priority once the waiter is gone";
            EXPECT_EQ(word & ~KOS_WORD_WAITERS, owner->lock_id)
                << "ownership is NOT transferred to a cancelled waiter";
            EXPECT_TRUE(m->waiters.head == nullptr) << "the waiter is off the mutex queue";
            EXPECT_TRUE(kernel().word_active == nullptr and owner->held_list == nullptr)
                << "the record its last waiter left is freed";
        }

        // ORDER, and this is the arm a counter cannot replace. The peer OUTRANKS the dying
        // thread, so the dying guard admits its wake and the switch lands before the rest of
        // the exit, the console reclaim being the next step that leaves a mark; the switch
        // redirects the slain peer into its own exit. Moving the group cancel after the
        // capability sweep reorders this string, and so does a guard that suppresses the wake.
        TEST_F(TaskDeath, a_higher_priority_peer_is_switched_to_before_the_exit_completes)
        {
            Task* const group = task(0);
            Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
            Thread* const peer = seat_pool(SLOT_PEER, PRIO_HIGH);
            join_task(c, group);
            join_task(peer, group);
            (void)park_on_word(peer);
            kernel().current(kickos_kernel_core()) = c;
            trace_reset();

            run_exit_faulted(0);

            EXPECT_STREQ(trace(), "redirect12 switch11>12 reclaim")
                << "the slain peer runs its exit before the rest of this one";
        }

        // The other side of the same guard, and the reason the cancel is safe where it sits: a
        // peer at or below the dying thread's priority is made ready and NOT switched to, so
        // the exit's own final reschedule stays the single switch away. An unguarded wake would
        // put a switch in front of the reclaim here too, and the dying thread would finish its
        // teardown only when something else happened to yield.
        TEST_F(TaskDeath, an_equal_priority_peer_does_not_preempt_the_exit)
        {
            Task* const group = task(0);
            Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
            Thread* const peer = seat_pool(SLOT_PEER, PRIO_MID);
            join_task(c, group);
            join_task(peer, group);
            (void)park_on_word(peer);
            kernel().current(kickos_kernel_core()) = c;
            trace_reset();

            run_exit_faulted(0);

            EXPECT_STREQ(trace(), "reclaim redirect12 switch11>12")
                << "the exit completes first, then hands over once, into the peer's exit";
        }

        // The dying test in thread_cancel_kind is the ONLY thing sparing a thread from its own
        // group's cancel, and it has to cover two directions: the thread whose exit issued the
        // cancel, and a peer already tearing down when a second member goes. Without it the
        // two mark each other, and a second task_release on a slot already at zero is how that
        // becomes a live task decremented to nothing.
        TEST_F(TaskDeath, a_dying_member_is_not_cancelled_by_its_own_group)
        {
            Task* const group = task(0);
            Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
            Thread* const peer = seat_pool(SLOT_PEER, PRIO_LOW);
            Thread* const walker = seat_pool(SLOT_OTHER, PRIO_LOW);
            join_task(c, group);
            join_task(peer, group);
            c->dying = true;
            // No walker is a live member of the group it walks.
            kernel().current(kickos_kernel_core()) = walker;

            IrqLock lock;
            task_cancel_group(group, lock);

            EXPECT_EQ(c->cancel_kind, CANCEL_NONE)
                << "a thread already running its own exit is left alone";
            EXPECT_NE(peer->cancel_kind, CANCEL_NONE)
                << "and the live member IS cancelled by the same scan";
        }

        // --- the death's watch (KOS_TASK_DEAD) -------------------------------------
        // "The group is empty" is a different condition from any member's death, and it is
        // reported by the release that CAUSED it rather than re-derived afterwards: a
        // task's slot is freed inside that call, and a refcount already at zero
        // cannot say whose departure took it there.
        TEST_F(TaskDeath, the_last_member_out_wakes_a_waiter_on_its_death)
        {
            Task* const group = task(0);
            Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
            Thread* const waiter = seat_pool(SLOT_OTHER, PRIO_LOW);
            join_task(c, group);
            park_watch_waiter(waiter, group);
            kernel().current(kickos_kernel_core()) = c;

            run_exit(0);

            EXPECT_EQ(waiter->wait_kind, WAIT_NONE) << "the wait edge is the waker's to clear";
            EXPECT_EQ(handed_to(waiter), 1u) << "the death raised nothing";
            EXPECT_NE(waiter->state, ThreadState::BLOCKED) << "and it is runnable again";
        }

        // The other half: the raise is keyed on the EMPTYING, not on a member's death, so a
        // member leaving a group that still holds peers wakes nobody. Keyed on the member's
        // death, the watch would report DEAD with members still alive.
        TEST_F(TaskDeath, a_death_that_leaves_peers_wakes_no_waiter_on_the_group_s_death)
        {
            Task* const group = task(0);
            Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
            Thread* const peer = seat_pool(SLOT_PEER, PRIO_LOW);
            Thread* const waiter = seat_pool(SLOT_OTHER, PRIO_LOW);
            join_task(c, group);
            join_task(peer, group);
            park_watch_waiter(waiter, group);
            kernel().current(kickos_kernel_core()) = c;

            run_exit(0);

            EXPECT_EQ(waiter->wait_kind, WAIT_NOTIFY) << "still parked";
            EXPECT_EQ(handed_to(waiter), 0u) << "and nothing was raised";
        }

        // The waiter watches a DIFFERENT group, so an emptying it did not ask about must not
        // reach it.
        TEST_F(TaskDeath, an_emptying_wakes_only_the_waiter_on_that_group_s_death)
        {
            Task* const group = task(0);
            Task* const other = task(1);
            Thread* const c = seat_pool(SLOT_DYING, PRIO_MID);
            Thread* const waiter = seat_pool(SLOT_OTHER, PRIO_LOW);
            join_task(c, group);
            park_watch_waiter(waiter, other);
            kernel().current(kickos_kernel_core()) = c;

            run_exit(0);

            EXPECT_EQ(waiter->wait_kind, WAIT_NOTIFY) << "another group's emptying is not its";
            EXPECT_EQ(handed_to(waiter), 0u) << "and raised it nothing";
        }

        // task_cancel_group over a task nothing joined, and over a null task: both are the
        // shapes an EMPTY explicit task presents, which is what kos_task_kill sees when its
        // group never got a member.
        TEST_F(TaskDeath, an_empty_group_cancels_nobody)
        {
            Task* const empty = task(0);
            Thread* const stranger = seat_pool(SLOT_OTHER, PRIO_LOW);
            kernel().current(kickos_kernel_core()) = stranger;

            IrqLock lock;
            task_cancel_group(empty, lock);
            task_cancel_group(nullptr, lock);

            EXPECT_EQ(stranger->cancel_kind, CANCEL_NONE)
                << "a thread in no task at all is not a member";
        }
    }
}
