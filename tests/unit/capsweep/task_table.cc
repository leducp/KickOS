// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// One capability table for every thread of a task: what a close or a narrow by one thread does to
// a sibling that receives or serves on the same endpoint, what is left when a thread ends, and
// what is freed when the last one does.

#include "../common/seam_pools.h"

#include <kickos/budget.h>
#include <kickos/cap.h>
#include <kickos/endpoint.h>
#include <kickos/instance.h>
#include <kickos/irq.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/notify.h>
#include <kickos/sched.h>
#include <kickos/sync.h>
#include <kickos/task.h>
#include <kickos/thread.h>

#include <kickos/sys/errno.h>

#include "kseam_test.h"

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            constexpr uint8_t PRIO_LOW = 3;
            constexpr uint8_t PRIO_CLOSER = 5;
            constexpr uint8_t PRIO_SIBLING = 4;
            constexpr uint8_t PRIO_ABOVE = 8;

            class TaskTable : public KSeam
            {
              protected:
                void SetUp() override
                {
                    KSeam::SetUp();
                    (void)seat_pool(0, PRIO_LOW); // never exits: the system ends with its last thread
                    group_ = task(0);
                    closer_ = member(1, PRIO_CLOSER);
                    attach_caps(closer_, KICKOS_SEAM_CAP_WIDTH);
                    make_current(closer_);
                }

                Thread* member(int slot, uint8_t prio)
                {
                    Thread* const t = seat_pool(slot, prio);
                    join_task(t, group_);
                    return t;
                }

                static void make_current(Thread* t)
                {
                    IrqLock lock;
                    sched::reschedule(nullptr, lock);
                    ASSERT_EQ(sched::current(), t) << "fixture: another thread runs";
                }

                // An endpoint of the group's, its one capability in ep_cap_.
                void open(uint8_t rights = CAP_RIGHTS_ALL)
                {
                    ep_ = endpoint();
                    Kernel& k = kernel();
                    int const idx = k.endpoints.index_of(ep_);
                    IrqLock lock;
                    ASSERT_EQ(cap_install(closer_, k.endpoints.handle_for(idx), CapType::CAP_ENDPOINT,
                                          rights, &ep_cap_),
                              0);
                    k.endpoints.refs()[idx] = 1;
                    ep_->recv_holders = 1;
                    ep_->handout_holders = 1;
                }

                int obj() const
                {
                    return kernel().endpoints.handle_for(kernel().endpoints.index_of(ep_));
                }

                // `t` parked receiving on ep_, its last server.
                void park_receiver(Thread* t)
                {
                    IrqLock lock;
                    endpoint_server_set(ep_, t);
                    detach_ready(t);
                    seat_blocked(t);
                    t->wait_result = WAIT_RESULT_POISON;
                    t->wait_kind = WAIT_EP_RECV;
                    t->wait_obj = ep_;
                    t->wait_queue = &ep_->recv_waiters;
                    ep_->recv_waiters.push_back(&t->link);
                }

                static int close(Thread* c, uint32_t cap)
                {
                    IrqLock lock;
                    return handle_close(c, cap, lock);
                }

                static int narrow(Thread* c, uint32_t cap, uint32_t mask)
                {
                    IrqLock lock;
                    return cap_narrow(c, cap, mask, lock);
                }

                uint32_t usage(BudgetKind kind)
                {
                    IrqLock lock;
                    return task_usage(group_, kind);
                }

                Task* group_ = nullptr;
                Thread* closer_ = nullptr;
                Endpoint* ep_ = nullptr;
                uint32_t ep_cap_ = KCAP_INVALID;
            };

            Thread* g_seen_by = nullptr;
            CapEntry* g_seen_entry = nullptr;
            bool g_seen = false;
        }

        TEST_F(TaskTable, the_last_close_ends_a_sibling_s_receive)
        {
            open();
            Thread* const w = member(2, PRIO_SIBLING);
            park_receiver(w);
            EXPECT_EQ(close(closer_, ep_cap_), 0);
            EXPECT_EQ(w->wait_result, -KOS_EBADF);
            EXPECT_EQ(w->wait_kind, WAIT_NONE);
            EXPECT_EQ(w->state, ThreadState::READY);
            EXPECT_EQ(w->served_head, EP_SERVED_NONE) << "it serves an endpoint that is gone";
            EXPECT_EQ(usage(BudgetKind::ENDPOINTS), 0u) << "the endpoint outlived its last capability";
        }

        TEST_F(TaskTable, giving_up_the_right_to_receive_ends_a_sibling_s_receive)
        {
            open();
            Thread* const w = member(2, PRIO_SIBLING);
            park_receiver(w);
            EXPECT_EQ(narrow(closer_, ep_cap_, CAP_SIGNAL | CAP_HANDOUT), 0);
            EXPECT_EQ(w->wait_result, -KOS_EBADF);
            EXPECT_EQ(ep_->server, nullptr);
            EXPECT_TRUE(endpoint_servable(ep_)) << "the handout right can seat another receiver";
        }

        // Another task holds the right too: the endpoint still has a receiver, this task's thread.
        TEST_F(TaskTable, a_copy_in_another_task_keeps_a_receive_waiting_until_it_goes_too)
        {
            open();
            Thread* const other = seat_pool(3, PRIO_LOW);
            join_task(other, task(1));
            attach_caps(other, KICKOS_SEAM_CAP_WIDTH);
            uint32_t copy = KCAP_INVALID;
            {
                IrqLock lock;
                ASSERT_EQ(cap_install_copy(other, obj(), CapType::CAP_ENDPOINT, CAP_WAIT, 0, &copy), 0);
            }
            Thread* const w = member(2, PRIO_SIBLING);
            park_receiver(w);
            EXPECT_EQ(close(closer_, ep_cap_), 0);
            EXPECT_EQ(w->state, ThreadState::BLOCKED);
            EXPECT_EQ(ep_->server, nullptr) << "a thread whose task closed its capability serves on";
            EXPECT_EQ(close(other, copy), 0);
            EXPECT_EQ(w->wait_result, -KOS_EBADF);
        }

        // The woken receiver takes the CPU inside the close. It must find the handle closed and the
        // slot free, or a close of its own would close a second time.
        TEST_F(TaskTable, a_receiver_the_close_wakes_finds_the_close_done)
        {
            open();
            Thread* const w = member(2, PRIO_ABOVE);
            park_receiver(w);
            g_seen_by = w;
            g_seen_entry = cap_slot(group_->caps.chunks, ep_cap_ & KCAP_INDEX_MASK);
            g_seen = false;
            run_at_next_switch([]() {
                EXPECT_EQ(sched::current(), g_seen_by) << "fixture: the receiver was not switched in";
                EXPECT_EQ(g_seen_entry->type, static_cast<uint8_t>(CapType::CAP_EMPTY));
                EXPECT_EQ(kernel().endpoints.refs()[0], 0u) << "the closer still owes its reference";
                g_seen = true;
            });
            EXPECT_EQ(close(closer_, ep_cap_), 0);
            EXPECT_TRUE(g_seen) << "the close did not switch to the receiver above it";
        }

        // A sibling serving at a priority a queued caller lent it gives it back at the close.
        TEST_F(TaskTable, a_close_gives_back_what_the_callers_lent_a_sibling)
        {
            open();
            uint32_t second = KCAP_INVALID;
            {
                IrqLock lock;
                // A second capability to receive, so the endpoint and its callers stay.
                ASSERT_EQ(cap_install_copy(closer_, obj(), CapType::CAP_ENDPOINT, CAP_WAIT, 0, &second),
                          0);
            }
            Thread* const server = member(2, PRIO_SIBLING);
            {
                IrqLock lock;
                endpoint_server_set(ep_, server);
            }
            Thread* const caller = seat_pool(4, PRIO_ABOVE);
            park_plain_sender(caller, ep_);
            caller->call_state = CALL_SEND_WAIT;
            {
                IrqLock lock;
                pi_raise(server, PRIO_ABOVE, lock);
            }
            ASSERT_EQ(server->prio, PRIO_ABOVE);
            EXPECT_EQ(close(closer_, second), 0);
            EXPECT_EQ(server->prio, PRIO_SIBLING) << "it keeps a priority nobody lends it";
            EXPECT_EQ(caller->state, ThreadState::BLOCKED) << "a receiver can still come";
        }

        // A thread that ends serves nothing any more and closes nothing.
        TEST_F(TaskTable, a_thread_s_end_leaves_its_endpoint_open_and_served_by_nobody)
        {
            open();
            Thread* const server = member(2, PRIO_ABOVE);
            {
                IrqLock lock;
                endpoint_server_set(ep_, server);
            }
            Thread* const caller = seat_pool(4, PRIO_LOW);
            park_plain_sender(caller, ep_);
            make_current(server);
            run_exit(0);
            EXPECT_EQ(server->state, ThreadState::EXITED);
            EXPECT_EQ(ep_->server, nullptr);
            EXPECT_EQ(ep_->recv_holders, 1u);
            EXPECT_EQ(caller->state, ThreadState::BLOCKED) << "the queued sender was refused";
            IrqLock lock;
            EXPECT_NE(cap_lookup(closer_, ep_cap_), nullptr);
        }

        // The sweep's gaps let another thread close the endpoint a dying one served.
        TEST_F(TaskTable, a_dying_thread_serves_nothing_once_the_sweep_starts)
        {
            open();
            Thread* const holder = seat_pool(4, PRIO_LOW);
            join_task(holder, task(1));
            attach_caps(holder, KICKOS_SEAM_CAP_WIDTH);
            {
                IrqLock lock;
                uint32_t copy = KCAP_INVALID;
                ASSERT_TRUE(obj_ref_inc(CapType::CAP_ENDPOINT, obj(), CAP_WAIT));
                ASSERT_EQ(cap_install(holder, obj(), CapType::CAP_ENDPOINT, CAP_WAIT, &copy), 0);
                endpoint_server_set(ep_, closer_);
            }
            // The endpoint's entry is the first slot of the table: what is left of it is not.
            static Endpoint const* served = nullptr;
            static bool named = false;
            served = ep_;
            named = true;
            ASSERT_EQ(close(closer_, ep_cap_), 0);
            {
                IrqLock lock;
                endpoint_server_set(ep_, closer_);
            }
            run_in_chunk_gap([]() { named = served->server != nullptr; }, 3);
            run_exit(0);
            ASSERT_GE(gaps_seen(), 3u) << "fixture: no gap inside the sweep";
            EXPECT_FALSE(named) << "a thread half gone is still the endpoint's server";
        }

        // Only the last thread's end walks the table, a few slots at a time with the interrupts open
        // between, and everything the task held is free after it.
        TEST_F(TaskTable, the_last_end_sweeps_the_table_in_steps)
        {
            std::array<int, 3> const live = live_objects();
            open();
            uint32_t note = KCAP_INVALID;
            ASSERT_EQ(notify_create(closer_, &note), 0);
            uint32_t copy = KCAP_INVALID;
            while (notify_badge(closer_, note, 1u, &copy) == 0)
            {
            }
            Thread* const worker = member(2, PRIO_ABOVE);
            make_current(worker);
            // An ordinal no exit reaches: the gaps are only counted.
            run_in_chunk_gap([]() {}, 1000u);
            run_exit(0);
            uint32_t const one = gaps_seen();
            EXPECT_EQ(usage(BudgetKind::NOTIFICATIONS), 1u);
            EXPECT_EQ(usage(BudgetKind::ENDPOINTS), 1u);
            EXPECT_EQ(usage(BudgetKind::CAP_SLOTS), KICKOS_SEAM_CAP_WIDTH);

            kernel().current(kickos_kernel_core()) = closer_;
            run_in_chunk_gap([]() {}, 1000u);
            run_exit(0);
            uint32_t const last = gaps_seen();
            constexpr uint32_t STEPS = (KICKOS_SEAM_CAP_WIDTH + KCAP_TEARDOWN_CHUNK - 1u) / KCAP_TEARDOWN_CHUNK;
            EXPECT_EQ(last, one + STEPS) << "one gap per step of the sweep";
            for (int kind = 0; kind < KOS_BUDGET_KIND_COUNT; kind++)
            {
                EXPECT_EQ(usage(static_cast<BudgetKind>(kind)), 0u) << "budget " << kind;
            }
            EXPECT_EQ(live_objects(), live) << "an object outlived its last capability";
        }

        // A supervisor that runs in any gap can claim the lines, and an exit that ends there sees
        // that a sweep is under way, however many endpoints the dying thread served.
        TEST_F(TaskTable, the_first_gap_finds_the_lines_free_with_a_whole_step_of_endpoints_served)
        {
            constexpr int LINE = 14;
            seat_authority(closer_, CAP_AUTH_ALL);
            uint32_t line = KCAP_INVALID;
            ASSERT_EQ(irq_claim(closer_, LINE, 0, &line), 0);
            static_assert(KICKOS_SEAM_ENDPOINTS >= KCAP_TEARDOWN_CHUNK);
            for (int i = 0; i < KCAP_TEARDOWN_CHUNK; i++)
            {
                open();
                IrqLock lock;
                endpoint_server_set(ep_, closer_);
            }
            static Task const* group = nullptr;
            static bool active = false;
            static uint32_t lines = 0;
            group = group_;
            active = false;
            lines = 0;
            // Gaps 1 and 2 are the exit's own.
            run_in_chunk_gap(
                []() {
                    EXPECT_EQ(task_sweeping(group), 1u) << "fixture: no gap of the teardown";
                    active = cap_teardown_active();
                    lines = group->caps.irq_live;
                },
                3);
            run_exit(0);
            ASSERT_GE(gaps_seen(), 3u) << "fixture: no gap inside the sweep";
            EXPECT_TRUE(active) << "an exit in the gap finds no sweep";
            EXPECT_EQ(lines, 0u) << "a line is still held past the first gap";
        }

        // A thread on its way out holds its slot of the pool, so it counts, until it is reclaimable.
        TEST_F(TaskTable, a_thread_in_its_teardown_counts_as_a_thread_of_its_task)
        {
            Thread* const worker = member(2, PRIO_ABOVE);
            make_current(worker);
            static Task const* group = nullptr;
            static uint32_t during = 0;
            group = group_;
            during = 0;
            run_in_chunk_gap(
                []() {
                    IrqLock lock;
                    EXPECT_EQ(task_sweeping(group), 1u) << "fixture: no gap of the teardown";
                    during = task_usage(group, BudgetKind::THREADS);
                },
                2);
            run_exit(0);
            EXPECT_EQ(during, 2u);
            EXPECT_EQ(usage(BudgetKind::THREADS), 1u);
        }
    }
}
