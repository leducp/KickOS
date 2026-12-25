// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What a call answers beside its status, over the REAL system-call, capability, notification and
// interrupt layers at the translating posture: a mint's handle and a wait's bits in the result's
// high half, and a create's handle in the caller's out word. A create whose out word went away
// between the check and the delivery answers -KOS_EFAULT and leaves no thread or task running.

#include "../common/seam_pools.h"

#include <stdint.h>

#include <kickos/notify.h>

#include "sys_fixture.h"
#include "syscall_internal.h"

extern "C"
{
    alignas(4096) unsigned char g_sys_image[SYS_IMAGE_BYTES];
}

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            constexpr int CLAIM_LINE = 3;

            enum class Mint
            {
                NOTIFY,
                NOTIFY_BADGE,
                PROGRAM,
                IRQ,
                SPACE,
                FRAME,
                ENDPOINT,
                ENDPOINT_BADGE,
                WATCH
            };

            class CapAnswer : public SysFixture, public ::testing::WithParamInterface<Mint>
            {
              protected:
                void SetUp() override
                {
                    SysFixture::SetUp();
                    maker_ = member(2, MAIN_PRIO + 1, task_);
                    cap_seat_authority(maker_, AUTH_MEMORY | AUTH_TASKS | AUTH_IRQ);
                    ASSERT_EQ(value(call_as(maker_, KOS_SYS_NOTIFY_CREATE), &source_), 0);
                    ASSERT_EQ(value(call_as(maker_, KOS_SYS_ENDPOINT_CREATE), &ep_), 0);
                    // A live instance: a watch on a startable one is refused.
                    ASSERT_NE(new_task(main_, 0, 0, 0), KOS_TASK_NONE);
                    ASSERT_NE(program_for(maker_), KCAP_INVALID);
                    memcpy(host<char>(uva(EDIT_PARAMS, PROGRAM_AT)), "peer0", 6);
                }

                uint64_t mint(Mint m)
                {
                    switch (m)
                    {
                        case Mint::NOTIFY:
                        {
                            return call_as(maker_, KOS_SYS_NOTIFY_CREATE);
                        }
                        case Mint::NOTIFY_BADGE:
                        {
                            return call_as(maker_, KOS_SYS_NOTIFY_BADGE, source_, 1u);
                        }
                        case Mint::PROGRAM:
                        {
                            return call_as(maker_, KOS_SYS_PROGRAM_FIND, uva(MAIN_OUT, PROGRAM_AT));
                        }
                        case Mint::IRQ:
                        {
                            return call_as(maker_, KOS_SYS_IRQ_CLAIM, CLAIM_LINE, 0u);
                        }
                        case Mint::SPACE:
                        {
                            return call_as(maker_, KOS_SYS_ASPACE_SELF);
                        }
                        case Mint::FRAME:
                        {
                            return call_as(maker_, KOS_SYS_FRAME_CREATE, G);
                        }
                        case Mint::ENDPOINT:
                        {
                            return call_as(maker_, KOS_SYS_ENDPOINT_CREATE);
                        }
                        case Mint::ENDPOINT_BADGE:
                        {
                            return call_as(maker_, KOS_SYS_ENDPOINT_BADGE, ep_, 1u);
                        }
                        case Mint::WATCH:
                        {
                            return call_as(maker_, KOS_SYS_WATCH,
                                           (static_cast<uint32_t>(KOS_WATCH_INSTANCE)
                                            << KOS_WATCH_KIND_SHIFT) | KOS_INSTANCE_STARTABLE,
                                           program_for(maker_), source_, uva(EDIT_PARAMS, PROGRAM_AT));
                        }
                    }
                    return 0;
                }

                uint32_t usage(BudgetKind kind)
                {
                    IrqLock lock;
                    return task_usage(task_, kind);
                }

                Thread* maker_ = nullptr;
                uint32_t source_ = KCAP_INVALID;
                uint32_t ep_ = KCAP_INVALID;
            };

            TEST_P(CapAnswer, a_mint_answers_its_handle_beside_a_status_of_0)
            {
                uint64_t const r = mint(GetParam());
                ASSERT_EQ(kos_u64_lo(r), 0u);
                EXPECT_EQ(close(maker_, kos_u64_hi(r)), 0) << "the answer names no capability";
            }

            // A caller whose store of the answer faults ends there, never having read the handle.
            TEST_P(CapAnswer, a_capability_nobody_was_told_of_goes_with_its_thread)
            {
                ASSERT_EQ(err(mint(GetParam())), 0);
                exit_as(maker_);
                EXPECT_EQ(usage(BudgetKind::NOTIFICATIONS), 0u);
                EXPECT_EQ(usage(BudgetKind::IRQ_BINDINGS), 0u);
                EXPECT_EQ(usage(BudgetKind::FRAME_RUNS), 0u);
                EXPECT_EQ(usage(BudgetKind::ENDPOINTS), 0u);
                for (uint8_t const r : PoolSpan<uint8_t>{kernel().notifies.refs(), kernel().notifies.count()})
                {
                    EXPECT_EQ(r, 0u);
                }
                for (uint8_t const r : PoolSpan<uint8_t>{kernel().endpoints.refs(), kernel().endpoints.count()})
                {
                    EXPECT_EQ(r, 0u);
                }
            }

            TEST_P(CapAnswer, a_full_table_refuses_a_mint_and_keeps_nothing)
            {
                uint32_t filler = KCAP_INVALID;
                while (value(call_as(maker_, KOS_SYS_ASPACE_SELF), &filler) == 0)
                {
                }
                uint32_t const notifies = usage(BudgetKind::NOTIFICATIONS);
                uint32_t const endpoints = usage(BudgetKind::ENDPOINTS);
                EXPECT_EQ(mint(GetParam()), static_cast<uint64_t>(-KOS_EMFILE));
                EXPECT_EQ(usage(BudgetKind::NOTIFICATIONS), notifies);
                EXPECT_EQ(usage(BudgetKind::ENDPOINTS), endpoints);
                EXPECT_EQ(usage(BudgetKind::IRQ_BINDINGS), 0u);
                EXPECT_EQ(usage(BudgetKind::FRAME_RUNS), 0u);
            }

            // The register's high half is not part of a 32-bit argument: the low one is what the
            // call checks, and what it acts on.
            TEST_F(CapAnswer, a_32_bit_argument_is_its_low_half)
            {
                uintptr_t const high = static_cast<uintptr_t>(1) << 32;
                EXPECT_EQ(err(call_as(maker_, KOS_SYS_IRQ_CLAIM, high | CLAIM_LINE, high)), 0);
                EXPECT_EQ(err(call_as(maker_, KOS_SYS_IRQ_CLAIM, CLAIM_LINE, 0u)), -KOS_EBUSY)
                    << "another line was claimed";
                EXPECT_EQ(err(call_as(maker_, KOS_SYS_IRQ_CLAIM, high | KICKOS_MAX_IRQ, 0u)),
                          -KOS_EINVAL)
                    << "a line past the last";
                EXPECT_EQ(err(call_as(maker_, KOS_SYS_NOTIFY_BADGE, high | source_, high | 32u)),
                          -KOS_EINVAL)
                    << "a bit past the last";
                EXPECT_EQ(err(call_as(maker_, KOS_SYS_NOTIFY_BIND, high | source_)), 0);
                EXPECT_EQ(err(call_as(maker_, KOS_SYS_HANDLE_CLOSE, high | source_)), 0);
                EXPECT_EQ(err(call_as(maker_, KOS_SYS_HANDLE_CLOSE, source_)), -KOS_EBADF);
            }

            INSTANTIATE_TEST_SUITE_P(EachMint, CapAnswer,
                                     ::testing::Values(Mint::NOTIFY, Mint::NOTIFY_BADGE,
                                                       Mint::PROGRAM, Mint::IRQ, Mint::SPACE,
                                                       Mint::FRAME, Mint::ENDPOINT,
                                                       Mint::ENDPOINT_BADGE, Mint::WATCH));

            constexpr uint32_t BIT = 1u << 3;

            Notification* g_raised = nullptr;

            // The fixture poisons the result the park seated, which a raise leaves as it is.
            void raise_bit(Thread* parked)
            {
                parked->wait_result = 0;
                (void)notify_raise(g_raised, BIT);
            }

            class OutDeliver : public SysFixture
            {
              protected:
                void SetUp() override
                {
                    SysFixture::SetUp();
                    ASSERT_EQ(value(call_as(main_, KOS_SYS_NOTIFY_CREATE), &note_), 0);
                    IrqLock lock;
                    obj_ = cap_lookup(main_, note_)->obj;
                }

                Notification* note() const
                {
                    IrqLock lock;
                    return kernel().notifies.resolve(obj_);
                }

                uint8_t note_refs() const
                {
                    IrqLock lock;
                    return kernel().notifies.refs()[kernel().notifies.live_index(obj_)];
                }

                uint32_t pending() const
                {
                    IrqLock lock;
                    return note()->pending;
                }

                // KOS_SYS_NOTIFY_WAIT on BIT with no deadline, its whole 64-bit answer.
                uint64_t wait()
                {
                    return call_as(main_, KOS_SYS_NOTIFY_WAIT, BIT, kos_u64_lo(KOS_LIMIT_NONE),
                                   kos_u64_hi(KOS_LIMIT_NONE));
                }

                uint32_t note_ = KCAP_INVALID;
                int obj_ = -1;
            };

            TEST_F(OutDeliver, a_spawn_whose_handle_is_refused_leaves_no_thread)
            {
                // The child holds a copy of the notification, so the refusal has a reference
                // to give back.
                uintptr_t const p = spawn_params(MAIN_PARAMS, 0, 0, 0);
                uintptr_t const caps = uva(MAIN_PARAMS, CAPS_AT);
                *host<kos_cap_grant>(caps) = {note_, KOS_CAP_SIGNAL};
                params(p)->caps = reinterpret_cast<kos_cap_grant const*>(caps);
                params(p)->cap_count = 1;
                uint32_t const members = task_member_count(task_);
                uint8_t const refs = note_refs();
                size_t const frames = host_pool_used();

                refuse_acquire(uva(EDIT_OUT), 1);
                kos_thread_t child = KOS_THREAD_NONE;
                EXPECT_EQ(spawn(main_, p, EDIT_OUT, &child), -KOS_EFAULT);
                EXPECT_EQ(child, KOS_THREAD_NONE);
                EXPECT_EQ(task_member_count(task_), members) << "the unnamed child joined the task";
                EXPECT_EQ(note_refs(), refs) << "the unnamed child kept its grant's reference";
                EXPECT_EQ(host_pool_used(), frames) << "the unnamed child kept its stack";

                ASSERT_EQ(spawn(main_, p, EDIT_OUT, &child), 0);
                EXPECT_NE(child, KOS_THREAD_NONE);
                EXPECT_EQ(task_member_count(task_), members + 1u);
            }

            TEST_F(OutDeliver, a_create_whose_handle_is_refused_ends_its_task)
            {
                (void)program_for(main_);
                uint32_t const holds = kernel().task_holds;

                refuse_acquire(uva(EDIT_OUT), 1);
                kos_task_t t = KOS_TASK_NONE;
                EXPECT_EQ(create_task(main_, 0, 0, 0, &t, {}, MAIN_PARAMS, EDIT_OUT), -KOS_EFAULT);
                EXPECT_EQ(t, KOS_TASK_NONE);
                EXPECT_EQ(kernel().task_holds, holds) << "the unnamed task kept its creator's hold";
                Thread const* started = nullptr;
                for (Thread const& th : kernel().threads.all())
                {
                    if (th.task_role == TASK_ROLE_ENTRY and th.task != task_
                        and th.state != ThreadState::EXITED
                        and th.cancel_kind != CANCEL_SLAY)
                    {
                        started = &th;
                    }
                }
                EXPECT_EQ(started, nullptr) << "the unnamed task's entry runs";

                ASSERT_EQ(create_task(main_, 0, 0, 0, &t, {}, MAIN_PARAMS, EDIT_OUT), 0);
                EXPECT_NE(t, KOS_TASK_NONE);
                EXPECT_EQ(kernel().task_holds, holds + 1u);
            }

            TEST_F(OutDeliver, a_wait_answers_the_bits_it_takes_in_the_high_half)
            {
                ASSERT_EQ(err(call_as(main_, KOS_SYS_NOTIFY_BIND, note_)), 0);
                ASSERT_TRUE(notify_raise(note(), BIT));

                EXPECT_EQ(wait(), static_cast<uint64_t>(notify_wait_bits(BIT)));
                EXPECT_EQ(pending(), 0u) << "the answered bits stayed pending";
            }

            TEST_F(OutDeliver, a_parked_wait_answers_the_bits_it_was_woken_for)
            {
                ASSERT_EQ(err(call_as(main_, KOS_SYS_NOTIFY_BIND, note_)), 0);
                g_raised = note();
                wake_next_park(raise_bit);

                EXPECT_EQ(wait(), static_cast<uint64_t>(notify_wait_bits(BIT)));
                running() = main_;
                EXPECT_EQ(pending(), 0u) << "the answered bits stayed pending";
            }

            TEST_F(OutDeliver, a_wait_by_a_thread_bound_to_nothing_is_refused)
            {
                ASSERT_TRUE(notify_raise(note(), BIT));

                EXPECT_EQ(err(wait()), -KOS_EPERM);
                EXPECT_EQ(pending(), BIT) << "a refused wait consumed the bits";
            }
        }
    }
}
