// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A chain of loans C -> M -> L, C in a call to M and M in a call to L, over the real
// syscall_ipc.cc, syscall_thread.cc, cap.cc, sync.cc, sched.cc and time.cc: each way a link of it
// ends gives back what it lent, down to L, and the highest thread ready runs next.

#include <tuple>

#include <kickos/cap.h>
#include <kickos/endpoint.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/reply.h>
#include <kickos/sched.h>
#include <kickos/sync.h>
#include <kickos/task.h>
#include <kickos/thread.h>
#include <kickos/time.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/call_lens.h>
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
            constexpr uint8_t PRIO_L = 4;
            constexpr uint8_t PRIO_M = 6;
            constexpr uint8_t PRIO_BETWEEN = 10;
            constexpr uint8_t PRIO_C = 14;
            constexpr uint8_t PRIO_OVER = 16;
            constexpr uint64_t START_NS = 5000000u;
            constexpr uint64_t LIMIT_NS = 1000000u;

            constexpr int SLOT_L = 1;
            constexpr int SLOT_M = 2;
            constexpr int SLOT_C = 3;
            constexpr int SLOT_BETWEEN = 4;
            constexpr int SLOT_SIBLING = 5;

            // The struct of a receive, in the memory its caller reaches as its stack.
            alignas(64) struct kos_recv g_recv;

            class SysCallChain : public KSeam
            {
              protected:
                // L runs, and what is ready between its own priority and C's runs once C no more
                // lends to it.
                void SetUp() override
                {
                    KSeam::SetUp();
                    g_now_ns = START_NS;
                    (void)seat_pool(0, KICKOS_PRIO_MIN); // the system ends with its last thread
                    group_ = task(0);
                    l_ = member(SLOT_L, PRIO_L);
                    attach_caps(l_, KICKOS_SEAM_CAP_WIDTH);
                    pass();
                    m_ = member(SLOT_M, PRIO_M);
                    c_ = member(SLOT_C, PRIO_C);
                    between_ = member(SLOT_BETWEEN, PRIO_BETWEEN);
                    ASSERT_EQ(running(), l_) << "fixture: L runs";
                }

                Thread* member(int slot, uint8_t prio)
                {
                    Thread* const t = seat_pool(slot, prio);
                    join_task(t, group_);
                    return t;
                }

                // `caller` waits for the answer to a call `server` received.
                static void call(Thread* caller, Thread* server)
                {
                    IrqLock lock;
                    seat_blocked(caller);
                    detach_ready(caller);
                    caller->call_id += REPLY_CALL_STEP;
                    caller->call_rx_cap = 0;
                    caller->call_state = CALL_REPLY_WAIT;
                    caller->wait_result = WAIT_RESULT_POISON;
                    reply_donor_park(server, caller);
                    pi_raise(server, caller->prio, lock);
                }

                // `caller` waits on `ep` in a call nobody has received yet.
                static void call_on(Thread* caller, Endpoint* ep)
                {
                    IrqLock lock;
                    park_plain_sender(caller, ep);
                    caller->call_id += REPLY_CALL_STEP;
                    caller->ipc.len = 0;
                    caller->call_rx_cap = 0;
                    caller->call_state = CALL_SEND_WAIT;
                    pi_raise(ep->server, caller->prio, lock);
                }

                // `waiter` waits for a mutex `holder` holds.
                void lock_mutex(Thread* waiter, Thread* holder)
                {
                    IrqLock lock;
                    park_mutex_waiter(waiter, own_mutex(holder, &word_));
                    pi_raise(holder, waiter->prio, lock);
                }

                static void limit(Thread* t)
                {
                    IrqLock lock;
                    ktime_limit_arm(t, WaitLimit(g_now_ns + LIMIT_NS), lock);
                }

                static void limit_passes()
                {
                    g_now_ns += LIMIT_NS;
                    timer_fires();
                }

                void chain()
                {
                    call(m_, l_);
                    call(c_, m_);
                    ASSERT_EQ(m_->prio, PRIO_C) << "fixture: C lends to M";
                    ASSERT_EQ(l_->prio, PRIO_C) << "fixture: and through M to L";
                    pass();
                    ASSERT_EQ(running(), l_) << "fixture: the loan keeps L on the core";
                }

                // The running thread answers the call `caller` waits in.
                static int32_t answer(Thread const* caller)
                {
                    return static_cast<int32_t>(
                        syscall_dispatch(KOS_SYS_REPLY_RECV, kos_u64_lo(caller->call_id), 0,
                                         kos_call_lens_pack(0, 0), 0, kos_u64_hi(caller->call_id)));
                }

                static int32_t kill(Thread const* t)
                {
                    kos_thread_t h = KOS_THREAD_NONE;
                    {
                        IrqLock lock;
                        h = kernel().threads.handle_for(kernel().threads.index_of(t));
                    }
                    return static_cast<int32_t>(
                        syscall_dispatch(KOS_SYS_THREAD_CANCEL, h, KOS_CANCEL_KILL, 0, 0, 0));
                }

                static int32_t close(uint32_t cap)
                {
                    return static_cast<int32_t>(
                        syscall_dispatch(KOS_SYS_HANDLE_CLOSE, cap, 0, 0, 0, 0));
                }

                static int32_t narrow(uint32_t cap, uint32_t mask)
                {
                    return static_cast<int32_t>(
                        syscall_dispatch(KOS_SYS_CAP_NARROW, cap, mask, 0, 0, 0));
                }

                // C has its answer, or its call's end, and runs; past it, `between_` does and not a
                // thread C no more lends to.
                void expect_c_then_between(intptr_t result)
                {
                    EXPECT_EQ(c_->wait_result, result);
                    ASSERT_EQ(running(), c_);
                    run_exit(0);
                    EXPECT_EQ(running(), between_);
                }

                // An endpoint `server` serves, with two capabilities to receive in the group's
                // table, the second one in spare_.
                Endpoint* served_by(Thread* server)
                {
                    IrqLock lock;
                    Endpoint* const ep = endpoint();
                    Kernel& k = kernel();
                    int const idx = k.endpoints.index_of(ep);
                    int const obj = k.endpoints.handle_for(idx);
                    EXPECT_EQ(cap_install(l_, obj, CapType::CAP_ENDPOINT, CAP_RIGHTS_ALL, &cap_),
                              0);
                    k.endpoints.refs()[idx] = 1;
                    ep->recv_holders = 1;
                    ep->handout_holders = 1;
                    EXPECT_EQ(cap_install_copy(l_, obj, CapType::CAP_ENDPOINT,
                                               CAP_WAIT | CAP_SIGNAL, 0, &spare_),
                              0);
                    endpoint_server_set(ep, server);
                    return ep;
                }

                Task* group_ = nullptr;
                Thread* l_ = nullptr;
                Thread* m_ = nullptr;
                Thread* c_ = nullptr;
                Thread* between_ = nullptr;
                uint32_t word_ = 0;
                uint32_t cap_ = KCAP_INVALID;
                uint32_t spare_ = KCAP_INVALID;
            };
        }

        TEST_F(SysCallChain, the_last_server_s_answer_ends_what_the_chain_lent_it)
        {
            ASSERT_NO_FATAL_FAILURE(chain());

            EXPECT_EQ(answer(m_), 0);

            EXPECT_EQ(l_->prio, PRIO_L);
            EXPECT_EQ(m_->prio, PRIO_C) << "C still waits for M";
            EXPECT_EQ(running(), m_);

            EXPECT_EQ(answer(c_), 0);
            EXPECT_EQ(m_->prio, PRIO_M);
            expect_c_then_between(0);
        }

        // By a thread of its task, M being in its own call.
        TEST_F(SysCallChain, an_answer_to_the_middle_s_caller_ends_the_loan_down_the_chain)
        {
            ASSERT_NO_FATAL_FAILURE(chain());

            EXPECT_EQ(answer(c_), 0);

            EXPECT_EQ(m_->prio, PRIO_M);
            EXPECT_EQ(l_->prio, PRIO_M) << "L keeps a loan whose call is answered";
            expect_c_then_between(0);
        }

        TEST_F(SysCallChain, the_first_caller_s_deadline_ends_the_loan_down_the_chain)
        {
            ASSERT_NO_FATAL_FAILURE(chain());
            limit(c_);

            limit_passes();

            EXPECT_EQ(m_->prio, PRIO_M);
            EXPECT_EQ(l_->prio, PRIO_M);
            expect_c_then_between(-KOS_ETIMEDOUT);
        }

        TEST_F(SysCallChain, a_kill_of_the_first_caller_ends_the_loan_down_the_chain)
        {
            ASSERT_NO_FATAL_FAILURE(chain());

            EXPECT_EQ(kill(c_), 0);

            EXPECT_EQ(m_->prio, PRIO_M);
            EXPECT_EQ(l_->prio, PRIO_M);
            expect_c_then_between(-KOS_ECANCELED);
        }

        TEST_F(SysCallChain, a_kill_of_the_middle_ends_the_last_server_s_loan_alone)
        {
            ASSERT_NO_FATAL_FAILURE(chain());

            EXPECT_EQ(kill(m_), 0);

            EXPECT_EQ(l_->prio, PRIO_L);
            EXPECT_EQ(m_->prio, PRIO_C) << "C still waits for M";
            EXPECT_EQ(m_->wait_result, -KOS_ECANCELED);
            ASSERT_EQ(running(), m_);
            run_exit(0);
            expect_c_then_between(-KOS_EPIPE);
        }

        TEST_F(SysCallChain, the_last_server_s_end_wakes_the_middle_at_what_it_is_lent)
        {
            ASSERT_NO_FATAL_FAILURE(chain());

            run_exit(0);

            EXPECT_EQ(l_->state, ThreadState::EXITED);
            EXPECT_EQ(m_->wait_result, -KOS_EPIPE);
            EXPECT_EQ(m_->prio, PRIO_C);
            ASSERT_EQ(running(), m_);
            EXPECT_EQ(answer(c_), 0);
            EXPECT_EQ(m_->prio, PRIO_M);
            expect_c_then_between(0);
        }

        // M served the endpoint C's call waits on, until a sibling receives there.
        TEST_F(SysCallChain, a_receive_by_a_sibling_ends_the_loan_down_the_chain)
        {
            Endpoint* const ep = served_by(m_);
            call(m_, l_);
            call_on(c_, ep);
            ASSERT_EQ(l_->prio, PRIO_C) << "fixture: C lends through M to L";
            Thread* const sibling = member(SLOT_SIBLING, PRIO_OVER);
            sibling->stack_base = &g_recv;
            sibling->stack_size = sizeof(g_recv);
            pass();
            ASSERT_EQ(running(), sibling);
            g_recv = {};
            g_recv.until = KOS_NEVER;
            g_recv.ep = cap_;

            EXPECT_EQ(static_cast<int32_t>(
                          syscall_dispatch(KOS_SYS_REPLY_RECV, 0, 0, kos_call_lens_pack(0, 0),
                                           reinterpret_cast<uintptr_t>(&g_recv), 0)),
                      0);

            ASSERT_EQ(c_->wait_server(), sibling) << "fixture: the call was not taken";
            EXPECT_EQ(m_->prio, PRIO_M);
            EXPECT_EQ(l_->prio, PRIO_M);
            run_exit(0);
            expect_c_then_between(-KOS_EPIPE);
        }

        // M waits for a mutex L holds in place of a call.
        TEST_F(SysCallChain, a_loan_through_a_call_then_a_mutex_ends_with_the_call)
        {
            lock_mutex(m_, l_);
            call(c_, m_);
            limit(c_);
            ASSERT_EQ(l_->prio, PRIO_C) << "fixture: C lends through M to the mutex's holder";

            limit_passes();

            EXPECT_EQ(m_->prio, PRIO_M);
            EXPECT_EQ(l_->prio, PRIO_M) << "the holder keeps a loan whose call is over";
            expect_c_then_between(-KOS_ETIMEDOUT);
        }

        // --- a loan that ends and readies nobody ------------------------------------------------

        namespace
        {
            enum class Edge
            {
                CALL,
                MUTEX
            };

            enum class Drop
            {
                CLOSE,
                NARROW
            };
        }

        // C waits on an endpoint M serves, and M waits for L, which gives up a right to receive
        // there: M serves it no more, C waits on, and L is the one that falls.
        class SysLoanDropped : public SysCallChain,
                               public ::testing::WithParamInterface<std::tuple<Edge, Drop>>
        {
          protected:
            void lend()
            {
                Endpoint* const ep = served_by(m_);
                if (std::get<0>(GetParam()) == Edge::CALL)
                {
                    call(m_, l_);
                }
                else
                {
                    lock_mutex(m_, l_);
                }
                call_on(c_, ep);
                ASSERT_EQ(l_->prio, PRIO_C) << "fixture: C lends through M to L";
            }

            void drop()
            {
                if (std::get<1>(GetParam()) == Drop::CLOSE)
                {
                    EXPECT_EQ(close(spare_), 0);
                }
                else
                {
                    EXPECT_EQ(narrow(spare_, CAP_SIGNAL), 0);
                }
                EXPECT_EQ(m_->prio, PRIO_M);
                EXPECT_EQ(l_->prio, PRIO_M);
                EXPECT_EQ(c_->state, ThreadState::BLOCKED) << "a receiver can still come";
            }
        };

        TEST_P(SysLoanDropped, the_thread_that_ends_its_own_loan_leaves_the_core)
        {
            ASSERT_NO_FATAL_FAILURE(lend());
            pass();
            ASSERT_EQ(running(), l_) << "fixture: the loan keeps L on the core";

            drop();

            EXPECT_EQ(running(), between_) << "L keeps the core below a ready thread";
        }

        INSTANTIATE_TEST_SUITE_P(Each, SysLoanDropped,
                                 ::testing::Combine(::testing::Values(Edge::CALL, Edge::MUTEX),
                                                    ::testing::Values(Drop::CLOSE, Drop::NARROW)));

#if KICKOS_KERNEL_CORES > 1
        // --- L runs on another core -------------------------------------------------------------

        namespace
        {
            // `l` runs there at what it is lent, `between` ready behind it, and `here` runs here.
            void run_on_peer(Thread* l, Thread* between, Thread* here)
            {
                here->affinity = 1u << CORE_ME;
                seat_running_on(here, CORE_ME);
                l->affinity = 1u << CORE_PEER;
                seat_running_on(l, CORE_PEER);
                ready_on_peer(between);
                settle();
                pass_as(CORE_PEER);
                ASSERT_EQ(on_peer(), l) << "fixture: the loan keeps L on its core";
                ASSERT_EQ(running(), here);
            }
        }

        TEST_F(SysCallChain, the_first_caller_s_deadline_here_lowers_the_last_server_there)
        {
            Thread* const here = member(SLOT_SIBLING, PRIO_L);
            c_->affinity = 1u << CORE_ME;
            call(m_, l_);
            call(c_, m_);
            limit(c_);
            ASSERT_NO_FATAL_FAILURE(run_on_peer(l_, between_, here));

            limit_passes();
            EXPECT_NE(owed_at(CORE_PEER), 0) << "L's core was not told";
            doorbell();

            EXPECT_EQ(l_->prio, PRIO_M);
            EXPECT_EQ(on_peer(), between_);
            EXPECT_EQ(running(), c_);
        }

        TEST_P(SysLoanDropped, the_last_server_leaves_another_core_too)
        {
            Thread* const here = member(SLOT_SIBLING, PRIO_L);
            ASSERT_NO_FATAL_FAILURE(lend());
            ASSERT_NO_FATAL_FAILURE(run_on_peer(l_, between_, here));

            drop();
            EXPECT_NE(owed_at(CORE_PEER), 0) << "L's core was not told";
            doorbell();

            EXPECT_EQ(on_peer(), between_);
            EXPECT_EQ(running(), here);
        }
#endif
    }
}
