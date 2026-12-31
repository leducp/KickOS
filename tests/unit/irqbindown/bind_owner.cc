// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Covers the three holders of a notification's reference, one arm each: every capability
// naming it, the bind, and each attached IRQ binding. The bind keeps its own reference
// instead of leaning on a capability, since that capability's own close would otherwise hand
// the object to a stranger.

#include <kickos/cap.h>
#include <kickos/instance.h>
#include <kickos/irq.h>
#include <kickos/irqlock.h>
#include <kickos/notify.h>
#include <kickos/sched.h>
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

    constexpr int LINE = 5;
    constexpr uint8_t PRIO_SERVER = 10;

    class IrqBindOwn : public KSeam
    {
    };

    int obj_of(Thread* t, uint32_t cap)
    {
        IrqLock lock;
        CapEntry const* const e = cap_lookup(t, cap);
        if (e == nullptr)
        {
            return -1;
        }
        return e->obj;
    }

    // Add an alias and its object reference; cap_install does not increment it.
    uint32_t alias(Thread* t, int obj, CapType type, uint8_t rights)
    {
        IrqLock lock;
        uint32_t cap = KCAP_INVALID;
        EXPECT_TRUE(obj_ref_inc(type, obj, rights));
        EXPECT_EQ(cap_install(t, obj, type, rights, &cap), 0);
        return cap;
    }

    uint32_t pending_of(int obj)
    {
        Notification const* const n = kernel().notifies.resolve(obj);
        if (n == nullptr)
        {
            return 0;
        }
        return n->pending;
    }

    struct Served
    {
        Thread* server;
        uint32_t note;  // the full-rights capability notify_create handed out
        uint32_t claim; // the CAP_IRQ for LINE
        int obj;        // the notification's global handle
    };

    // A server holding a notification, plus a claimed line attached to it on
    // bit 0. The line's own capability stays open: the arms below decide when it closes.
    Served seat_server()
    {
        Served b{};
        b.server = seat_pool(0, PRIO_SERVER);
        attach_caps(b.server, KICKOS_SEAM_CAP_WIDTH);
        {
            IrqLock lock;
            sched::reschedule(nullptr, lock);
        }
        EXPECT_EQ(notify_create(b.server, &b.note), 0);
        b.obj = obj_of(b.server, b.note);
        EXPECT_GE(b.obj, 0);
        EXPECT_EQ(irq_claim(b.server, LINE, 0, &b.claim), 0);
        EXPECT_EQ(watch_call(b.server, watch_spec(KOS_WATCH_IRQ, KOS_IRQ_FIRED), b.claim, b.note, 0), 0);
        return b;
    }
}

// A SIGNAL copy is one holder among several: closing it does not take the object away.
TEST_F(IrqBindOwn, closing_a_signal_alias_leaves_the_object_standing)
{
    Served const b = seat_server();
    uint32_t const doorbell = alias(b.server, b.obj, CapType::CAP_NOTIFY, CAP_SIGNAL);

    {
        IrqLock lock;
        ASSERT_EQ(handle_close(b.server, doorbell, lock), 0);
    }

    // The remaining authority still delivers.
    EXPECT_EQ(notify_signal(b.server, b.note), 0);
    EXPECT_EQ(pending_of(b.obj) & 1u, 1u);
}

// A bit handed to a thread that ends before it runs again is left for the next server.
TEST_F(IrqBindOwn, a_bit_handed_to_a_dying_thread_goes_back_to_pending)
{
    Served const b = seat_server();
    // A second holder, so the object survives the dying thread's own capability sweep and
    // the arm can read what that sweep left.
    Thread* const keeper = seat_pool(1, PRIO_SERVER);
    attach_caps(keeper, KICKOS_SEAM_CAP_WIDTH);
    (void)alias(keeper, b.obj, CapType::CAP_NOTIFY, CAP_WAIT);
    Notification* const n = kernel().notifies.resolve(b.obj);
    testfix::park_on_notification(b.server, n, 1u);
    ASSERT_EQ(notify_signal(keeper, alias(keeper, b.obj, CapType::CAP_NOTIFY, CAP_SIGNAL)), 0);
    ASSERT_EQ(testfix::handed_to(b.server), 1u);
    ASSERT_EQ(n->pending, 0u);

    {
        IrqLock lock;
        b.server->dying = true;
        notify_thread_ended(b.server, lock);
    }
    testfix::sweep(b.server);

    ASSERT_NE(kernel().notifies.resolve(b.obj), nullptr) << "the keeper's reference was lost";
    EXPECT_EQ(b.server->notify_on, nullptr);
    EXPECT_EQ(pending_of(b.obj), 1u) << "the next server's event was discarded";
}

// The line's event counts as taken once the woken thread runs: an ack before that would let a level
// line fire again with nobody having served its device.
TEST_F(IrqBindOwn, an_ack_before_the_woken_thread_runs_leaves_the_line_masked)
{
    Served const b = seat_server();
    ASSERT_EQ(irq_ack(b.server, b.claim), 0);
    ASSERT_TRUE(g_line_armed[LINE]);
    Thread* const waiter = seat_pool(1, PRIO_SERVER);
    testfix::park_on_notification(waiter, kernel().notifies.resolve(b.obj), 1u);
    kickos_isr_irq(LINE);
    ASSERT_EQ(testfix::handed_to(waiter), 1u);
    ASSERT_FALSE(g_line_armed[LINE]);

    EXPECT_EQ(irq_ack(b.server, b.claim), 0);
    EXPECT_FALSE(g_line_armed[LINE]);
}

// The object can be freed between the raise that woke a thread and that thread's run.
TEST_F(IrqBindOwn, a_freed_object_is_named_by_no_thread_it_woke)
{
    Thread* const t = seat_pool(1, PRIO_SERVER);
    attach_caps(t, KICKOS_SEAM_CAP_WIDTH);
    uint32_t note = KCAP_INVALID;
    ASSERT_EQ(notify_create(t, &note), 0);
    int const obj = obj_of(t, note);
    testfix::park_on_notification(t, kernel().notifies.resolve(obj), 1u);
    ASSERT_EQ(notify_signal(t, note), 0);
    ASSERT_EQ(testfix::handed_to(t), 1u);
    {
        IrqLock lock;
        ASSERT_EQ(handle_close(t, note, lock), 0);
    }
    ASSERT_EQ(kernel().notifies.resolve(obj), nullptr);
    EXPECT_EQ(t->notify_on, nullptr) << "the woken thread names a freed slot";
}

// An attached IRQ binding is a holder too: with every capability closed, the line's own
// reference is what is left, and it goes with the line.
TEST_F(IrqBindOwn, the_attached_line_holds_the_last_reference_and_releases_it_at_its_own_death)
{
    Served const b = seat_server();

    {
        IrqLock lock;
        ASSERT_EQ(handle_close(b.server, b.note, lock), 0);
    }
    ASSERT_NE(kernel().notifies.resolve(b.obj), nullptr)
        << "the attached line's reference was never taken";

    {
        IrqLock lock;
        ASSERT_EQ(handle_close(b.server, b.claim, lock), 0);
    }
    EXPECT_EQ(kernel().irq_bindings.resolve(obj_of(b.server, b.claim)), nullptr);
    EXPECT_EQ(kernel().notifies.resolve(b.obj), nullptr) << "the object outlived every holder";
}

// Teardown releases both kinds through the sweep.
TEST_F(IrqBindOwn, teardown_releases_the_object_through_the_last_holder_it_closes)
{
    Served const b = seat_server();
    (void)alias(b.server, b.obj, CapType::CAP_NOTIFY, CAP_WAIT);
    (void)alias(b.server, b.obj, CapType::CAP_NOTIFY, CAP_SIGNAL);

    {
        IrqLock lock;
        b.server->dying = true;
    }
    testfix::sweep(b.server);

    EXPECT_EQ(kernel().notifies.resolve(b.obj), nullptr);
    EXPECT_EQ(b.server->task->caps.irq_live, 0);
}

// A line attached to a notification at its reference ceiling is not attached: the binding would
// raise into an object it holds no reference on.
TEST_F(IrqBindOwn, an_attach_at_the_reference_ceiling_is_refused_and_attaches_nothing)
{
    Thread* const t = seat_pool(0, PRIO_SERVER);
    attach_caps(t, KICKOS_SEAM_CAP_WIDTH);
    {
        IrqLock lock;
        sched::reschedule(nullptr, lock);
    }
    uint32_t note = KCAP_INVALID;
    ASSERT_EQ(notify_create(t, &note), 0);
    uint32_t claim = KCAP_INVALID;
    ASSERT_EQ(irq_claim(t, LINE, 0, &claim), 0);
    int const obj = obj_of(t, note);
    int const idx = kernel().notifies.live_index(obj);
    ASSERT_GE(idx, 0);
    uint8_t const held = kernel().notifies.refs()[idx];
    kernel().notifies.refs()[idx] = UINT8_MAX;
    EXPECT_EQ(watch_call(t, watch_spec(KOS_WATCH_IRQ, KOS_IRQ_FIRED), claim, note, 0),
              -KOS_EOVERFLOW);
    EXPECT_EQ(kernel().notifies.refs()[idx], UINT8_MAX);
    IrqBinding const* const bnd = kernel().irq_bindings.resolve(obj_of(t, claim));
    ASSERT_NE(bnd, nullptr);
    EXPECT_EQ(bnd->notify, nullptr);
    EXPECT_EQ(kernel().notifies.resolve(obj)->signallers, NOTIFY_SIGNALLER_NONE);
    kernel().notifies.refs()[idx] = held;
}

// The release masks the line before it drops the route: the seam requires the line masked
// across the call.
TEST_F(IrqBindOwn, the_last_close_masks_the_line_before_it_drops_the_route)
{
    Served const b = seat_server();
    ASSERT_EQ(irq_ack(b.server, b.claim), 0);
    ASSERT_TRUE(g_line_armed[LINE]) << "the ack left the line masked, so nothing below is tested";
    g_routed_armed = -1;

    {
        IrqLock lock;
        ASSERT_EQ(handle_close(b.server, b.claim, lock), 0);
    }

    EXPECT_EQ(g_routed_armed, 0) << "the route was dropped while the line was still armed";
    EXPECT_FALSE(g_line_armed[LINE]) << "the release left the line armed";
}
