// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Above one kernel core a released IRQ binding keeps its slot until no core can still be inside
// a dispatch that read it, and the task that last held it pays for that slot until then. Its
// notification it lets go of at once. Only a drain past that dispatch reclaims: a pass inside it
// does not, and a release that came later waits for a batch of its own.
// Single-threaded: core one's dispatch entry runs the arm as core zero from inside its handler.

#include "../common/seam_pools.h"

#include <kickos/cap.h>
#include <kickos/instance.h>
#include <kickos/irq.h>
#include <kickos/irqlock.h>
#include <kickos/notify.h>
#include <kickos/kernel.h>
#include <kickos/sched.h>
#include <kickos/task.h>
#include <kickos/thread.h>
#include <kickos/watch.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>

#include "kseam_test.h"

using namespace kickos;
using namespace kickos::testfix;

namespace
{
    uint32_t watch_spec(uint32_t kind, uint32_t events)
    {
        return (kind << KOS_WATCH_KIND_SHIFT) | events;
    }

    static_assert(KICKOS_KERNEL_CORES == 2, "core one's dispatch entry is the peer of core zero");
    static_assert(KICKOS_SEAM_BUDGET_IRQ_BINDINGS == 1 and KICKOS_SEAM_BUDGET_NOTIFICATIONS == 1,
                  "the arms count one binding and one notification against the task by hand");
    static_assert(KICKOS_SEAM_IRQ_BINDINGS > 2 and KICKOS_SEAM_NOTIFY > 2,
                  "the pools have slots past the budgets, so a refusal is the budget's");

    constexpr int LINE_A = 5;
    constexpr int LINE_B = 6;
    constexpr int LINE_CARRIER = 7;
    constexpr uint8_t PRIO = 10;

    class IrqRetireCharge : public KSeam
    {
    };

    Thread* g_holder = nullptr;
    uint32_t g_line = KCAP_INVALID;
    uint32_t g_note = KCAP_INVALID;
    int g_claim_inside = 0;
    int g_create_inside = 0;
    bool g_ran = false;

    // Inside core one's dispatch entry, as core zero: the release, then a claim of another line
    // and a create of another notification while the released binding still retires.
    void carrier(void*)
    {
        g_core = 0;
        {
            IrqLock lock;
            (void)handle_close(g_holder, g_line, lock);
            (void)handle_close(g_holder, g_note, lock);
        }
        uint32_t other = KCAP_INVALID;
        g_claim_inside = irq_claim(g_holder, LINE_B, 0, &other);
        g_create_inside = notify_create(g_holder, &other);
        g_ran = true;
        g_core = 1;
    }

    // A task's thread on core zero holding LINE_A, bound to a notification it holds.
    void seat_holder()
    {
        g_holder = seat_pool(0, PRIO);
        join_task(g_holder, task(0));
        attach_caps(g_holder, KICKOS_SEAM_CAP_WIDTH);
        g_holder->affinity = 1u;
        {
            IrqLock lock;
            sched::reschedule(nullptr, lock);
        }
        ASSERT_EQ(notify_create(g_holder, &g_note), 0);
        ASSERT_EQ(irq_claim(g_holder, LINE_A, 0, &g_line), 0);
        ASSERT_EQ(watch_call(g_holder, watch_spec(KOS_WATCH_IRQ, KOS_IRQ_FIRED), g_line, g_note, 0), 0);
        ASSERT_TRUE(irq_attach(LINE_CARRIER, carrier, nullptr));
        g_ran = false;
    }

    void peer_dispatch()
    {
        g_core = 1;
        kickos_isr_irq(LINE_CARRIER);
        g_core = 0;
    }
}

TEST_F(IrqRetireCharge, a_retiring_binding_is_charged_to_its_last_holder_until_reclaimed)
{
    seat_holder();
    peer_dispatch();
    ASSERT_TRUE(g_ran) << "the carrier handler never ran inside core one's dispatch entry";
    EXPECT_EQ(g_claim_inside, kickos::IRQ_CLAIM_RETIRING)
        << "the released binding still holds its slot, so the task's claim of another line "
           "takes one past its budget";
    uint32_t other = KCAP_INVALID;
    EXPECT_EQ(irq_claim(g_holder, LINE_B, 0, &other), 0)
        << "once core one left its dispatch the slot returns, and the charge with it";
}

TEST_F(IrqRetireCharge, a_retiring_binding_holds_no_notification)
{
    seat_holder();
    peer_dispatch();
    ASSERT_TRUE(g_ran) << "the carrier handler never ran inside core one's dispatch entry";
    EXPECT_EQ(g_create_inside, 0) << "the whole budget is one, and the first is gone";
}

namespace
{
    constexpr int LINE_SECOND = LINE_CARRIER + 1;
    constexpr int LINE_RELEASES = LINE_CARRIER + 2;

    void nothing(void*)
    {
    }

    bool retiring(int line)
    {
        IrqLock lock;
        return irq_line_retiring(line);
    }

    bool g_first_inside = false;

    // Inside core one's dispatch entry: a release by core zero, a pass of core one nested in the same
    // dispatch, then a second release, behind the batch core one holds open.
    void releases(void*)
    {
        g_core = 0;
        {
            IrqLock lock;
            (void)handle_close(g_holder, g_line, lock);
        }
        dispatch_as(1);
        {
            IrqLock lock;
            irq_retire_drain();
        }
        g_first_inside = retiring(LINE_A);
        irq_detach(LINE_SECOND);
        g_ran = true;
        g_core = 1;
    }
}

TEST_F(IrqRetireCharge, a_drain_inside_the_dispatch_that_holds_a_release_reclaims_nothing)
{
    seat_holder();
    Thread* const peer = seat_pool(2, PRIO);
    peer->affinity = 1u << 1;
    (void)seat_idle_on(0, core_at(1));
    testfix::seat_running_on(peer, core_at(1));
    ASSERT_TRUE(irq_attach(LINE_SECOND, nothing, nullptr));
    ASSERT_TRUE(irq_attach(LINE_RELEASES, releases, nullptr));
    g_core = 1;
    kickos_isr_irq(LINE_RELEASES);
    g_core = 0;
    ASSERT_TRUE(g_ran) << "the handler never ran inside core one's dispatch entry";
    EXPECT_TRUE(g_first_inside) << "reclaimed under the dispatch that may still read it";
    EXPECT_TRUE(retiring(LINE_A)) << "fixture: reclaimed with no drain";
    EXPECT_TRUE(retiring(LINE_SECOND));
    {
        IrqLock lock;
        irq_retire_drain();
    }
    EXPECT_FALSE(retiring(LINE_A)) << "a drain past the dispatch left the first release";
    EXPECT_FALSE(retiring(LINE_SECOND)) << "the release behind the first batch was left";
}
