// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// KOS_SYS_THREAD_SET_PRIORITY and KOS_SYS_THREAD_SET_POLICY over the real syscall_thread.cc,
// sync.cc, sched.cc and time.cc, for a target of the caller's task in every state it can be in: what
// moves is the target's place, what it lends and the timer of the core it runs on.

#include <kickos/endpoint.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/notify.h>
#include <kickos/sched.h>
#include <kickos/sync.h>
#include <kickos/task.h>
#include <kickos/thread.h>
#include <kickos/time.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>

#include "kseam_test.h"
#include "sched_case.h"
#include "stub_seam.h"

extern "C" uint64_t syscall_dispatch(uintptr_t nr, uintptr_t a0, uintptr_t a1, uintptr_t a2,
                                     uintptr_t a3, uintptr_t a4);

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            constexpr uint8_t PRIO_CALLER = 10;
            constexpr uint8_t PRIO_UNDER = 6;
            constexpr uint8_t PRIO_BETWEEN = 8;
            constexpr uint8_t PRIO_ABOVE = 14;
            constexpr uint8_t PRIO_CEILING = 20;
            constexpr uint32_t QUANTUM_NS = 1000000u;
            constexpr uint64_t START_NS = 5000000u;

            constexpr int SLOT_CALLER = 1;
            constexpr int SLOT_TARGET = 2;
            constexpr int SLOT_A = 3;
            constexpr int SLOT_B = 4;

            uint64_t slice_end(uint32_t core = 0)
            {
                return kernel().slice_end_ns[core];
            }

            uint64_t armed(uint32_t core = 0)
            {
                return kernel().timer_armed_ns[core];
            }

            class SysThreadSched : public KSeam
            {
              protected:
                void SetUp() override
                {
                    KSeam::SetUp();
                    g_now_ns = START_NS;
                    group_ = task(0);
                    group_->prio_ceiling = PRIO_CEILING;
                    caller_ = member(SLOT_CALLER, PRIO_CALLER);
                    pass();
                    ASSERT_EQ(running(), caller_) << "fixture: the caller runs";
                }

                Thread* member(int slot, uint8_t prio)
                {
                    Thread* const t = seat_pool(slot, prio);
                    join_task(t, group_);
                    return t;
                }

                static kos_thread_t handle(Thread const* t)
                {
                    IrqLock lock;
                    return kernel().threads.handle_for(kernel().threads.index_of(t));
                }

                static int32_t set_prio(kos_thread_t t, uint32_t prio)
                {
                    return static_cast<int32_t>(
                        syscall_dispatch(KOS_SYS_THREAD_SET_PRIORITY, t, prio, 0, 0, 0));
                }

                static int32_t set_prio(Thread const* t, uint32_t prio)
                {
                    return set_prio(handle(t), prio);
                }

                static int32_t set_policy(kos_thread_t t, uint32_t policy, int64_t quantum_ns)
                {
                    uint64_t const ns = static_cast<uint64_t>(quantum_ns);
                    return static_cast<int32_t>(syscall_dispatch(KOS_SYS_THREAD_SET_POLICY, t, policy,
                                                                 kos_u64_lo(ns), kos_u64_hi(ns), 0));
                }

                static int32_t set_policy(Thread const* t, uint32_t policy, int64_t quantum_ns)
                {
                    return set_policy(handle(t), policy, quantum_ns);
                }

                Task* group_ = nullptr;
                Thread* caller_ = nullptr;
            };

            // Parked in a call its `server` has received, or, on `ep`, that nobody has taken yet.
            void park_call(Thread* caller, Thread* server)
            {
                seat_blocked(caller);
                detach_ready(caller);
                caller->call_state = CALL_REPLY_WAIT;
                caller->wait_result = WAIT_RESULT_POISON;
                reply_donor_park(server, caller);
            }

            void park_call_on(Thread* caller, Endpoint* ep)
            {
                park_plain_sender(caller, ep);
                caller->call_state = CALL_SEND_WAIT;
            }
        }

        // --- the refusals ----------------------------------------------------------------------

        TEST_F(SysThreadSched, a_thread_of_another_task_is_refused_and_untouched)
        {
            Thread* const stranger = seat_pool(SLOT_TARGET, PRIO_UNDER);
            join_task(stranger, task(1));

            EXPECT_EQ(set_prio(stranger, PRIO_BETWEEN), -KOS_EPERM);
            EXPECT_EQ(set_policy(stranger, KOS_POLICY_RR, QUANTUM_NS), -KOS_EPERM);

            EXPECT_EQ(stranger->base_prio, PRIO_UNDER);
            EXPECT_EQ(stranger->prio, PRIO_UNDER);
            EXPECT_EQ(stranger->policy, Policy::FIFO);
            EXPECT_EQ(stranger->quantum_ns, 0u);
        }

        TEST_F(SysThreadSched, a_priority_outside_the_range_or_above_the_ceiling_is_refused)
        {
            Thread* const t = member(SLOT_TARGET, PRIO_UNDER);

            EXPECT_EQ(set_prio(t, 0u), -KOS_EINVAL);
            EXPECT_EQ(set_prio(t, KICKOS_PRIO_MAX + 1u), -KOS_EINVAL);
            EXPECT_EQ(set_prio(t, 0x100u | PRIO_BETWEEN), -KOS_EINVAL);
            EXPECT_EQ(set_prio(t, PRIO_CEILING + 1u), -KOS_EPERM);
            EXPECT_EQ(t->base_prio, PRIO_UNDER);
            EXPECT_EQ(t->prio, PRIO_UNDER);
        }

        TEST_F(SysThreadSched, an_unknown_policy_or_a_quantum_out_of_range_is_refused)
        {
            Thread* const t = member(SLOT_TARGET, PRIO_UNDER);

            EXPECT_EQ(set_policy(t, KOS_POLICY_RR + 1u, 0), -KOS_EINVAL);
            EXPECT_EQ(set_policy(t, 0x100u, 0), -KOS_EINVAL);
            EXPECT_EQ(set_policy(t, KOS_POLICY_RR, -1), -KOS_EINVAL);
            EXPECT_EQ(set_policy(t, KOS_POLICY_RR, int64_t{UINT32_MAX} + 1), -KOS_EINVAL);
            EXPECT_EQ(t->policy, Policy::FIFO);
            EXPECT_EQ(set_policy(t, KOS_POLICY_RR, UINT32_MAX), 0);
            EXPECT_EQ(t->quantum_ns, UINT32_MAX);
        }

        TEST_F(SysThreadSched, a_handle_naming_no_live_thread_is_refused)
        {
            Thread* const t = member(SLOT_TARGET, PRIO_UNDER);
            kos_thread_t const h = handle(t);

            EXPECT_EQ(set_prio(KOS_THREAD_NONE, PRIO_UNDER), -KOS_EBADF);
            EXPECT_EQ(set_policy(KOS_THREAD_NONE, KOS_POLICY_FIFO, 0), -KOS_EBADF);

            kernel().current(kickos_kernel_core()) = t;
            run_exit(0);
            ASSERT_EQ(t->state, ThreadState::EXITED) << "fixture: the target lives";
            kernel().current(kickos_kernel_core()) = caller_;
            EXPECT_EQ(set_prio(h, PRIO_UNDER), -KOS_EBADF);
            EXPECT_EQ(set_policy(h, KOS_POLICY_FIFO, 0), -KOS_EBADF);
        }

        // --- the priority ----------------------------------------------------------------------

        // Not run yet either: it is ready from its create on.
        TEST_F(SysThreadSched, a_ready_thread_raised_above_the_caller_runs_before_the_call_returns)
        {
            Thread* const t = member(SLOT_TARGET, PRIO_UNDER);

            EXPECT_EQ(set_prio(t, PRIO_ABOVE), 0);

            EXPECT_EQ(running(), t);
            EXPECT_EQ(caller_->state, ThreadState::READY);
        }

        TEST_F(SysThreadSched, a_ready_thread_takes_its_place_at_its_new_priority)
        {
            Thread* const t = member(SLOT_TARGET, PRIO_UNDER);
            Thread* const other = member(SLOT_A, PRIO_BETWEEN);

            EXPECT_EQ(set_prio(t, PRIO_BETWEEN + 1u), 0);
            EXPECT_EQ(running(), caller_) << "a thread still below the caller took its core";
            EXPECT_EQ(set_prio(caller_, PRIO_UNDER), 0);
            EXPECT_EQ(running(), t);
            EXPECT_EQ(set_prio(t, PRIO_UNDER), 0);
            EXPECT_EQ(running(), other);
        }

        TEST_F(SysThreadSched, a_caller_that_lowers_itself_keeps_the_core_from_its_new_equals)
        {
            Thread* const equal = member(SLOT_TARGET, PRIO_UNDER);

            EXPECT_EQ(set_prio(caller_, PRIO_UNDER), 0);

            EXPECT_EQ(running(), caller_);
            sched::yield();
            EXPECT_EQ(running(), equal) << "fixture: the equal was not ready";
        }

        TEST_F(SysThreadSched, a_caller_lowered_below_a_ready_thread_stays_ahead_of_its_new_equals)
        {
            Thread* const equal = member(SLOT_TARGET, PRIO_UNDER);
            Thread* const above = member(SLOT_A, PRIO_BETWEEN);

            EXPECT_EQ(set_prio(caller_, PRIO_UNDER), 0);
            ASSERT_EQ(running(), above);
            EXPECT_EQ(set_prio(above, PRIO_UNDER - 1u), 0);

            EXPECT_EQ(running(), caller_);
            sched::yield();
            EXPECT_EQ(running(), equal);
        }

        TEST_F(SysThreadSched, a_sibling_goes_ahead_of_its_new_equals_lowered_and_behind_them_raised)
        {
            Thread* const equal = member(SLOT_A, PRIO_UNDER);
            Thread* const lowered = member(SLOT_TARGET, PRIO_BETWEEN);
            Thread* const raised = member(SLOT_B, PRIO_UNDER - 1u);

            EXPECT_EQ(set_prio(lowered, PRIO_UNDER), 0);
            EXPECT_EQ(set_prio(raised, PRIO_UNDER), 0);
            EXPECT_EQ(set_prio(caller_, PRIO_UNDER - 2u), 0);

            EXPECT_EQ(running(), lowered);
            sched::yield();
            EXPECT_EQ(running(), equal);
            sched::yield();
            EXPECT_EQ(running(), raised);
        }

        TEST_F(SysThreadSched, the_priority_a_thread_has_already_moves_it_nowhere)
        {
            Thread* const first = member(SLOT_A, PRIO_CALLER);
            Thread* const second = member(SLOT_B, PRIO_CALLER);

            EXPECT_EQ(set_prio(caller_, PRIO_CALLER), 0);
            EXPECT_EQ(running(), caller_);
            EXPECT_EQ(set_prio(first, PRIO_CALLER), 0);
            EXPECT_EQ(set_prio(second, PRIO_CALLER), 0);

            sched::yield();
            EXPECT_EQ(running(), first);
            sched::yield();
            EXPECT_EQ(running(), second);
        }

        TEST_F(SysThreadSched, a_caller_lowered_under_a_loan_goes_ahead_of_its_equals_as_the_loan_ends)
        {
            uint32_t word = 0;
            Thread* const equal = member(SLOT_TARGET, PRIO_UNDER);
            WordRecord* const m = own_mutex(caller_, &word);
            Thread* const waiter = member(SLOT_A, PRIO_ABOVE);
            park_mutex_waiter(waiter, m);
            {
                IrqLock lock;
                pi_settle(caller_, lock);
            }
            ASSERT_EQ(caller_->prio, PRIO_ABOVE) << "fixture: the waiter lends";

            EXPECT_EQ(set_prio(caller_, PRIO_UNDER), 0);
            EXPECT_EQ(caller_->prio, PRIO_ABOVE);
            EXPECT_EQ(running(), caller_);
            {
                IrqLock lock;
                thread_abort_park(waiter, -KOS_ETIMEDOUT, lock);
            }
            pass();
            ASSERT_EQ(running(), waiter);
            EXPECT_EQ(set_prio(waiter, PRIO_UNDER - 1u), 0);

            EXPECT_EQ(running(), caller_);
            sched::yield();
            EXPECT_EQ(running(), equal);
        }

        // Or a thread whose slices each run out under a loan could keep its equals from the core for good.
        TEST_F(SysThreadSched, a_caller_lowered_in_a_slice_it_began_under_a_loan_goes_behind_its_equals)
        {
            uint32_t word = 0;
            Thread* const equal = member(SLOT_TARGET, PRIO_UNDER);
            WordRecord* const m = own_mutex(caller_, &word);
            Thread* const waiter = member(SLOT_A, PRIO_ABOVE);
            park_mutex_waiter(waiter, m);
            {
                IrqLock lock;
                pi_settle(caller_, lock);
            }
            ASSERT_EQ(set_policy(caller_, KOS_POLICY_RR, QUANTUM_NS), 0);
            ASSERT_TRUE(caller_->slice_lent) << "fixture: the slice did not begin under the loan";
            ASSERT_EQ(set_prio(waiter, PRIO_UNDER - 1u), 0);
            ASSERT_EQ(caller_->prio, PRIO_CALLER) << "fixture: the loan goes on";
            ASSERT_EQ(running(), caller_);

            EXPECT_EQ(set_prio(caller_, PRIO_UNDER), 0);

            EXPECT_EQ(running(), equal);
        }

        TEST_F(SysThreadSched, a_waiter_s_place_in_a_mutex_s_queue_follows)
        {
            uint32_t word = 0;
            Thread* const owner = member(SLOT_A, PRIO_UNDER);
            WordRecord* const m = own_mutex(owner, &word);
            Thread* const first = member(SLOT_B, PRIO_BETWEEN);
            park_mutex_waiter(first, m);
            Thread* const t = member(SLOT_TARGET, PRIO_UNDER);
            park_mutex_waiter(t, m);

            EXPECT_EQ(set_prio(t, PRIO_BETWEEN + 1u), 0);

            EXPECT_EQ(wq_peek_highest(m->waiters), t);
            EXPECT_EQ(owner->prio, PRIO_BETWEEN + 1u);
            EXPECT_EQ(set_prio(t, PRIO_UNDER), 0);
            EXPECT_EQ(wq_peek_highest(m->waiters), first);
        }

        TEST_F(SysThreadSched, a_waiter_s_place_in_a_notification_s_queue_follows)
        {
            Thread* const first = member(SLOT_A, PRIO_BETWEEN);
            Thread* const t = member(SLOT_TARGET, PRIO_UNDER);
            int obj = 0;
            Notification* const n = notification_for(group_, &obj);
            park_on_notification(first, n, 1u);
            park_on_notification(t, n, 1u);

            EXPECT_EQ(set_prio(t, PRIO_BETWEEN + 1u), 0);
            EXPECT_TRUE(notify_raise(n, 1u));

            EXPECT_EQ(handed_to(t), 1u);
            EXPECT_EQ(first->state, ThreadState::BLOCKED);
        }

        // The members of an ended task run at the priority of who waits for its end.
        TEST_F(SysThreadSched, a_waiter_for_a_task_s_end_lends_its_new_priority_to_that_task)
        {
            Task* const ended = task(1);
            Thread* const last = seat_pool(SLOT_A, PRIO_UNDER);
            join_task(last, ended);
            Thread* const t = member(SLOT_TARGET, PRIO_UNDER);
            park_watch_waiter(t, ended);

            EXPECT_EQ(set_prio(t, PRIO_BETWEEN), 0);
            EXPECT_EQ(last->prio, PRIO_BETWEEN);
            EXPECT_EQ(set_prio(t, PRIO_UNDER), 0);
            EXPECT_EQ(last->prio, PRIO_UNDER);
        }

        TEST_F(SysThreadSched, a_sleeper_keeps_its_deadline_and_wakes_at_its_new_priority)
        {
            Thread* const t = member(SLOT_TARGET, PRIO_UNDER);
            uint64_t const deadline = g_now_ns + QUANTUM_NS;
            park_sleeper(t, deadline);

            EXPECT_EQ(set_prio(t, PRIO_ABOVE), 0);
            EXPECT_EQ(running(), caller_);
            EXPECT_EQ(t->state, ThreadState::BLOCKED) << "the change woke the sleeper";
            EXPECT_EQ(t->deadline_ns, deadline);

            g_now_ns = deadline;
            timer_fires();
            EXPECT_EQ(running(), t);
        }

        TEST_F(SysThreadSched, a_dying_thread_takes_its_new_priority)
        {
            Thread* const t = member(SLOT_TARGET, PRIO_UNDER);
            t->dying = true;

            EXPECT_EQ(set_prio(t, PRIO_ABOVE), 0);

            EXPECT_EQ(running(), t);
        }

        TEST_F(SysThreadSched, a_lent_priority_outlives_a_change_of_the_base_under_it)
        {
            uint32_t word = 0;
            Thread* const t = member(SLOT_TARGET, PRIO_UNDER);
            WordRecord* const m = own_mutex(t, &word);
            Thread* const waiter = member(SLOT_A, PRIO_BETWEEN);
            park_mutex_waiter(waiter, m);
            {
                IrqLock lock;
                pi_settle(t, lock);
            }
            ASSERT_EQ(t->prio, PRIO_BETWEEN) << "fixture: the waiter lends";

            EXPECT_EQ(set_prio(t, PRIO_UNDER - 2u), 0);
            EXPECT_EQ(t->prio, PRIO_BETWEEN) << "a lent priority was lost";
            EXPECT_EQ(set_prio(t, PRIO_BETWEEN + 1u), 0);
            EXPECT_EQ(t->prio, PRIO_BETWEEN + 1u) << "a base above the loan did not count";
            EXPECT_EQ(set_prio(t, PRIO_UNDER - 1u), 0);
            {
                IrqLock lock;
                thread_abort_park(waiter, -KOS_ETIMEDOUT, lock);
            }
            EXPECT_EQ(t->prio, PRIO_UNDER - 1u) << "the end of the loan did not find the new base";
        }

        // target -> a mutex's holder -> a call its server took -> a call no server took yet.
        TEST_F(SysThreadSched, the_whole_chain_the_target_lends_to_follows_both_ways)
        {
            uint32_t word = 0;
            Thread* const t = member(SLOT_TARGET, PRIO_UNDER);
            Thread* const holder = member(SLOT_A, PRIO_UNDER);
            Thread* const server = member(SLOT_B, PRIO_UNDER);
            Thread* const last = member(SLOT_B + 1, PRIO_UNDER);
            Endpoint* const ep = endpoint();
            endpoint_server_set(ep, last);
            park_mutex_waiter(t, own_mutex(holder, &word));
            park_call(holder, server);
            park_call_on(server, ep);

            EXPECT_EQ(set_prio(t, PRIO_BETWEEN), 0);
            EXPECT_EQ(holder->prio, PRIO_BETWEEN);
            EXPECT_EQ(server->prio, PRIO_BETWEEN) << "the raise stopped at a thread in a call";
            EXPECT_EQ(last->prio, PRIO_BETWEEN) << "the raise stopped at a call nobody took yet";

            EXPECT_EQ(set_prio(t, PRIO_UNDER - 1u), 0);
            EXPECT_EQ(holder->prio, PRIO_UNDER);
            EXPECT_EQ(server->prio, PRIO_UNDER) << "a server kept a loan that has ended";
            EXPECT_EQ(last->prio, PRIO_UNDER) << "a server kept a loan that has ended";
        }

        TEST_F(SysThreadSched, a_server_raised_by_its_caller_runs_before_the_call_returns)
        {
            Thread* const server = member(SLOT_A, PRIO_UNDER);
            Thread* const t = member(SLOT_TARGET, PRIO_UNDER);
            park_call(t, server);

            EXPECT_EQ(set_prio(t, PRIO_ABOVE), 0);

            EXPECT_EQ(running(), server);
        }

        // A plain send lends nothing.
        TEST_F(SysThreadSched, a_plain_sender_s_change_leaves_the_server_alone)
        {
            Thread* const server = member(SLOT_A, PRIO_UNDER);
            Thread* const t = member(SLOT_TARGET, PRIO_UNDER);
            Endpoint* const ep = endpoint();
            endpoint_server_set(ep, server);
            park_plain_sender(t, ep);

            EXPECT_EQ(set_prio(t, PRIO_BETWEEN), 0);

            EXPECT_EQ(server->prio, PRIO_UNDER);
        }

        // Two threads each in a call to the other: the walk ends, and so does the raise.
        TEST_F(SysThreadSched, a_change_inside_a_cycle_of_calls_ends)
        {
            Thread* const t = member(SLOT_TARGET, PRIO_UNDER);
            Thread* const other = member(SLOT_A, PRIO_UNDER);
            Endpoint* const mine = endpoint();
            Endpoint* const its = endpoint();
            endpoint_server_set(mine, t);
            endpoint_server_set(its, other);
            park_call_on(t, its);
            park_call_on(other, mine);

            EXPECT_EQ(set_prio(t, PRIO_BETWEEN), 0);
            EXPECT_EQ(t->prio, PRIO_BETWEEN);
            EXPECT_EQ(other->prio, PRIO_BETWEEN);
            EXPECT_EQ(set_prio(t, PRIO_UNDER), 0);
            {
                IrqLock lock;
                thread_abort_park(other, -KOS_ETIMEDOUT, lock);
            }
            EXPECT_EQ(t->prio, PRIO_UNDER);
        }

        // --- the policy and the slice ----------------------------------------------------------

        TEST_F(SysThreadSched, the_running_thread_starts_its_slice_at_once)
        {
            Thread* const equal = member(SLOT_TARGET, PRIO_CALLER);
            ASSERT_EQ(slice_end(), 0u) << "fixture: the caller is not sliced";

            EXPECT_EQ(set_policy(caller_, KOS_POLICY_RR, QUANTUM_NS), 0);

            EXPECT_EQ(slice_end(), g_now_ns + QUANTUM_NS);
            EXPECT_EQ(armed(), g_now_ns + QUANTUM_NS) << "no timer ends the slice";
            g_now_ns = slice_end();
            timer_fires();
            EXPECT_EQ(running(), equal);
        }

        TEST_F(SysThreadSched, the_running_thread_leaves_its_slice_at_once)
        {
            (void)member(SLOT_TARGET, PRIO_CALLER);
            ASSERT_EQ(set_policy(caller_, KOS_POLICY_RR, QUANTUM_NS), 0);
            uint64_t const old_end = slice_end();

            EXPECT_EQ(set_policy(caller_, KOS_POLICY_FIFO, 0), 0);

            EXPECT_EQ(slice_end(), 0u);
            EXPECT_EQ(armed(), UINT64_MAX) << "the old slice still arms the timer";
            g_now_ns = old_end;
            timer_fires();
            EXPECT_EQ(running(), caller_) << "a FIFO thread was rotated out";
        }

        TEST_F(SysThreadSched, a_new_quantum_starts_a_whole_slice_and_the_same_one_nothing)
        {
            ASSERT_EQ(set_policy(caller_, KOS_POLICY_RR, QUANTUM_NS), 0);
            uint64_t const end = slice_end();
            g_now_ns += QUANTUM_NS / 2u;

            EXPECT_EQ(set_policy(caller_, KOS_POLICY_RR, QUANTUM_NS), 0);
            EXPECT_EQ(slice_end(), end) << "setting what it has gave it a fresh slice";

            EXPECT_EQ(set_policy(caller_, KOS_POLICY_RR, QUANTUM_NS / 4u), 0);
            EXPECT_EQ(slice_end(), g_now_ns + QUANTUM_NS / 4u);
            EXPECT_EQ(armed(), g_now_ns + QUANTUM_NS / 4u);
        }

        TEST_F(SysThreadSched, a_preempted_thread_s_next_run_is_a_whole_new_slice)
        {
            Thread* const t = member(SLOT_TARGET, PRIO_ABOVE);
            t->policy = Policy::RR;
            t->quantum_ns = QUANTUM_NS;
            pass();
            ASSERT_EQ(running(), t);
            g_now_ns += QUANTUM_NS / 2u;
            Thread* const high = member(SLOT_A, PRIO_ABOVE + 1u);
            pass();
            ASSERT_EQ(running(), high);
            ASSERT_EQ(t->slice_left_ns, QUANTUM_NS / 2u) << "fixture: a rest is left";

            EXPECT_EQ(set_policy(t, KOS_POLICY_RR, QUANTUM_NS / 4u), 0);
            EXPECT_EQ(slice_end(), 0u) << "the change touched the slice of the running thread";
            EXPECT_EQ(set_prio(high, PRIO_UNDER), 0);

            ASSERT_EQ(running(), t);
            EXPECT_EQ(slice_end(), g_now_ns + QUANTUM_NS / 4u);
        }

        TEST_F(SysThreadSched, a_round_robin_caller_that_lowers_itself_runs_the_rest_of_its_slice)
        {
            Thread* const equal = member(SLOT_TARGET, PRIO_UNDER);
            ASSERT_EQ(set_policy(caller_, KOS_POLICY_RR, QUANTUM_NS), 0);
            uint64_t const end = slice_end();
            g_now_ns += QUANTUM_NS / 2u;

            EXPECT_EQ(set_prio(caller_, PRIO_UNDER), 0);

            EXPECT_EQ(running(), caller_);
            EXPECT_EQ(slice_end(), end);
            g_now_ns = end;
            timer_fires();
            EXPECT_EQ(running(), equal);
        }

        TEST_F(SysThreadSched, a_parked_thread_wakes_under_its_new_policy)
        {
            Thread* const t = member(SLOT_TARGET, PRIO_ABOVE);
            park_sleeper(t, g_now_ns + QUANTUM_NS);

            EXPECT_EQ(set_policy(t, KOS_POLICY_RR, QUANTUM_NS), 0);
            EXPECT_EQ(slice_end(), 0u);

            g_now_ns += QUANTUM_NS;
            timer_fires();
            ASSERT_EQ(running(), t);
            EXPECT_EQ(slice_end(), g_now_ns + QUANTUM_NS);
        }

#if KICKOS_KERNEL_CORES > 1
        // --- a target another core holds -------------------------------------------------------

        namespace
        {
            class SysThreadSchedPeer : public SysThreadSched
            {
              protected:
                void SetUp() override
                {
                    SysThreadSched::SetUp();
                    caller_->affinity = 1u << CORE_ME;
                    target_ = member(SLOT_TARGET, PRIO_BETWEEN);
                    target_->affinity = 1u << CORE_PEER;
                    seat_running_on(target_, CORE_PEER);
                    settle();
                }

                Thread* waits_on_peer(int slot, uint8_t prio)
                {
                    Thread* const t = member(slot, prio);
                    ready_on_peer(t);
                    return t;
                }

                static void peer_timer()
                {
                    AsCore const peer(CORE_PEER);
                    timer_fires();
                }

                Thread* target_ = nullptr;
            };
        }

        TEST_F(SysThreadSchedPeer, a_running_thread_lowered_leaves_its_core_to_the_one_above_it)
        {
            Thread* const waits = waits_on_peer(SLOT_A, PRIO_UNDER);

            EXPECT_EQ(set_prio(target_, PRIO_UNDER - 1u), 0);
            EXPECT_NE(owed_at(CORE_PEER), 0) << "the target's core was not told";
            doorbell();

            EXPECT_EQ(on_peer(), waits);
            EXPECT_EQ(running(), caller_);
        }

        TEST_F(SysThreadSchedPeer, a_running_thread_lowered_there_keeps_that_core_from_its_new_equals)
        {
            Thread* const equal = waits_on_peer(SLOT_A, PRIO_UNDER);

            EXPECT_EQ(set_prio(target_, PRIO_UNDER), 0);
            doorbell();

            EXPECT_EQ(on_peer(), target_);
            EXPECT_EQ(target_->rq_prio, PRIO_UNDER);
            EXPECT_EQ(target_->link.next, &equal->link);
        }

        // The other core runs at the caller's new priority, so it is no better place for it.
        TEST_F(SysThreadSchedPeer, a_caller_free_to_move_stays_ahead_of_its_new_equals_here)
        {
            Thread* const equal = member(SLOT_A, PRIO_UNDER);
            equal->affinity = 1u << CORE_ME;
            Thread* const above = member(SLOT_B, PRIO_BETWEEN);
            above->affinity = 1u << CORE_ME;
            (void)waits_on_peer(SLOT_B + 1, PRIO_UNDER - 2u);
            EXPECT_EQ(set_prio(target_, PRIO_UNDER), 0);
            doorbell();
            caller_->affinity = (1u << CORE_ME) | (1u << CORE_PEER);

            EXPECT_EQ(set_prio(caller_, PRIO_UNDER), 0);
            ASSERT_EQ(running(), above);
            EXPECT_EQ(caller_->queue_core, CORE_ME);
            EXPECT_EQ(set_prio(above, PRIO_UNDER - 1u), 0);

            EXPECT_EQ(running(), caller_);
            EXPECT_EQ(caller_->link.next, &equal->link);
        }

        TEST_F(SysThreadSchedPeer, a_ready_thread_raised_there_takes_that_core)
        {
            Thread* const waits = waits_on_peer(SLOT_A, PRIO_UNDER);

            EXPECT_EQ(set_prio(waits, PRIO_BETWEEN + 1u), 0);
            doorbell();

            EXPECT_EQ(on_peer(), waits);
        }

        // The target waits here, and the thread it lends to runs there.
        TEST_F(SysThreadSchedPeer, what_a_waiter_lends_follows_on_the_other_core)
        {
            Thread* const waits = waits_on_peer(SLOT_A, PRIO_BETWEEN + 1u);
            Thread* const t = member(SLOT_B, PRIO_ABOVE);
            {
                IrqLock lock;
                detach_ready(t);
                seat_blocked(t);
                t->call_state = CALL_REPLY_WAIT;
                reply_donor_park(target_, t);
                pi_settle(target_, lock);
            }
            doorbell();
            ASSERT_EQ(on_peer(), target_) << "fixture: the loan keeps the server on its core";
            ASSERT_EQ(target_->rq_prio, PRIO_ABOVE);

            EXPECT_EQ(set_prio(t, PRIO_UNDER), 0);
            doorbell();

            EXPECT_EQ(target_->prio, PRIO_BETWEEN);
            EXPECT_EQ(on_peer(), waits);
        }

        TEST_F(SysThreadSchedPeer, a_running_thread_starts_its_slice_on_its_own_core)
        {
            Thread* const equal = waits_on_peer(SLOT_A, PRIO_BETWEEN);

            EXPECT_EQ(set_policy(target_, KOS_POLICY_RR, QUANTUM_NS), 0);
            EXPECT_EQ(slice_end(CORE_ME), 0u) << "the slice was started on the caller's core";
            doorbell();

            EXPECT_EQ(slice_end(CORE_PEER), g_now_ns + QUANTUM_NS);
            EXPECT_EQ(armed(CORE_PEER), g_now_ns + QUANTUM_NS) << "no timer ends the slice";
            g_now_ns += QUANTUM_NS;
            peer_timer();
            EXPECT_EQ(on_peer(), equal);
        }

        TEST_F(SysThreadSchedPeer, the_old_slice_s_timer_rotates_no_thread_out_of_a_fifo_run)
        {
            (void)waits_on_peer(SLOT_A, PRIO_BETWEEN);
            ASSERT_EQ(set_policy(target_, KOS_POLICY_RR, QUANTUM_NS), 0);
            doorbell();
            uint64_t const old_end = slice_end(CORE_PEER);
            ASSERT_NE(old_end, 0u);

            EXPECT_EQ(set_policy(target_, KOS_POLICY_FIFO, 0), 0);
            g_now_ns = old_end;
            // Ahead of the doorbell, which the other core may take later.
            peer_timer();

            EXPECT_EQ(on_peer(), target_);
            doorbell();
            EXPECT_EQ(on_peer(), target_);
            EXPECT_EQ(armed(CORE_PEER), UINT64_MAX);
        }

        TEST_F(SysThreadSchedPeer, a_switch_ahead_of_the_doorbell_keeps_no_rest_of_the_old_slice)
        {
            ASSERT_EQ(set_policy(target_, KOS_POLICY_RR, QUANTUM_NS), 0);
            doorbell();
            g_now_ns += QUANTUM_NS / 4u;

            EXPECT_EQ(set_policy(target_, KOS_POLICY_RR, QUANTUM_NS / 2u), 0);
            Thread* const high = waits_on_peer(SLOT_A, PRIO_ABOVE);
            pass_as(CORE_PEER);
            ASSERT_EQ(on_peer(), high);
            doorbell();
            ASSERT_EQ(on_peer(), high);
            {
                AsCore const peer(CORE_PEER);
                ASSERT_EQ(set_prio(high, PRIO_UNDER), 0);
            }

            ASSERT_EQ(on_peer(), target_);
            EXPECT_EQ(slice_end(CORE_PEER), g_now_ns + QUANTUM_NS / 2u);
        }

        // Booked in an interrupt of its core, whose exit starts the slice of a round-robin thread.
        TEST_F(SysThreadSchedPeer, a_thread_made_fifo_before_its_switch_lands_gets_no_slice)
        {
            Thread* const booked = waits_on_peer(SLOT_A, PRIO_ABOVE);
            booked->policy = Policy::RR;
            booked->quantum_ns = QUANTUM_NS;
            {
                AsCore const peer(CORE_PEER);
                g_in_isr = true;
                pass_as(CORE_PEER);
                g_in_isr = false;
            }
            ASSERT_EQ(on_peer(), booked);
            ASSERT_NE(kernel().switch_landing_owed[CORE_PEER], 0u) << "fixture: not landed yet";

            EXPECT_EQ(set_policy(booked, KOS_POLICY_FIFO, 0), 0);
            {
                AsCore const peer(CORE_PEER);
                ktime_land_at_isr_exit();
            }

            EXPECT_EQ(slice_end(CORE_PEER), 0u);
        }

        TEST_F(SysThreadSchedPeer, a_thread_made_round_robin_twice_ahead_of_the_doorbell_has_the_last)
        {
            EXPECT_EQ(set_policy(target_, KOS_POLICY_RR, QUANTUM_NS), 0);
            EXPECT_EQ(set_policy(target_, KOS_POLICY_RR, 2u * QUANTUM_NS), 0);
            EXPECT_EQ(in_flight(CORE_ME, CORE_PEER), 1u) << "one request at a time names a thread";
            doorbell();

            EXPECT_EQ(slice_end(CORE_PEER), g_now_ns + 2u * QUANTUM_NS);
        }

        // Handed toward the other core and not linked there yet.
        TEST_F(SysThreadSchedPeer, a_thread_on_its_way_there_is_linked_at_its_new_priority)
        {
            Thread* const t = member(SLOT_A, PRIO_UNDER);
            park_join(t, caller_);
            t->affinity = 1u << CORE_PEER;
            wake_as(CORE_ME, t);
            ASSERT_EQ(t->state, ThreadState::HANDED) << "fixture: the thread is on its way";

            EXPECT_EQ(set_prio(t, PRIO_ABOVE), 0);
            EXPECT_EQ(set_policy(t, KOS_POLICY_RR, QUANTUM_NS), 0);
            doorbell();

            EXPECT_EQ(on_peer(), t);
            EXPECT_EQ(slice_end(CORE_PEER), g_now_ns + QUANTUM_NS);
        }
#endif
    }
}
