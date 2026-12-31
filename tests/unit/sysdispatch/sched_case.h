// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The scheduling steps the thread_sched.cc and call_chain.cc cases share, over the real sched.cc
// and time.cc.

#ifndef KICKOS_TESTS_UNIT_SYSDISPATCH_SCHED_CASE_H
#define KICKOS_TESTS_UNIT_SYSDISPATCH_SCHED_CASE_H

#include <stdint.h>

#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/sched.h>
#include <kickos/thread.h>
#include <kickos/time.h>

#include "kseam_test.h"

namespace kickos
{
    namespace testfix
    {
        inline void pass()
        {
            IrqLock lock;
            sched::reschedule(nullptr, lock);
        }

        inline Thread* running()
        {
            return kernel().current(kickos_kernel_core());
        }

        // The timer interrupt of the calling core.
        inline void timer_fires()
        {
            g_in_isr = true;
            ktime_on_timer();
            ktime_land_at_isr_exit();
            g_in_isr = false;
        }

#if KICKOS_KERNEL_CORES > 1
        constexpr uint32_t CORE_ME = 0;
        constexpr uint32_t CORE_PEER = 1;

        // As `core` for its scope.
        class AsCore
        {
          public:
            explicit AsCore(uint32_t core)
                : was_(g_core)
            {
                g_core = core;
            }
            ~AsCore()
            {
                g_core = was_;
            }
            AsCore(AsCore const&) = delete;
            AsCore& operator=(AsCore const&) = delete;

          private:
            uint32_t was_;
        };

        inline void settle()
        {
            drain(CORE_ME);
            drain(CORE_PEER);
        }

        // READY `t` moved to the peer, behind what runs there.
        inline void ready_on_peer(Thread* t)
        {
            t->affinity = 1u << CORE_PEER;
            detach_ready(t);
            t->queue_core = CORE_PEER;
            t->rq_prio = t->prio;
            kernel().ready[CORE_PEER][t->prio].push_back(&t->link);
            kernel().ready_bitmap[CORE_PEER] |= 1u << t->prio;
        }

        inline Thread* on_peer()
        {
            return kernel().current(core_at(CORE_PEER));
        }

        // The peer's doorbell interrupt, to its exit.
        inline void doorbell()
        {
            AsCore const peer(CORE_PEER);
            g_in_isr = true;
            kickos_kernel_core_resched_if_owed();
            ktime_land_at_isr_exit();
            g_in_isr = false;
        }
#endif
    }
}

#endif
