// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The redirect hook in switch_to. Four claims:
//
//   * a CANCEL_SLAY thread's context is rebuilt into kickos_thread_slay_exit at the top of
//     its own stack, and a CANCEL_KILL one's is not, the two verbs staying distinct at the
//     point they diverge or a kill silently loses its cleanup window.
//   * the rebuild names the INCOMING thread and happens BEFORE arch_switch. Every backend
//     that pends saves the outgoing thread's live registers over prev->ctx and restores
//     next->ctx, so a rebuild of prev there is overwritten with no symptom.
//   * `dying` declines it, so a victim preempted mid-cap_teardown is not restarted from the
//     top of a sweep over a table that is already partly empty.
//   * the rebuild sets `dying`: switched in again before the stub runs, the victim resumes
//     the frame it was given, and no pass reads its claim as still outstanding.
//
// What this gate reads is WHICH context was named and WHEN. That the rebuilt frame lands on
// the stub, privileged, is qemu's and qemu-riscv's to witness, per backend.

#include <kickos/arch/arch.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/sched.h>
#include <kickos/thread.h>

#include "kseam_test.h"

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            class SlayHook : public KSeam
            {
            };

            constexpr int SLOT_RUNNER = 0;
            constexpr int SLOT_VICTIM = 1;

            constexpr uint8_t PRIO_LOW = 4;
            constexpr uint8_t PRIO_HIGH = 6;

            // Arbitrary but distinct from any real address the fixture holds, so an assertion
            // on the stack TOP cannot be satisfied by a coincidence.
            void* const STACK_BASE = reinterpret_cast<void*>(static_cast<uintptr_t>(0x20040000u));
            constexpr size_t STACK_SIZE = 0x1000u;

            // A runnable thread with a stack of its own, at `prio`.
            Thread* victim_at(uint8_t prio)
            {
                Thread* const v = spawn(SLOT_VICTIM, prio);
                v->stack_base = STACK_BASE;
                v->stack_size = STACK_SIZE;
                return v;
            }

            // The low-priority thread the scheduler is running when an arm starts, so that a
            // reschedule has somewhere to switch FROM and the trace carries both tokens.
            Thread* running_thread()
            {
                Thread* const r = spawn(SLOT_RUNNER, PRIO_LOW);
                {
                    IrqLock lock;
                    sched::reschedule(nullptr, lock);
                }
                EXPECT_EQ(kernel().current(kickos_kernel_core()), r) << "fixture: the runner is current";
                g_switches = 0;
                g_redirects = 0;
                g_redirect_target = nullptr;
                trace_reset();
                return r;
            }
        }

        // --- the rebuild, and who it names ---------------------------------------------

        // The placement rule, as an ORDER rather than a count. A counter oracle cannot fail
        // on a reordering, and a rebuild after arch_switch is exactly a reordering.
        TEST_F(SlayHook, the_rebuild_precedes_the_switch)
        {
            Thread* const r = running_thread();
            Thread* const v = victim_at(PRIO_HIGH);
            v->cancel_kind = CANCEL_SLAY;

            {
                IrqLock lock;
                sched::reschedule(nullptr, lock);
            }

            char expect[64];
            snprintf(expect, sizeof(expect), "redirect%u switch%u>%u", v->id, r->id, v->id);
            EXPECT_STREQ(trace(), expect)
                << "on every backend that pends, a rebuild placed after arch_switch is "
                   "overwritten by the switcher's own save and restore";
        }

        // --- which kinds it claims -----------------------------------------------------

        TEST_F(SlayHook, a_killed_thread_is_not_rebuilt)
        {
            running_thread();
            Thread* const v = victim_at(PRIO_HIGH);
            v->cancel_kind = CANCEL_KILL;

            {
                IrqLock lock;
                sched::reschedule(nullptr, lock);
            }

            EXPECT_EQ(kernel().current(kickos_kernel_core()), v) << "fixture: it was switched in";
            EXPECT_EQ(g_redirects, 0u)
                << "a kill keeps its cleanup window and dies at its next syscall ENTRY; "
                   "claiming its resume here would silently make kill mean slay";
        }

        TEST_F(SlayHook, an_uncancelled_thread_is_not_rebuilt)
        {
            running_thread();
            victim_at(PRIO_HIGH);

            {
                IrqLock lock;
                sched::reschedule(nullptr, lock);
            }

            EXPECT_EQ(g_redirects, 0u) << "the hot path costs two tests and nothing else";
        }

        // --- the restart guard ----------------------------------------------------------

        // cap_teardown releases IrqLock between chunks, so a half-swept victim is preemptible
        // and can be switched back in. Re-entering the stub from the top would restart the
        // sweep over a table it has already partly emptied.
        TEST_F(SlayHook, a_dying_victim_is_not_rebuilt)
        {
            running_thread();
            Thread* const v = victim_at(PRIO_HIGH);
            v->cancel_kind = CANCEL_SLAY;
            v->dying = true;

            {
                IrqLock lock;
                sched::reschedule(nullptr, lock);
            }

            EXPECT_EQ(kernel().current(kickos_kernel_core()), v) << "fixture: it was switched in";
            EXPECT_EQ(g_redirects, 0u)
                << "`dying` is the window's existing marker and no fourth flag is needed";
        }

        // The rebuild itself sets `dying`. A pass taken before the stub's first instruction
        // that still read the claim as outstanding would decline the victim's live frame and
        // owe itself another pass, and two victims on one core then swap it forever.
        TEST_F(SlayHook, a_rebuilt_victim_switched_in_again_is_not_rebuilt)
        {
            Thread* const r = running_thread();
            Thread* const v = victim_at(PRIO_HIGH);
            v->cancel_kind = CANCEL_SLAY;

            {
                IrqLock lock;
                sched::reschedule(nullptr, lock);       // switch to the victim, rebuild #1
            }
            EXPECT_TRUE(v->dying) << "the claim fired and the victim does not say so";
            kernel().current(kickos_kernel_core()) = r;      // the fixture never switches, so put the runner back
            r->state.to<ThreadState::RUNNING>();
            v->state.to<ThreadState::READY>();
            {
                IrqLock lock;
                sched::reschedule(nullptr, lock);       // pick the victim again
            }

            EXPECT_EQ(kernel().current(kickos_kernel_core()), v) << "fixture: it was switched in";
            EXPECT_EQ(g_redirects, 1u) << "a claim that has fired was taken again";
        }
    }
}
