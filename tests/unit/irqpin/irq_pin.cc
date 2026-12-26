// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include <kickos/cap.h>
#include <kickos/instance.h>
#include <kickos/irq.h>
#include <kickos/irqlock.h>
#include <kickos/notify.h>
#include <kickos/task.h>
#include <kickos/watch.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>

#include "kseam_test.h"
#include "pin_model.h"

using namespace kickos;
using namespace kickos::testfix;
using namespace pinmodel;

namespace
{
    constexpr uint32_t PIN = 3;
    constexpr uint32_t NEXT = 4;
    constexpr uint32_t THIRD = 5;
    constexpr uint32_t SILENT = 6;  // raises no interrupt
    constexpr uint32_t TWIN = 35;   // on the channel of PIN
    constexpr uint32_t ABSENT = 7;  // a number no pin has
    constexpr uint32_t ALL_BITS = 0xFFFFFFFFu;
    constexpr uint32_t CORE_A = 0;
    constexpr uint32_t CORE_B = KICKOS_KERNEL_CORES - 1; // CORE_A's own at one core
    constexpr uint8_t PRIO_DRIVER = 10;

    int line_of(uint32_t pin)
    {
        return static_cast<int>(KICKOS_MAX_IRQ + pin);
    }

    void on_core([[maybe_unused]] uint32_t core)
    {
#if KICKOS_KERNEL_CORES > 1
        g_core = core;
#endif
    }

    // The controller line, taken on `core` for as long as it stands there.
    int deliver(uint32_t core = CORE_A)
    {
        int taken = 0;
        while (g_line_armed[PARENT] and raised())
        {
            on_core(core);
            kickos_isr_irq(PARENT);
            on_core(CORE_A);
            taken++;
            if (taken > 8)
            {
                ADD_FAILURE() << "the line never drops";
                break;
            }
        }
        return taken;
    }

    // A thread of a task of its own, pinned to `core`.
    Thread* holder(int slot, uint32_t core)
    {
        Thread* const t = seat_pool(slot, PRIO_DRIVER);
        attach_caps(t, KICKOS_SEAM_CAP_WIDTH);
        IrqLock lock;
        int err = 0;
        Task* const task = task_held(kernel().threads.kill_tag_of(t), &err, lock);
        EXPECT_NE(task, nullptr);
        join_task(t, task);
        policy_on_remove(t);
        seat_blocked(t);
#if KICKOS_KERNEL_CORES > 1
        t->affinity = 1u << core;
#else
        (void)core;
#endif
        return t;
    }

    void give(Thread* t, uint32_t pin)
    {
        IrqLock lock;
        EXPECT_EQ(task_pin_claim(t->task, pin, nullptr), 0);
    }

    int claim(Thread* t, uint32_t pin, uint32_t* cap, uint32_t core = CORE_A, unsigned int flags = 0)
    {
        on_core(core);
        int const rc = irq_claim(t, line_of(pin), flags, cap);
        on_core(CORE_A);
        return rc;
    }

    int trigger(Thread* t, uint32_t pin, uint32_t what)
    {
        IrqLock lock;
        return irq_pin_trigger_set(t->task, pin, what);
    }

    struct Watch
    {
        Thread* t;
        uint32_t note;
        uint32_t line;
    };

    Watch watch(int slot, uint32_t pin, uint32_t what, uint32_t core = CORE_A)
    {
        Watch w{};
        w.t = holder(slot, core);
        give(w.t, pin);
        EXPECT_EQ(notify_create(w.t, &w.note), 0);
        EXPECT_EQ(claim(w.t, pin, &w.line, core), 0);
        EXPECT_EQ(watch_call(w.t, (KOS_WATCH_IRQ << KOS_WATCH_KIND_SHIFT) | KOS_IRQ_FIRED, w.line, w.note, nullptr), 0);
        EXPECT_EQ(notify_bind(w.t, w.note), 0);
        EXPECT_EQ(trigger(w.t, pin, what), 0);
        EXPECT_EQ(irq_ack(w.t, w.line), 0);
        return w;
    }

    uint32_t pending(Watch const& w)
    {
        IrqLock lock;
        return kernel().notifies.resolve(cap_lookup(w.t, w.note)->obj)->pending;
    }

    // Takes the event, as a wait that finds it does, the line still waiting for its ack.
    void take(Watch const& w)
    {
        EXPECT_EQ(notify_wait(w.t, ALL_BITS, KOS_LIMIT_NONE), notify_wait_bits(1u));
        EXPECT_EQ(pending(w), 0u);
    }

    void close(Watch const& w)
    {
        IrqLock lock;
        EXPECT_EQ(handle_close(w.t, w.line, lock), 0);
    }

    class IrqPin : public KSeam
    {
      protected:
        void SetUp() override
        {
            KSeam::SetUp();
            pinmodel::reset();
        }
    };
}

TEST_F(IrqPin, a_claim_needs_the_pin_or_a_free_one_and_the_authority_to_give_it)
{
    Thread* const t = holder(0, CORE_A);
    uint32_t cap = 0;
    EXPECT_EQ(claim(t, PIN, &cap), -KOS_EACCES) << "a pin nobody holds is not the caller's";
    t->authority = AUTH_IRQ | AUTH_PINS;
    EXPECT_EQ(claim(t, PIN, &cap), 0) << "the init claims a line ahead of the task it gives the pin to";

    Thread* const o = holder(1, CORE_A);
    give(o, NEXT);
    EXPECT_EQ(claim(t, NEXT, &cap), -KOS_EACCES) << "another task's pin";
    EXPECT_EQ(claim(o, NEXT, &cap), 0);
}

TEST_F(IrqPin, a_claim_refuses_a_line_that_is_no_pins)
{
    Thread* const t = holder(0, CORE_A);
    t->authority = AUTH_IRQ | AUTH_PINS;
    uint32_t cap = 0;
    EXPECT_EQ(claim(t, KICKOS_CHIP_PIN_COUNT, &cap), -KOS_EINVAL);
    EXPECT_EQ(claim(t, ABSENT, &cap), -KOS_EINVAL) << "as kos_pin_trigger_set answers for it";
    EXPECT_EQ(claim(t, SILENT, &cap), -KOS_ENOTSUP);
    EXPECT_EQ(claim(t, PIN, &cap, CORE_A, KOS_IRQ_LEVEL), -KOS_EINVAL) << "kos_pin_trigger_set says the trigger";
    EXPECT_EQ(irq_line_admit(line_of(PIN)), -KOS_EINVAL) << "no path but a claim takes a pin's line";
    EXPECT_FALSE(irq_attach(line_of(PIN), [](void*) {}, nullptr));
}

TEST_F(IrqPin, a_channel_has_one_line_at_a_time)
{
    Watch const w = watch(0, PIN, KOS_PIN_TRIGGER_RISE);
    Thread* const o = holder(1, CORE_A);
    give(o, TWIN);
    uint32_t cap = 0;
    EXPECT_EQ(claim(w.t, PIN, &cap), -KOS_EBUSY);
    EXPECT_EQ(claim(o, TWIN, &cap), -KOS_EBUSY);
    EXPECT_EQ(trigger(o, TWIN, KOS_PIN_TRIGGER_FALL), -KOS_EBUSY);
    EXPECT_EQ(g_channel[PIN].trigger, KOS_PIN_TRIGGER_RISE);
    EXPECT_EQ(g_channel[PIN].pin, PIN);

    close(w);
    EXPECT_EQ(trigger(o, TWIN, KOS_PIN_TRIGGER_FALL), -KOS_ENXIO);
    ASSERT_EQ(claim(o, TWIN, &cap), 0);
    EXPECT_EQ(trigger(o, TWIN, KOS_PIN_TRIGGER_FALL), 0);
    EXPECT_EQ(g_channel[PIN].pin, TWIN);
}

TEST_F(IrqPin, a_controller_line_somebody_else_has_refuses_the_claim)
{
    ASSERT_TRUE(irq_attach(PARENT, [](void*) {}, nullptr));
    Thread* const t = holder(0, CORE_A);
    give(t, PIN);
    uint32_t cap = 0;
    EXPECT_EQ(claim(t, PIN, &cap), -KOS_EBUSY);
}

TEST_F(IrqPin, a_trigger_is_refused_in_the_order_the_header_gives)
{
    Thread* const t = holder(0, CORE_A);
    Thread* const o = holder(1, CORE_A);
    give(o, NEXT);
    give(t, PIN);
    give(t, SILENT);
    EXPECT_EQ(trigger(t, ABSENT, 5u), -KOS_EINVAL);
    EXPECT_EQ(trigger(t, ABSENT, 32u + KOS_PIN_TRIGGER_RISE), -KOS_EINVAL);
    EXPECT_EQ(trigger(t, ABSENT, KOS_PIN_TRIGGER_RISE), -KOS_EINVAL);
    EXPECT_EQ(trigger(t, NEXT, KOS_PIN_TRIGGER_RISE), -KOS_EACCES);
    EXPECT_EQ(trigger(t, SILENT, KOS_PIN_TRIGGER_RISE), -KOS_ENOTSUP);
    EXPECT_EQ(trigger(t, PIN, KOS_PIN_TRIGGER_RISE), -KOS_ENXIO);
}

TEST_F(IrqPin, a_trigger_the_chip_lacks_leaves_the_one_that_is_set)
{
    ASSERT_EQ(KICKOS_PIN_TRIGGERS & (1u << KOS_PIN_TRIGGER_LOW), 1u << KOS_PIN_TRIGGER_LOW);
    Watch const w = watch(0, PIN, KOS_PIN_TRIGGER_LOW);
    EXPECT_EQ(trigger(w.t, PIN, 6u), -KOS_EINVAL);
    EXPECT_EQ(g_channel[PIN].trigger, KOS_PIN_TRIGGER_LOW);
}

TEST_F(IrqPin, an_edge_is_one_event_and_the_ack_brings_the_next)
{
    Watch const w = watch(0, PIN, KOS_PIN_TRIGGER_RISE);
    drive(PIN, true);
    EXPECT_EQ(deliver(), 1);
    EXPECT_EQ(pending(w), 1u);
    take(w);
    EXPECT_FALSE(g_channel[PIN].open) << "until the ack";
    EXPECT_EQ(deliver(), 0) << "one edge, delivered twice";

    drive(PIN, false);
    EXPECT_EQ(irq_ack(w.t, w.line), 0);
    EXPECT_EQ(deliver(), 0) << "a fall is not its trigger";
    drive(PIN, true);
    EXPECT_EQ(deliver(), 1);
    EXPECT_EQ(pending(w), 1u);
}

TEST_F(IrqPin, edges_before_the_ack_come_as_one_at_the_ack)
{
    Watch const w = watch(0, PIN, KOS_PIN_TRIGGER_BOTH);
    drive(PIN, true);
    ASSERT_EQ(deliver(), 1);
    drive(PIN, false);
    EXPECT_EQ(deliver(), 0) << "an unacknowledged pin interrupted";
    take(w);
    drive(PIN, true);
    EXPECT_EQ(pending(w), 0u);
    EXPECT_EQ(irq_ack(w.t, w.line), 0);
    EXPECT_EQ(deliver(), 1);
    EXPECT_EQ(pending(w), 1u) << "the edges of before the ack were lost";
    take(w);
    EXPECT_EQ(irq_ack(w.t, w.line), 0);
    EXPECT_EQ(irq_ack(w.t, w.line), 0);
    EXPECT_EQ(deliver(), 0);
    EXPECT_EQ(pending(w), 0u);
}

// The same over a chip that keeps a closed channel's edge by interrupting once more (pin_irq.h).
TEST_F(IrqPin, a_chip_that_keeps_an_edge_by_interrupting_wakes_nobody_before_the_ack)
{
    g_keeps_by_interrupting = true;
    uint32_t const before = irq_spurious_count();
    Watch const w = watch(0, PIN, KOS_PIN_TRIGGER_BOTH);
    drive(PIN, true);
    ASSERT_EQ(deliver(), 1);
    take(w);
    drive(PIN, false);
    EXPECT_EQ(deliver(), 1);
    drive(PIN, true);
    EXPECT_EQ(deliver(), 0) << "once is enough";
    EXPECT_EQ(pending(w), 0u) << "delivered before its ack";
    EXPECT_EQ(irq_ack(w.t, w.line), 0);
    EXPECT_EQ(deliver(), 1);
    EXPECT_EQ(pending(w), 1u);
    EXPECT_EQ(irq_spurious_count(), before);
}

TEST_F(IrqPin, an_edge_between_the_trigger_and_the_first_wait_is_kept)
{
    Watch w{};
    w.t = holder(0, CORE_A);
    give(w.t, PIN);
    ASSERT_EQ(notify_create(w.t, &w.note), 0);
    ASSERT_EQ(claim(w.t, PIN, &w.line), 0);
    EXPECT_EQ(irq_ack(w.t, w.line), -KOS_EINVAL) << "it signals nothing yet";
    ASSERT_EQ(trigger(w.t, PIN, KOS_PIN_TRIGGER_RISE), 0);
    drive(PIN, true);
    EXPECT_EQ(deliver(), 0);
    ASSERT_EQ(watch_call(w.t, (KOS_WATCH_IRQ << KOS_WATCH_KIND_SHIFT) | KOS_IRQ_FIRED, w.line, w.note, nullptr), 0);
    ASSERT_EQ(notify_bind(w.t, w.note), 0);
    EXPECT_EQ(irq_ack(w.t, w.line), 0);
    EXPECT_EQ(deliver(), 1);
    EXPECT_EQ(pending(w), 1u);
}

TEST_F(IrqPin, a_level_that_stands_comes_back_at_each_ack_and_one_that_left_does_not)
{
    Watch const w = watch(0, PIN, KOS_PIN_TRIGGER_HIGH);
    drive(PIN, true);
    EXPECT_EQ(deliver(), 1);
    take(w);
    EXPECT_EQ(irq_ack(w.t, w.line), 0);
    EXPECT_EQ(deliver(), 1) << "the level still stands";
    take(w);
    drive(PIN, false);
    EXPECT_EQ(irq_ack(w.t, w.line), 0);
    EXPECT_EQ(deliver(), 0) << "a level that left before the ack";
    EXPECT_EQ(pending(w), 0u);
}

TEST_F(IrqPin, two_pins_at_once_reach_their_two_holders_in_one_interrupt)
{
    Watch const a = watch(0, PIN, KOS_PIN_TRIGGER_RISE);
    Watch const b = watch(1, NEXT, KOS_PIN_TRIGGER_RISE);
    Watch const c = watch(2, THIRD, KOS_PIN_TRIGGER_RISE);
    drive(PIN, true);
    drive(THIRD, true);
    EXPECT_EQ(deliver(), 1);
    EXPECT_EQ(pending(a), 1u);
    EXPECT_EQ(pending(b), 0u);
    EXPECT_EQ(pending(c), 1u);
    EXPECT_TRUE(g_channel[NEXT].open);
}

TEST_F(IrqPin, a_new_trigger_drops_what_the_old_one_latched_and_keeps_the_wait)
{
    Watch const w = watch(0, PIN, KOS_PIN_TRIGGER_RISE);
    EXPECT_EQ(trigger(w.t, PIN, KOS_PIN_TRIGGER_NONE), 0);
    drive(PIN, true);
    EXPECT_EQ(deliver(), 0);
    EXPECT_EQ(irq_ack(w.t, w.line), 0);
    EXPECT_FALSE(g_channel[PIN].open) << "a pin with no trigger was opened";
    EXPECT_EQ(trigger(w.t, PIN, KOS_PIN_TRIGGER_FALL), 0);
    EXPECT_EQ(deliver(), 0);
    drive(PIN, false);
    EXPECT_EQ(deliver(), 1);
    EXPECT_EQ(trigger(w.t, PIN, KOS_PIN_TRIGGER_RISE), 0);
    EXPECT_FALSE(g_channel[PIN].open) << "before its ack";
}

TEST_F(IrqPin, a_discard_drops_the_edge_and_software_raises_no_pin)
{
    Watch const w = watch(0, PIN, KOS_PIN_TRIGGER_RISE);
    drive(PIN, true);
    ASSERT_EQ(deliver(), 1);
    take(w);
    drive(PIN, false);
    drive(PIN, true);
    EXPECT_EQ(irq_discard(w.t, w.line), 0);
    EXPECT_EQ(irq_ack(w.t, w.line), 0);
    EXPECT_EQ(deliver(), 0);
    EXPECT_EQ(irq_raise(w.t, w.line), -KOS_ENOTSUP);
}

TEST_F(IrqPin, a_released_line_is_silent_and_free_at_once)
{
    Watch const w = watch(0, PIN, KOS_PIN_TRIGGER_HIGH);
    drive(PIN, true);
    close(w);
    EXPECT_FALSE(g_channel[PIN].open);
    EXPECT_EQ(g_channel[PIN].trigger, KOS_PIN_TRIGGER_NONE);
    EXPECT_EQ(deliver(), 0);
    uint32_t cap = 0;
    EXPECT_EQ(claim(w.t, PIN, &cap), 0);
    EXPECT_EQ(g_channel[PIN].trigger, KOS_PIN_TRIGGER_NONE);
}

// The pin of a create that is refused is its lender's as it was.
TEST_F(IrqPin, a_lent_pin_loses_its_trigger_as_the_borrower_starts_and_not_before)
{
    for (bool const starts : {false, true})
    {
        SCOPED_TRACE(starts);
        KSeam::SetUp();
        pinmodel::reset();
        Watch const w = watch(0, PIN, KOS_PIN_TRIGGER_RISE);
        {
            IrqLock lock;
            int err = 0;
            Task* const mate = task_held(kernel().threads.kill_tag_of(w.t), &err, lock);
            ASSERT_NE(mate, nullptr);
            ASSERT_EQ(task_pin_claim(mate, PIN, w.t->task), 0);
            EXPECT_EQ(g_channel[PIN].trigger, KOS_PIN_TRIGGER_RISE);
            if (starts)
            {
                task_mark_started(mate);
                EXPECT_EQ(g_channel[PIN].trigger, KOS_PIN_TRIGGER_NONE);
            }
            task_drop_hold(mate, lock);
            ASSERT_EQ(task_pin_check(w.t->task, PIN), 0) << "fixture: the pin never came back";
        }
        int wanted = 1;
        if (starts)
        {
            wanted = 0;
        }
        drive(PIN, true);
        EXPECT_EQ(deliver(), wanted);
        EXPECT_EQ(pending(w), static_cast<uint32_t>(wanted));
    }
}

// The line stays with another task than the pin's, so it outlives the holding.
TEST_F(IrqPin, a_pin_whose_holder_died_or_lent_it_on_raises_nothing_whoever_has_its_line)
{
    for (bool const dies : {false, true})
    {
        KSeam::SetUp();
        pinmodel::reset();
        Watch w{};
        w.t = holder(0, CORE_A);
        w.t->authority = AUTH_IRQ | AUTH_PINS;
        ASSERT_EQ(notify_create(w.t, &w.note), 0);
        ASSERT_EQ(claim(w.t, PIN, &w.line), 0);
        ASSERT_EQ(watch_call(w.t, (KOS_WATCH_IRQ << KOS_WATCH_KIND_SHIFT) | KOS_IRQ_FIRED, w.line, w.note, nullptr), 0);
        ASSERT_EQ(notify_bind(w.t, w.note), 0);
        Thread* const o = holder(1, CORE_A);
        {
            IrqLock lock;
            int err = 0;
            Task* const mate = task_held(kernel().threads.kill_tag_of(w.t), &err, lock);
            ASSERT_NE(mate, nullptr);
            ASSERT_EQ(task_pin_claim(mate, PIN, nullptr), 0);
            task_mark_started(mate);
            ASSERT_EQ(irq_pin_trigger_set(mate, PIN, KOS_PIN_TRIGGER_BOTH), 0);
            ASSERT_EQ(irq_ack(w.t, w.line), 0);
            ASSERT_TRUE(g_channel[PIN].open);
            if (dies)
            {
                task_drop_hold(mate, lock);
                EXPECT_TRUE(task_pin_free(PIN)) << "fixture: the holder still lives";
            }
            else
            {
                ASSERT_EQ(task_pin_claim(o->task, PIN, mate), 0);
                task_mark_started(o->task);
            }
        }
        EXPECT_EQ(g_channel[PIN].trigger, KOS_PIN_TRIGGER_NONE);
        drive(PIN, true);
        EXPECT_EQ(deliver(), 0);
        EXPECT_EQ(irq_ack(w.t, w.line), 0);
        EXPECT_EQ(deliver(), 0);
        EXPECT_FALSE(g_channel[PIN].open);
    }
}

TEST_F(IrqPin, a_channel_opened_past_the_kernel_is_closed_and_wakes_nobody)
{
    Watch const w = watch(0, PIN, KOS_PIN_TRIGGER_RISE);
    uint32_t const before = irq_spurious_count();
    g_channel[NEXT] = {NEXT, KOS_PIN_TRIGGER_HIGH, true, true, true, false};
    EXPECT_EQ(deliver(), 1);
    EXPECT_FALSE(g_channel[NEXT].open);
    EXPECT_EQ(irq_spurious_count(), before + 1u);

    drive(PIN, true);
    ASSERT_EQ(deliver(), 1);
    take(w);
    drive(PIN, false);
    drive(PIN, true);
    g_channel[PIN].open = true;
    EXPECT_EQ(deliver(), 1);
    EXPECT_EQ(pending(w), 0u) << "delivered before its ack";
    EXPECT_EQ(irq_ack(w.t, w.line), 0);
    EXPECT_EQ(deliver(), 1) << "and lost";
}

// What another core does while the first level is between its look at the flags and the lock.
namespace
{
    Watch g_racer;

    void race_release()
    {
        close(g_racer);
    }

    void race_rebind()
    {
        close(g_racer);
        give(g_racer.t, NEXT);
        ASSERT_EQ(claim(g_racer.t, PIN, &g_racer.line), 0);
        ASSERT_EQ(watch_call(g_racer.t, (KOS_WATCH_IRQ << KOS_WATCH_KIND_SHIFT) | KOS_IRQ_FIRED, g_racer.line,
                             g_racer.note, nullptr), 0);
        ASSERT_EQ(trigger(g_racer.t, PIN, KOS_PIN_TRIGGER_RISE), 0);
        ASSERT_EQ(irq_ack(g_racer.t, g_racer.line), 0);
    }

    void race_retrigger()
    {
        ASSERT_EQ(trigger(g_racer.t, PIN, KOS_PIN_TRIGGER_FALL), 0);
    }
}

TEST_F(IrqPin, a_release_a_rebind_or_a_new_trigger_under_the_first_level_raises_nothing)
{
    for (auto const race : {race_release, race_rebind, race_retrigger})
    {
        KSeam::SetUp();
        pinmodel::reset();
        g_racer = watch(0, PIN, KOS_PIN_TRIGGER_RISE);
        drive(PIN, true);
        uint32_t const before = irq_spurious_count();
        g_after_fired = race;
        kickos_isr_irq(PARENT);
        EXPECT_EQ(irq_spurious_count(), before) << "a line released in between is no spurious interrupt";
        EXPECT_EQ(pending(g_racer), 0u) << "the old line's edge reached the new one";
        EXPECT_EQ(deliver(), 0);
    }
}

// A driver declaration's own lines, claimed for its entry thread as its create goes.
TEST_F(IrqPin, a_declared_line_of_a_pin_is_bound_as_a_controllers)
{
    Thread* const t = holder(0, CORE_A);
    uint32_t cap = 0;
    ASSERT_EQ(notify_create(t, &cap), 0);
    IrqLock lock;
    int const obj = cap_lookup(t, cap)->obj;
    Notification* const n = kernel().notifies.resolve(obj);
    auto const declare = [&](uint32_t pin, uint16_t slot, uint8_t bit, unsigned int flags)
    {
        return irq_declared_claim(t, line_of(pin), flags, CORE_A, slot, n, obj, bit, false, lock);
    };
    EXPECT_EQ(declare(PIN, 5, 0, 0), -KOS_EACCES) << "a pin the declaration was not given";
    ASSERT_EQ(task_pin_claim(t->task, PIN, nullptr), 0);
    ASSERT_EQ(task_pin_claim(t->task, TWIN, nullptr), 0);
    EXPECT_EQ(irq_declared_admit(line_of(PIN), KOS_IRQ_LEVEL, t->task, false), -KOS_EINVAL);
    ASSERT_EQ(irq_declared_admit(line_of(PIN), 0, t->task, false), 0);
    ASSERT_EQ(declare(PIN, 5, 2, 0), 0);
    EXPECT_EQ(kernel().irq_bindings.slot(0)->notify, n);
    EXPECT_EQ(kernel().irq_bindings.slot(0)->badge, 2u);
    EXPECT_EQ(declare(TWIN, 6, 3, 0), -KOS_EBUSY) << "two pins of one channel in one declaration";
    ASSERT_EQ(irq_pin_trigger_set(t->task, PIN, KOS_PIN_TRIGGER_RISE), 0);
    drive(PIN, true);
    EXPECT_FALSE(g_channel[PIN].open) << "before the first wait";
}

#if KICKOS_KERNEL_CORES > 1
// The controller line goes to the core of its first claim, whatever cores the pins' holders are on.
TEST_F(IrqPin, a_pin_reaches_a_holder_on_another_core_than_its_controller_line)
{
    Watch const a = watch(0, PIN, KOS_PIN_TRIGGER_RISE, CORE_A);
    Watch const b = watch(1, NEXT, KOS_PIN_TRIGGER_HIGH, CORE_B);
    drive(PIN, true);
    drive(NEXT, true);
    EXPECT_EQ(deliver(CORE_A), 1);
    EXPECT_EQ(pending(a), 1u);
    EXPECT_EQ(pending(b), 1u);
    EXPECT_FALSE(g_channel[NEXT].open);
    b.t->affinity = 1u << CORE_A;
    EXPECT_EQ(irq_ack(b.t, b.line), -KOS_EPERM) << "off its claim core";
}

TEST_F(IrqPin, a_claim_by_a_thread_free_to_move_is_refused)
{
    Thread* const t = holder(0, CORE_A);
    t->affinity = KICKOS_CORE_SET_ALL;
    give(t, PIN);
    uint32_t cap = 0;
    EXPECT_EQ(claim(t, PIN, &cap), -KOS_EPERM);
}
#endif
