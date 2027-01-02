// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Covers the holders of a notification's reference, its capabilities and each attached IRQ binding,
// and what ends an attachment: the line's own end, or the last capability to wait.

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

    void close_cap(Thread* t, uint32_t cap)
    {
        IrqLock lock;
        ASSERT_EQ(handle_close(t, cap, lock), 0);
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

    IrqBinding const* binding_of(Served const& b)
    {
        return kernel().irq_bindings.resolve(obj_of(b.server, b.claim));
    }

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

// An attached IRQ binding is a holder too, for as long as somebody can wait for it. A capability to
// signal alone keeps the object, not the line.
TEST_F(IrqBindOwn, the_last_capability_to_wait_lets_the_line_go)
{
    Served const b = seat_server();
    uint32_t const doorbell = alias(b.server, b.obj, CapType::CAP_NOTIFY, CAP_SIGNAL);
    uint32_t const second = alias(b.server, b.obj, CapType::CAP_NOTIFY, CAP_WAIT);
    ASSERT_EQ(irq_ack(b.server, b.claim), 0);
    ASSERT_TRUE(g_line_armed[LINE]);

    close_cap(b.server, b.note);
    EXPECT_TRUE(g_line_armed[LINE]) << "somebody can still wait for it";
    close_cap(b.server, second);

    EXPECT_FALSE(g_line_armed[LINE]);
    EXPECT_EQ(binding_of(b)->notify, nullptr);
    EXPECT_EQ(irq_ack(b.server, b.claim), -KOS_EINVAL) << "a line attached to nothing was armed";
    Notification const* const n = kernel().notifies.resolve(b.obj);
    ASSERT_NE(n, nullptr) << "the doorbell holds it";
    EXPECT_EQ(n->signallers, NOTIFY_SIGNALLER_NONE);
    close_cap(b.server, doorbell);
    EXPECT_EQ(kernel().notifies.resolve(b.obj), nullptr);
}

// The right alone given up is the same end, and each line of the object goes.
TEST_F(IrqBindOwn, the_right_to_wait_given_up_lets_every_line_go)
{
    Served const b = seat_server();
    uint32_t other = KCAP_INVALID;
    ASSERT_EQ(irq_claim(b.server, LINE + 1, 0, &other), 0);
    ASSERT_EQ(watch_call(b.server, watch_spec(KOS_WATCH_IRQ, KOS_IRQ_FIRED), other, b.note, 0), 0);
    ASSERT_EQ(irq_ack(b.server, b.claim), 0);
    ASSERT_EQ(irq_ack(b.server, other), 0);

    {
        IrqLock lock;
        ASSERT_EQ(cap_narrow(b.server, b.note, CAP_SIGNAL, lock), 0);
    }
    EXPECT_FALSE(g_line_armed[LINE]);
    EXPECT_FALSE(g_line_armed[LINE + 1]);
    EXPECT_EQ(irq_ack(b.server, b.claim), -KOS_EINVAL);
    EXPECT_EQ(irq_ack(b.server, other), -KOS_EINVAL);
}

// The next attachment starts as a fresh claim's: closed, and what came before its first arm forgotten.
TEST_F(IrqBindOwn, a_line_let_go_of_is_attached_again_as_a_fresh_claim)
{
    Served const b = seat_server();
    ASSERT_EQ(irq_ack(b.server, b.claim), 0);
    kickos_isr_irq(LINE); // raised, never taken
    close_cap(b.server, b.note);

    uint32_t note = KCAP_INVALID;
    ASSERT_EQ(notify_create(b.server, &note), 0);
    ASSERT_EQ(watch_call(b.server, watch_spec(KOS_WATCH_IRQ, KOS_IRQ_FIRED), b.claim, note, 0), 0);
    int const obj = obj_of(b.server, note);
    EXPECT_FALSE(g_line_armed[LINE]);
    uint32_t const clears = g_line_clears[LINE];

    ASSERT_EQ(irq_ack(b.server, b.claim), 0);
    EXPECT_TRUE(g_line_armed[LINE]);
    EXPECT_EQ(g_line_clears[LINE], clears + 1u) << "a raise of the last holder's reached this one";
    kickos_isr_irq(LINE);
    EXPECT_EQ(pending_of(obj), 1u);
}

// In the other order the line gives the reference back at its own close.
TEST_F(IrqBindOwn, a_closed_line_holds_its_object_no_more)
{
    Served const b = seat_server();
    close_cap(b.server, b.claim);
    Notification const* const n = kernel().notifies.resolve(b.obj);
    ASSERT_NE(n, nullptr);
    EXPECT_EQ(n->signallers, NOTIFY_SIGNALLER_NONE);
    close_cap(b.server, b.note);
    EXPECT_EQ(kernel().notifies.resolve(b.obj), nullptr);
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
