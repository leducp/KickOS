// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What a task owns: the end of one of its threads ends nothing, and the end of the task ends every
// task it still owns. The refusals of the system calls are the selftest's, syscall_thread.cc not
// being in this set of sources.

#include <kickos/domain.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/sched.h>
#include <kickos/task.h>

#include <unistd.h>

#include "kseam_test.h"

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            class OwnerHold : public KSeam
            {
            };

            // Pool slots. Slot 0 is root's.
            constexpr int SLOT_BYSTANDER = 0;
            constexpr int SLOT_CREATOR = 1;
            constexpr int SLOT_MEMBER = 2;
            constexpr int SLOT_SIBLING = 3;

            constexpr uint8_t PRIO_LOW = 4;
            constexpr uint8_t PRIO_MID = 5;

            // A live thread the exit path can leave behind, so an arm does not take the
            // last-thread-out path (karch_seam.cc's kickos_terminate).
            Thread* bystander()
            {
                return seat_pool(SLOT_BYSTANDER, PRIO_LOW);
            }

            Task* create_for(Thread* creator)
            {
                int err = 0;
                IrqLock lock;
                return task_held(creator, &err, lock);
            }

            void exits(Thread* t)
            {
                kernel().current(kickos_kernel_core()) = t;
                run_exit(0);
            }
        }

        TEST_F(OwnerHold, the_end_of_the_thread_that_made_a_task_ends_nothing)
        {
            bystander();
            Thread* const creator = seat_pool(SLOT_CREATOR, PRIO_MID);
            Task* const group = create_for(creator);
            ASSERT_NE(group, nullptr);
            Thread* const member = seat_pool(SLOT_MEMBER, PRIO_LOW);
            join_task(member, group);
            Thread* const sibling = seat_pool(SLOT_SIBLING, PRIO_LOW);
            join_task(sibling, creator->task);
            kos_task_t const handle = task_handle(group);

            exits(creator);

            EXPECT_EQ(member->cancel_kind, CANCEL_NONE);
            EXPECT_FALSE(task_ended(group));
            EXPECT_EQ(task_resolve(handle), group);
            EXPECT_TRUE(task_owned_by(group, sibling->task)) << "a sibling may still end it";

            exits(sibling);

            EXPECT_EQ(member->cancel_kind, CANCEL_SLAY) << "it outlived its owner";
            EXPECT_TRUE(task_ended(group));
        }

        // The owner's number is its slot's, so the slot waits for what it owned.
        TEST_F(OwnerHold, the_slot_of_a_dead_owner_waits_for_the_tasks_it_owned)
        {
            bystander();
            Thread* const creator = seat_pool(SLOT_CREATOR, PRIO_MID);
            Task* const group = create_for(creator);
            ASSERT_NE(group, nullptr);
            creator->task_role = TASK_ROLE_ENTRY;
            Task* const owner = creator->task;
            size_t const decl = static_cast<size_t>(KICKOS_SEAM_TASKS - (owner - kernel().tasks().base));
            Thread* const member = seat_pool(SLOT_MEMBER, PRIO_LOW);
            join_task(member, group);
            kos_task_t const handle = task_handle(group);

            exits(creator);
            EXPECT_EQ(task_member_count(group), 1) << "its live member, slain, is one until it has left";
            EXPECT_EQ(task_decl_state(decl), -KOS_EAGAIN) << "a successor would own a stranger's task";

            exits(member);
            EXPECT_EQ(task_resolve(handle), nullptr);
            EXPECT_FALSE(task_owned_by(group, owner));
            EXPECT_EQ(task_decl_state(decl), 0);
        }

        namespace
        {
            // `depth` tasks, each owned by the one before it, the first by `creator`'s, each with one
            // thread, from SLOT_MEMBER up.
            constexpr int DEPTH = 3;
            struct Chain
            {
                Task* task[DEPTH] = {};
                Thread* thread[DEPTH] = {};
                kos_task_t handle[DEPTH] = {};
            };

            Chain chain_under(Thread* creator)
            {
                Chain c;
                Thread* above = creator;
                for (int i = 0; i < DEPTH; i++)
                {
                    c.task[i] = create_for(above);
                    c.thread[i] = seat_pool(SLOT_MEMBER + i, PRIO_LOW);
                    join_task(c.thread[i], c.task[i]);
                    c.thread[i]->task_role = TASK_ROLE_ENTRY;
                    c.handle[i] = task_handle(c.task[i]);
                    above = c.thread[i];
                }
                return c;
            }

            int state_of(Thread* owner, kos_task_t t)
            {
                kernel().current(kickos_kernel_core()) = owner;
                int32_t status = 0;
                return task_state_call(t, &status);
            }

            size_t decl_of(Task const* t)
            {
                return static_cast<size_t>(KICKOS_SEAM_TASKS - (t - kernel().tasks().base));
            }
        }

        // Each thread leaves before the tasks its own one owned: the last of the last child reports
        // them all.
        TEST_F(OwnerHold, a_task_is_dead_once_every_task_below_it_is_gone)
        {
            bystander();
            Thread* const creator = seat_pool(SLOT_CREATOR, PRIO_MID);
            Chain const c = chain_under(creator);
            int note = 0;
            {
                IrqLock lock;
                (void)notification_for(creator->task, &note);
                task_watch_arm(c.task[0], note, 0u, KOS_TASK_DEAD, lock);
            }
            Notification const* const n = kernel().notifies.resolve(note);

            exits(c.thread[0]);
            EXPECT_EQ(state_of(creator, c.handle[0]), KOS_TASK_ENDED) << "dead over a live grandchild";
            EXPECT_EQ(n->pending, 0u);
            EXPECT_EQ(task_decl_state(decl_of(c.task[0])), -KOS_EAGAIN);

            exits(c.thread[1]);
            EXPECT_EQ(state_of(creator, c.handle[0]), KOS_TASK_ENDED) << "dead over a live grandchild";
            EXPECT_EQ(task_owned_by(c.task[1], c.task[0]), true) << "its number went to another task";
            EXPECT_EQ(n->pending, 0u);

            exits(c.thread[2]);
            EXPECT_EQ(state_of(creator, c.handle[0]), KOS_TASK_DEAD | KOS_TASK_ENDED);
            EXPECT_EQ(n->pending, 1u);
            for (int i = 0; i < DEPTH; i++)
            {
                EXPECT_EQ(task_decl_state(decl_of(c.task[i])), 0) << "level " << i;
            }
            EXPECT_EQ(task_resolve(c.handle[1]), nullptr);
            EXPECT_EQ(task_resolve(c.handle[2]), nullptr);
        }

        // The other order: each child is gone while its owner's last thread still tears down.
        TEST_F(OwnerHold, a_child_gone_first_leaves_the_report_to_its_owner)
        {
            bystander();
            Thread* const creator = seat_pool(SLOT_CREATOR, PRIO_MID);
            Chain const c = chain_under(creator);
            {
                IrqLock lock;
                task_drop_hold(c.task[1], lock);
            }
            exits(c.thread[2]);
            exits(c.thread[1]);
            EXPECT_EQ(task_resolve(c.handle[1]), nullptr);
            EXPECT_EQ(state_of(creator, c.handle[0]), KOS_TASK_LIVE) << "a child's death ended its owner";

            exits(c.thread[0]);
            EXPECT_EQ(state_of(creator, c.handle[0]), KOS_TASK_DEAD | KOS_TASK_ENDED);
        }

        // Let go of between its last thread and its last child: the record stays, for the child
        // names it.
        TEST_F(OwnerHold, a_kill_of_a_task_that_waits_for_its_children_frees_it_with_the_last)
        {
            bystander();
            Thread* const creator = seat_pool(SLOT_CREATOR, PRIO_MID);
            Chain const c = chain_under(creator);
            exits(c.thread[0]);
            {
                IrqLock lock;
                task_drop_hold(c.task[0], lock);
            }
            EXPECT_EQ(task_resolve(c.handle[0]), c.task[0]);
            EXPECT_EQ(task_decl_state(decl_of(c.task[0])), -KOS_EAGAIN);

            exits(c.thread[1]);
            exits(c.thread[2]);
            EXPECT_EQ(task_resolve(c.handle[0]), nullptr);
            EXPECT_EQ(task_decl_state(decl_of(c.task[0])), 0);
        }

        // No member to hold it, so the drop frees the slot outright. The generation bump is
        // what stops the handle resolving onto the next task to land here.
        TEST_F(OwnerHold, an_empty_group_dies_with_its_owner)
        {
            bystander();
            Thread* const creator = seat_pool(SLOT_CREATOR, PRIO_MID);
            Task* const group = create_for(creator);
            ASSERT_NE(group, nullptr);
            Domain* const dom = task_domain(group);
            kos_task_t const handle = task_handle(group);
            ASSERT_EQ(domain_refs(dom), 1u);

            kernel().current(kickos_kernel_core()) = creator;
            run_exit(0);

            EXPECT_NE(task_handle(group), handle) << "the slot went back";
            EXPECT_EQ(domain_refs(dom), 0u) << "and so did its domain reference";
            Thread* const successor = seat_pool(SLOT_CREATOR, PRIO_MID);
            Task* const reused = create_for(successor);
            ASSERT_EQ(reused, group) << "the freed slot is the first one free_slot finds";
            EXPECT_NE(task_handle(reused), handle)
                << "and the stale handle still misses it: the generation moved";
        }

        TEST_F(OwnerHold, a_strangers_death_leaves_the_hold_alone)
        {
            bystander();
            Thread* const creator = seat_pool(SLOT_CREATOR, PRIO_MID);
            Task* const group = create_for(creator);
            ASSERT_NE(group, nullptr);
            Thread* const stranger = seat_pool(SLOT_MEMBER, PRIO_LOW);

            kernel().current(kickos_kernel_core()) = stranger;
            run_exit(0);

            EXPECT_TRUE(task_owned_by(group, creator->task)) << "a stranger's exit is not the owner's";
        }

        TEST_F(OwnerHold, an_emptied_group_outlives_its_members)
        {
            bystander();
            Thread* const creator = seat_pool(SLOT_CREATOR, PRIO_MID);
            Task* const group = create_for(creator);
            ASSERT_NE(group, nullptr);
            kos_task_t const handle = task_handle(group);
            Thread* const member = seat_pool(SLOT_MEMBER, PRIO_LOW);
            join_task(member, group);

            kernel().current(kickos_kernel_core()) = member;
            run_exit(0);

            ASSERT_EQ(task_member_count(group), 0) << "the group is empty";
            EXPECT_TRUE(task_owned_by(group, creator->task)) << "and still its owner's to read";
            EXPECT_EQ(task_resolve(handle), group) << "so the handle still resolves";

            kernel().current(kickos_kernel_core()) = creator;
            run_exit(0);

            EXPECT_EQ(task_resolve(handle), nullptr) << "the owner's end is what lets go of it";
        }

        // The init's end ends every task it owns and, once they are gone, the system, with the
        // init's own status: the last thread out is a slain one.
        TEST_F(OwnerHold, the_init_s_fault_ends_the_system_with_its_status)
        {
            Thread* const init = seat_pool(SLOT_BYSTANDER, PRIO_LOW);
            int err = 0;
            {
                IrqLock lock;
                Task* const own = task_for(0, &err);
                ASSERT_NE(own, nullptr);
                task_ref(own);
                task_member_join(own, init, SLOT_BYSTANDER);
            }
            Task* const group = create_for(init);
            ASSERT_NE(group, nullptr);
            Thread* const member = seat_pool(SLOT_MEMBER, PRIO_LOW);
            join_task(member, group);
            kernel().current(kickos_kernel_core()) = init;
            run_exit_faulted(KOS_EXIT_FAULT);
            EXPECT_EQ(member->cancel_kind, CANCEL_SLAY);
            EXPECT_EXIT(
                {
                    dup2(STDERR_FILENO, STDOUT_FILENO);
                    kernel().live = 1;
                    kernel().current(kickos_kernel_core()) = member;
                    run_exit(KOS_EXIT_CANCELLED);
                },
                ::testing::ExitedWithCode(1), "kickos_terminate\\(139\\)");
        }

        TEST_F(OwnerHold, a_second_owners_hold_outlives_the_first_owners_end)
        {
            bystander();
            Thread* const first = seat_pool(SLOT_CREATOR, PRIO_MID);
            Task* const first_group = create_for(first);
            ASSERT_NE(first_group, nullptr);
            Thread* const second = seat_pool(SLOT_MEMBER, PRIO_MID);
            Task* const second_group = create_for(second);
            ASSERT_NE(second_group, nullptr);
            ASSERT_NE(first_group, second_group);
            kos_task_t const first_handle = task_handle(first_group);
            kos_task_t const second_handle = task_handle(second_group);

            exits(first);
            EXPECT_NE(task_handle(first_group), first_handle);
            EXPECT_TRUE(task_owned_by(second_group, second->task)) << "it is another task's";

            exits(second);
            EXPECT_NE(task_handle(second_group), second_handle);
        }

        // The tasks owned before and after a dropped one are still there for the owner's end to find.
        TEST_F(OwnerHold, a_hold_dropped_leaves_the_others_to_the_owners_end)
        {
            bystander();
            Thread* const creator = seat_pool(SLOT_CREATOR, PRIO_MID);
            Task* groups[3] = {};
            for (Task*& g : groups)
            {
                g = create_for(creator);
                ASSERT_NE(g, nullptr);
            }
            Thread* const member = seat_pool(SLOT_MEMBER, PRIO_LOW);
            join_task(member, groups[0]);
            {
                IrqLock lock;
                task_drop_hold(groups[1], lock);
            }
            ASSERT_TRUE(task_owned_by(groups[0], creator->task));
            ASSERT_FALSE(task_owned_by(groups[1], creator->task));
            ASSERT_TRUE(task_owned_by(groups[2], creator->task));
            kos_task_t const last = task_handle(groups[2]);

            exits(creator);

            EXPECT_EQ(member->cancel_kind, CANCEL_SLAY);
            EXPECT_NE(task_handle(groups[2]), last);
        }

        TEST_F(OwnerHold, the_owner_hold_is_a_domain_reference_of_its_own)
        {
            bystander();
            Thread* const creator = seat_pool(SLOT_CREATOR, PRIO_MID);
            Task* const group = create_for(creator);
            ASSERT_NE(group, nullptr);
            Domain* const dom = task_domain(group);
            EXPECT_EQ(domain_refs(dom), 1u) << "the owner's, taken at create";
            Thread* const member = seat_pool(SLOT_MEMBER, PRIO_LOW);
            join_task(member, group);
            EXPECT_EQ(domain_refs(dom), 2u) << "the group's, taken when it became non-empty";

            kernel().current(kickos_kernel_core()) = creator;
            run_exit(0);

            EXPECT_EQ(domain_refs(dom), 2u) << "the member is still running off these regions";
            EXPECT_EQ(task_domain(group), dom) << "and the task still names the domain";

            kernel().current(kickos_kernel_core()) = member;
            run_exit(0);

            EXPECT_EQ(domain_refs(dom), 0u) << "the last member out returns it";
            EXPECT_EQ(task_domain(group), nullptr) << "and the freed slot names nothing";
        }
    }
}
