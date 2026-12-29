// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What kickos_thread_fault_exit prints for the record its fault left: a PC line when the frame
// was trusted, `PC unknown` when it was not. A fault deferred at an exception entry owes the
// thread's slay claim, which the switcher fires and whose exit is the fault exit.

#include <kickos/arch/arch.h>
#include <kickos/diag.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/sched.h>
#include <kickos/sync.h>
#include <kickos/task.h>
#include <kickos/thread.h>

#include <kickos/sys/abi.h>

#include <string.h>

#include "kseam_test.h"

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            class FaultRecordPc : public KSeam
            {
            };

            constexpr int SLOT_VICTIM = 1;
            constexpr int SLOT_PEER = 0;
            constexpr uint8_t PRIO_LOW = 4;
            constexpr uint8_t PRIO_HIGH = 6;

            Thread* g_peer = nullptr;

            void seat_victim()
            {
                Thread* const peer = seat_pool(SLOT_PEER, PRIO_LOW);
                g_peer = peer;
                Thread* const victim = seat_pool(SLOT_VICTIM, PRIO_HIGH);
                {
                    IrqLock lock;
                    sched::reschedule(nullptr, lock);
                }
                EXPECT_NE(peer, nullptr);
                EXPECT_EQ(kernel().current(kickos_kernel_core()), victim)
                    << "fixture: the victim is current";
                g_fault_fmts = 0;
            }

            void fault_exit()
            {
                kickos_thread_fault_exit();
            }

#if KICKOS_NUM_CORES == 1
            void slay_exit()
            {
                kickos_thread_slay_exit(nullptr);
            }
#endif

            bool printed(char const* fmt)
            {
                for (uint32_t i = 0; i < g_fault_fmts; i++)
                {
                    if (strcmp(g_fault_fmt[i], fmt) == 0)
                    {
                        return true;
                    }
                }
                return false;
            }

            TEST_F(FaultRecordPc, a_fault_that_stacked_nothing_prints_no_pc)
            {
                seat_victim();
                kickos_fault_record_no_pc("CFSR", 0x100000u, 0, 0);
                run_noreturn(fault_exit);
                EXPECT_TRUE(printed(KDIAG_F_FAULT_NO_PC));
                EXPECT_FALSE(printed(KDIAG_F_FAULT_PC_STAT));
            }

            // An asynchronous error's return address is where the thread was when it arrived,
            // not the access that raised it.
            TEST_F(FaultRecordPc, an_asynchronous_error_prints_its_pc_as_unverified)
            {
                seat_victim();
                kickos_fault_record_unverified_pc("ESR_EL1", 0xBE000000u, 0x1234u, 0, 0);
                run_noreturn(fault_exit);
                EXPECT_TRUE(printed(KDIAG_F_FAULT_PC_UNVERIFIED));
                EXPECT_FALSE(printed(KDIAG_F_FAULT_PC_STAT));
            }

            TEST_F(FaultRecordPc, a_fault_with_no_status_and_no_frame_prints_a_bare_no_pc)
            {
                seat_victim();
                kickos_fault_record_no_pc(nullptr, 0, 0, 0);
                run_noreturn(fault_exit);
                EXPECT_TRUE(printed(KDIAG_F_FAULT_NO_PC_BARE));
                EXPECT_FALSE(printed(KDIAG_F_FAULT_NO_PC));
                EXPECT_FALSE(printed(KDIAG_F_FAULT_PC));
            }

            TEST_F(FaultRecordPc, a_dropped_svcall_is_named_in_its_record)
            {
                seat_victim();
                kickos_fault_record("CFSR", 0x400u, 0x1234u, 0, 0);
                kickos_fault_record_svc_dropped();
                run_noreturn(fault_exit);
                EXPECT_TRUE(printed(KDIAG_F_FAULT_SVC_DROPPED));
            }

            TEST_F(FaultRecordPc, a_fresh_record_drops_no_svcall)
            {
                seat_victim();
                kickos_fault_record_svc_dropped();
                kickos_fault_record("CFSR", 0x400u, 0x1234u, 0, 0);
                run_noreturn(fault_exit);
                EXPECT_FALSE(printed(KDIAG_F_FAULT_SVC_DROPPED));
            }

            TEST_F(FaultRecordPc, an_address_a_bus_unit_latched_names_that_unit)
            {
                seat_victim();
                kickos_fault_record_no_pc("CFSR", 0x1400u, 0x2002ff70u, 1);
                kickos_fault_record_addr_unit("SYSMPU");
                run_noreturn(fault_exit);
                EXPECT_TRUE(printed(KDIAG_F_FAULT_ADDR));
                EXPECT_TRUE(printed(KDIAG_F_FAULT_ADDR_UNIT));
            }

            // Pool slot 0 is the init's thread, whose end is the system's.
            TEST_F(FaultRecordPc, the_init_s_record_says_the_system_ends)
            {
                seat_victim();
                kickos_fault_record("CFSR", 0x8200u, 0x1234u, 0, 0);
                run_noreturn(fault_exit);
                EXPECT_TRUE(printed(KDIAG_F_THREAD_FAULT));
                EXPECT_FALSE(printed(KDIAG_F_INIT_FAULT));
                kernel().current(kickos_kernel_core()) = g_peer;
                g_fault_fmts = 0;
                (void)seat_pool(SLOT_VICTIM, PRIO_LOW);
                run_noreturn(fault_exit);
                EXPECT_TRUE(printed(KDIAG_F_INIT_FAULT));
                EXPECT_FALSE(printed(KDIAG_F_THREAD_FAULT));
            }

            TEST_F(FaultRecordPc, a_fresh_record_names_no_unit)
            {
                seat_victim();
                kickos_fault_record_addr_unit("SYSMPU");
                kickos_fault_record("CFSR", 0x8200u, 0x1234u, 0x4002c000u, 1);
                run_noreturn(fault_exit);
                EXPECT_TRUE(printed(KDIAG_F_FAULT_ADDR));
                EXPECT_FALSE(printed(KDIAG_F_FAULT_ADDR_UNIT));
            }

#if KICKOS_NUM_CORES == 1
            // Above one core a victim whose frame is live loses the core before its claim fires.
            TEST_F(FaultRecordPc, a_deferred_fault_is_claimed_and_dies_through_the_fault_exit)
            {
                seat_victim();
                Thread* const victim = kernel().current(kickos_kernel_core());
                kickos_fault_record("CFSR", 0x400u, 0x1234u, 0, 0);
                kickos_fault_record_at_entry(11u);
                ASSERT_TRUE(kickos_fault_defer_kill());
                EXPECT_TRUE(thread_slay_claim_pending(victim));
                EXPECT_EQ(victim->cancel_kind, CANCEL_NONE)
                    << "no cancel, so the task's end latches the fault";
                g_redirects = 0;
                g_redirect_target = nullptr;
                EXPECT_EQ(kickos_thread_claim_deferred(&victim->ctx), &victim->ctx)
                    << "still the one to run, it is switched into itself";
                EXPECT_EQ(g_redirect_target, victim);
                EXPECT_EQ(reinterpret_cast<void*>(g_redirect_entry),
                          reinterpret_cast<void*>(&kickos_thread_slay_exit));
                EXPECT_FALSE(thread_slay_claim_pending(victim)) << "the claim has fired";
                g_fault_fmts = 0;
                run_noreturn(slay_exit);
                EXPECT_TRUE(printed(KDIAG_F_THREAD_FAULT));
                EXPECT_TRUE(printed(KDIAG_F_FAULT_PC_STAT));
                EXPECT_TRUE(printed(KDIAG_F_FAULT_AT_ENTRY));
                EXPECT_FALSE(printed(KDIAG_F_THREAD_CONTAINED));
            }

            void wild_stack_exit(Thread* victim)
            {
                ASSERT_NE(kickos_fault_contain_wild_stack(&victim->ctx, "wild", "SP", 0x10u), nullptr);
                run_noreturn(slay_exit);
                ASSERT_EQ(victim->state, ThreadState::EXITED);
            }

            TEST_F(FaultRecordPc, a_contained_wild_stack_ends_the_entry_and_its_task_as_a_fault)
            {
                seat_victim();
                Thread* const victim = kernel().current(kickos_kernel_core());
                Task* const t = task(0);
                join_task(victim, t);
                victim->task_role = TASK_ROLE_ENTRY;
                ASSERT_NO_FATAL_FAILURE(wild_stack_exit(victim));
                EXPECT_TRUE(task_ended(t));
                EXPECT_EQ(t->exit_status, KOS_EXIT_FAULT);
            }

            // As any fault of a member does: its siblings are slain, the entry included.
            TEST_F(FaultRecordPc, a_contained_wild_stack_of_a_worker_ends_its_whole_task)
            {
                seat_victim();
                Thread* const victim = kernel().current(kickos_kernel_core());
                Task* const t = task(0);
                join_task(victim, t);
                join_task(g_peer, t);
                g_peer->task_role = TASK_ROLE_ENTRY;
                ASSERT_NE(kickos_fault_contain_wild_stack(&victim->ctx, "wild", "SP", 0x10u), nullptr);
                EXPECT_FALSE(task_ended(t)) << "the task ended inside the trap";
                EXPECT_EQ(g_peer->cancel_kind, CANCEL_NONE);
                run_noreturn(slay_exit);
                EXPECT_TRUE(task_ended(t));
                EXPECT_EQ(t->exit_status, KOS_EXIT_FAULT);
                EXPECT_EQ(g_peer->cancel_kind, CANCEL_SLAY) << "a sibling outlived the fault";
            }

            // The cancel came first, as with any other fault of a cancelled thread.
            TEST_F(FaultRecordPc, a_cancelled_thread_with_a_wild_stack_ends_cancelled)
            {
                seat_victim();
                Thread* const victim = kernel().current(kickos_kernel_core());
                Task* const t = task(0);
                join_task(victim, t);
                victim->task_role = TASK_ROLE_ENTRY;
                victim->cancel_kind = CANCEL_KILL;
                ASSERT_NO_FATAL_FAILURE(wild_stack_exit(victim));
                EXPECT_TRUE(task_ended(t));
                EXPECT_EQ(t->exit_status, KOS_EXIT_CANCELLED);
            }

            TEST_F(FaultRecordPc, a_cancelled_worker_with_a_wild_stack_still_ends_its_task)
            {
                seat_victim();
                Thread* const victim = kernel().current(kickos_kernel_core());
                Task* const t = task(0);
                join_task(victim, t);
                join_task(g_peer, t);
                g_peer->task_role = TASK_ROLE_ENTRY;
                victim->cancel_kind = CANCEL_KILL;
                ASSERT_NO_FATAL_FAILURE(wild_stack_exit(victim));
                EXPECT_TRUE(task_ended(t));
                EXPECT_EQ(t->exit_status, KOS_EXIT_CANCELLED);
                EXPECT_EQ(g_peer->cancel_kind, CANCEL_SLAY);
            }
#endif

            TEST_F(FaultRecordPc, a_claim_waits_where_the_victim_is_not_current_or_owes_none)
            {
                seat_victim();
                Thread* const victim = kernel().current(kickos_kernel_core());
                Thread* const peer = g_peer;
                g_redirects = 0;
                EXPECT_EQ(kickos_thread_claim_deferred(&victim->ctx), nullptr) << "owes none";
                ASSERT_TRUE(kickos_fault_defer_kill());
                EXPECT_EQ(kickos_thread_claim_deferred(&peer->ctx), nullptr) << "not current";
                EXPECT_EQ(kickos_thread_claim_deferred(nullptr), nullptr);
                EXPECT_EQ(g_redirects, 0u);
                EXPECT_TRUE(thread_slay_claim_pending(victim)) << "left to its next switch in";
            }

            TEST_F(FaultRecordPc, a_dying_thread_defers_no_fault)
            {
                seat_victim();
                Thread* const victim = kernel().current(kickos_kernel_core());
                victim->dying = true;
                EXPECT_FALSE(kickos_fault_defer_kill());
                EXPECT_EQ(victim->fault_deferred, 0u);
                victim->dying = false;
            }

            TEST_F(FaultRecordPc, a_fresh_record_names_no_entry)
            {
                seat_victim();
                kickos_fault_record_at_entry(15u);
                kickos_fault_record("CFSR", 0x400u, 0x1234u, 0, 0);
                run_noreturn(fault_exit);
                EXPECT_FALSE(printed(KDIAG_F_FAULT_AT_ENTRY));
            }

            // A record whose thread never printed it, left on its core: the slot's next occupant
            // is another thread under a new generation.
            TEST_F(FaultRecordPc, a_slot_s_next_occupant_is_not_handed_its_predecessor_s_record)
            {
                seat_victim();
                kickos_fault_record("CFSR", 0x10000u, 0x1234u, 0, 0);
                kernel().threads.gen_step(SLOT_VICTIM);
                run_noreturn(fault_exit);
                EXPECT_FALSE(printed(KDIAG_F_FAULT_PC_STAT)) << "the previous occupant's PC";
                EXPECT_TRUE(printed(KDIAG_F_FAULT_PC_LOST));
            }

            TEST_F(FaultRecordPc, a_record_overwritten_before_its_stub_names_the_pc_lost)
            {
                seat_victim();
                kickos_fault_record("CFSR", 0x10000u, 0x1234u, 0, 0);
                Thread* const victim = kernel().current(kickos_kernel_core());
                kernel().current(kickos_kernel_core()) = &kernel().threads.slots()[SLOT_PEER];
                kickos_fault_record("CFSR", 0x10000u, 0x5678u, 0, 0);
                kernel().current(kickos_kernel_core()) = victim;
                run_noreturn(fault_exit);
                EXPECT_FALSE(printed(KDIAG_F_FAULT_PC_STAT)) << "the peer's PC";
                EXPECT_TRUE(printed(KDIAG_F_FAULT_PC_LOST));
            }

#if KICKOS_NUM_CORES > 1
            // The stub's window is preemptible, so it can run on another core than the fault.
            TEST_F(FaultRecordPc, a_stub_moved_to_another_core_prints_the_record_its_fault_left)
            {
                seat_victim();
                Thread* const victim = kernel().current(kickos_kernel_core());
                uint32_t const home = g_core;
                uint32_t const other = (home + 1u) % KICKOS_NUM_CORES;
                KernelCore const away = core_at(other);
                Thread* const was = kernel().current(away);
                g_core = other;
                kernel().current(away) = victim;
                kickos_fault_record("CFSR", 0x10000u, 0x1234u, 0, 0);
                kernel().current(away) = was;
                g_core = home;
                run_noreturn(fault_exit);
                EXPECT_TRUE(printed(KDIAG_F_FAULT_PC_STAT));
                EXPECT_FALSE(printed(KDIAG_F_FAULT_PC_LOST));
            }
#endif

            TEST_F(FaultRecordPc, a_fault_with_a_frame_prints_its_pc)
            {
                seat_victim();
                kickos_fault_record("CFSR", 0x10000u, 0x1234u, 0, 0);
                run_noreturn(fault_exit);
                EXPECT_TRUE(printed(KDIAG_F_FAULT_PC_STAT));
                EXPECT_FALSE(printed(KDIAG_F_FAULT_NO_PC));
            }
        }
    }
}
