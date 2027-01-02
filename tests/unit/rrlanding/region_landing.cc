// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Which thread's regions the region unit holds while a switch is booked and not landed yet.

#include <kickos/arch/arch.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/sched.h>
#include <kickos/thread.h>

#include "kseam_test.h"

using namespace kickos;
using namespace kickos::testfix;

class RegionLanding : public KSeam
{
  protected:
    static Thread* book(int slot, uint8_t prio)
    {
        Thread* const t = spawn(slot, prio);
        IrqLock lock;
        sched::reschedule(nullptr, lock);
        EXPECT_EQ(sched::current(), t);
        return t;
    }
};

TEST_F(RegionLanding, a_self_grant_under_a_booked_switch_leaves_the_booked_thread_its_own_regions)
{
    Thread* const caller = book(0, 4);
    kickos_switch_landed(&caller->ctx);
    EXPECT_EQ(g_loaded_stack, &caller->stack_slot);

    Thread* const booked = book(1, 8);
    EXPECT_EQ(g_loaded_stack, &caller->stack_slot) << "loaded while the outgoing thread still runs";
    thread_regions_load(caller);
    EXPECT_EQ(g_loaded_stack, &caller->stack_slot);
    kickos_switch_landed(&booked->ctx);
    EXPECT_EQ(g_loaded_stack, &booked->stack_slot);
}

TEST_F(RegionLanding, a_landing_a_newer_booking_overtook_loads_the_landed_thread)
{
    Thread* const landing = book(0, 4);
    Thread* const newer = book(1, 8);
    kickos_switch_landed(&landing->ctx);
    EXPECT_EQ(g_loaded_stack, &landing->stack_slot) << "current's regions under another thread's context";
    kickos_switch_landed(&newer->ctx);
    EXPECT_EQ(g_loaded_stack, &newer->stack_slot);
}
