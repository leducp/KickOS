// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Where a READY thread is placed across cores, at two kernel cores, over the real pick, the
// real switch_book and the real FIFO policy.
//
// The invariant: a READY thread never waits behind equal or higher priority while a started core
// in its mask has a level strictly below it. A same-core handoff is had by pinning. Two halves
// enforce it and both are read here:
//
//   the decline  a pass that leaves a READY thread behind an equal or higher one moves it, from
//                the holder's own structure, to the lowest core strictly below it and asks
//                that core.
//   the drop     a core whose level falls asks the holder of a thread it would now take to
//                push it, and the holder does on its next pass. No core takes a thread off
//                another's structure.
//
// A thread moved to a peer is handed to it, and only that peer's dispatch links it, so an arm
// asserting where a thread runs runs the target's dispatch first.
//
// The ask is a counter before it is a doorbell (kernel/sync/klock.cc), and a counter is
// readable on the host, where the doorbell is not.

#include <kickos/arch/arch.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/klock.h>
#include <kickos/sched.h>
#include <kickos/thread.h>

#include "kseam_test.h"

#include <new>

using namespace kickos;
using namespace kickos::testfix;

namespace
{
    constexpr KernelCore CORE_ME = testfix::core_at(0);   // the core the fixture speaks as
    constexpr KernelCore CORE_PEER = testfix::core_at(1); // the other core

    // Not ROOT_INDEX: ThreadPool::alloc retires root's slot.
    constexpr int SLOT_RUNNER = 1;
    constexpr int SLOT_HOG = 2;
    constexpr int SLOT_T = 3;
    constexpr int SLOT_U = 4;
    // Fixture storage rather than a pool slot: nothing scans for an idle thread.
    constexpr int SLOT_PEER_IDLE = 0;

    constexpr uint8_t PRIO_RUNNER = 6;
    constexpr uint8_t PRIO_UNDER = 5;
    constexpr uint8_t PRIO_LOW = 4;
    constexpr uint8_t PRIO_PEER_LOW = 3;
    constexpr uint8_t PRIO_HOG = 7;
    static_assert(PRIO_PEER_LOW < PRIO_LOW and PRIO_LOW < PRIO_UNDER and PRIO_UNDER < PRIO_RUNNER
                      and PRIO_RUNNER < PRIO_HOG,
                  "every arm below reads one ordering of these five; a reorder makes an arm "
                  "assert about whichever thread its scan reached first");

    void settle()
    {
        drain(CORE_ME);
        drain(CORE_PEER);
    }

    // pick_next's fallback is idle[core] unconditionally, and the fixture seats one for the
    // boot core alone. Added only: the peer has not started until something seats its current.
    Thread* add_peer_idle()
    {
        Thread* const t = &g_fx.t[SLOT_PEER_IDLE];
        t->base_prio = KICKOS_PRIO_IDLE;
        t->prio = KICKOS_PRIO_IDLE;
        t->id = static_cast<uint16_t>(SLOT_PEER_IDLE + 1);
        sched::add_idle(t, CORE_PEER);
        return t;
    }

    // As one core, for one scheduler pass. The seat travels with the identity: every keyed read
    // in the compiled sources resolves through g_core.
    void pass_as(uint32_t core)
    {
        uint32_t const was = g_core;
        g_core = core;
        {
            IrqLock lock;
            sched::reschedule(nullptr, lock);
        }
        g_core = was;
    }

    void wake_as(uint32_t core, Thread* t)
    {
        uint32_t const was = g_core;
        g_core = core;
        {
            IrqLock lock;
            sched::wake(t, lock);
        }
        g_core = was;
    }

    // The fixture refuses a park with no waker armed; a thread parked here stays parked.
    void leave_parked(Thread*)
    {
    }

    struct Duo
    {
        Thread* runner;    // RUNNING on CORE_ME at PRIO_RUNNER
        Thread* peer_idle; // RUNNING on CORE_PEER
    };

    // The peer started and idle, so its level is the lowest there is.
    Duo duo()
    {
        Duo d{};
        d.runner = seat_pool(SLOT_RUNNER, PRIO_RUNNER);
        d.peer_idle = add_peer_idle();
        {
            IrqLock lock;
            sched::reschedule(nullptr, lock);
        }
        seat_running_on(d.peer_idle, CORE_PEER);
        settle();
        return d;
    }

    // A thread parked on nothing it can be woken from except by the arm.
    Thread* parked(int slot, uint8_t prio, Thread* on)
    {
        Thread* const t = seat_pool(slot, prio);
        park_join(t, on);
        settle();
        return t;
    }

    struct Kept
    {
        Thread* runner; // RUNNING on CORE_ME at PRIO_RUNNER
        Thread* hog;    // RUNNING on CORE_PEER at PRIO_HOG, above everything CORE_ME holds
        Thread* t;      // READY on CORE_ME: declined by both cores when it was placed
    };

    // Both cores at or above `t`, so it stays with the core that readied it. The hog is seated
    // after this core's pass and before the peer starts, or one of them would run it here.
    Kept kept(uint8_t t_prio)
    {
        Kept h{};
        h.runner = seat_pool(SLOT_RUNNER, PRIO_RUNNER);
        (void)add_peer_idle();
        {
            IrqLock lock;
            sched::reschedule(nullptr, lock);
        }
        h.hog = seat_pool(SLOT_HOG, PRIO_HOG);
        seat_running_on(h.hog, CORE_PEER);
        h.t = seat_pool(SLOT_T, t_prio);
        settle();
        return h;
    }

    // The peer's hog parks and the peer's own pass seats its idle, which is the drop.
    void hog_parks(Kept const& h)
    {
        uint32_t const was = g_core;
        g_core = CORE_PEER;
        {
            IrqLock lock;
            park_join(h.hog, h.runner);
        }
        wake_next_park(leave_parked);
        g_core = was;
        pass_as(CORE_PEER);
    }
}

class Placement : public kickos::testfix::KSeam
{
};

// A wide mask is the caller asking for spread, so an equal-priority wake does not wait for its
// waker to park while a core in that mask idles.
TEST_F(Placement, a_declined_equal_priority_wake_moves_to_an_idle_core)
{
    Duo d = duo();
    Thread* const b = parked(SLOT_T, PRIO_RUNNER, d.runner);

    wake_as(CORE_ME, b);

    ASSERT_EQ(kernel().current(CORE_ME), d.runner)
        << "fixture: the running thread is ahead of an equal one, so this core declines the wake";
    EXPECT_EQ(b->queue_core, CORE_PEER)
        << "an equal-priority wake with a wide mask waits for its waker to park while a core it "
           "may run on idles";
    EXPECT_NE(owed_at(CORE_PEER), 0) << "the thread was moved to a core nobody told to look";

    dispatch_as(CORE_PEER);

    EXPECT_EQ(kernel().current(CORE_PEER), b) << "the idle core's dispatch did not take it";
}

// The same-core handoff: two threads pinned to one core. The wake stays and asks nobody,
// whatever idles beside it.
TEST_F(Placement, an_equal_priority_wake_between_threads_pinned_to_one_core_stays_and_asks_nobody)
{
    Duo d = duo();
    d.runner->affinity = 1u << CORE_ME;
    Thread* const b = parked(SLOT_T, PRIO_RUNNER, d.runner);
    b->affinity = 1u << CORE_ME;

    wake_as(CORE_ME, b);

    ASSERT_EQ(kernel().current(CORE_ME), d.runner)
        << "fixture: the running thread is ahead of an equal one, so this core declines the wake";
    EXPECT_EQ(b->queue_core, CORE_ME) << "a thread pinned to this core was placed elsewhere";
    EXPECT_EQ(owed_at(CORE_PEER), 0)
        << "a peer the pinned thread may not run on was asked to look for it";
}

TEST_F(Placement, a_wake_declined_by_a_strictly_higher_current_is_pushed_to_an_idle_core)
{
    Duo d = duo();
    Thread* const b = parked(SLOT_T, PRIO_UNDER, d.runner);

    wake_as(CORE_ME, b);

    ASSERT_EQ(kernel().current(CORE_ME), d.runner)
        << "fixture: the running thread outranks the woken one";
    EXPECT_EQ(b->queue_core, CORE_PEER)
        << "the woken thread waits behind a higher priority while an idle core in its mask "
           "runs nothing, and under FIFO nothing later is owed that would move it";
    EXPECT_NE(owed_at(CORE_PEER), 0)
        << "the thread was moved to a core nobody told to look, so it waits there instead";

    dispatch_as(CORE_PEER);

    EXPECT_EQ(kernel().current(CORE_PEER), b) << "the idle core's dispatch did not take it";
}

// The selftest's hang, on the host: a wake whose waker is exiting has no pass to decline it in,
// and the exit's own pass then seats something else over it.
TEST_F(Placement, a_wake_from_an_exiting_thread_is_placed_by_the_pass_it_cannot_take)
{
    constexpr uint8_t PRIO_EXITING = 20;
    constexpr uint8_t PRIO_SPINNER = 14;
    constexpr uint8_t PRIO_JOINER = 10;
    Thread* const exiting = seat_pool(SLOT_RUNNER, PRIO_EXITING);
    Thread* const spinner = seat_pool(SLOT_HOG, PRIO_SPINNER);
    Thread* const joiner = seat_pool(SLOT_T, PRIO_JOINER);
    Thread* const peer_idle = add_peer_idle();
    {
        IrqLock lock;
        sched::reschedule(nullptr, lock);
    }
    ASSERT_EQ(kernel().current(CORE_ME), exiting) << "fixture: the exiting thread runs here";
    park_join(joiner, exiting);
    spinner->affinity = 1u << CORE_ME;
    seat_running_on(peer_idle, CORE_PEER);
    settle();

    run_exit(0);

    ASSERT_EQ(kernel().current(CORE_ME), spinner)
        << "fixture: the exit's own pass seats the thread above the joiner";
    ASSERT_NE(joiner->state, ThreadState::BLOCKED) << "fixture: the exit woke its joiner";
    EXPECT_EQ(joiner->queue_core, CORE_PEER)
        << "the joiner waits behind the spinner on the exiting thread's core while the peer "
           "idles, and nothing later is owed that would move it";
    EXPECT_NE(owed_at(CORE_PEER), 0) << "the joiner was moved to a core nobody told to look";

    dispatch_as(CORE_PEER);

    EXPECT_EQ(kernel().current(CORE_PEER), joiner) << "the idle core's dispatch did not take it";
}

// Threads readied while this core runs below them all expect its next pass, and that pass takes
// one. The rest are declined by it without being named to it, as the woken thread is.
TEST_F(Placement, threads_readied_ahead_of_one_pass_are_placed_by_the_pass_that_takes_another)
{
    constexpr uint8_t PRIO_SPAWNER = 2;
    Thread* const spawner = seat_pool(SLOT_RUNNER, PRIO_SPAWNER);
    Thread* const peer_idle = add_peer_idle();
    {
        IrqLock lock;
        sched::reschedule(nullptr, lock);
    }
    seat_running_on(peer_idle, CORE_PEER);
    settle();
    Thread* const low = seat_pool(SLOT_T, PRIO_LOW);
    Thread* const under = seat_pool(SLOT_U, PRIO_UNDER);
    Thread* const top = seat_pool(SLOT_HOG, PRIO_RUNNER);
    ASSERT_EQ(under->queue_core, CORE_ME) << "fixture: this core was below each as it arrived";
    ASSERT_EQ(owed_at(CORE_PEER), 0) << "fixture: arriving asked nobody";
    {
        IrqLock lock;
        park_join(spawner, top);
    }
    wake_next_park(leave_parked);
    settle();

    pass_as(CORE_ME);

    ASSERT_EQ(kernel().current(CORE_ME), top) << "fixture: the pass takes the highest";
    EXPECT_EQ(under->queue_core, CORE_PEER)
        << "a thread that expected this pass waits behind the one it took while the peer "
           "idles, and no later event is owed that would move it";
    EXPECT_NE(owed_at(CORE_PEER), 0) << "the thread was moved to a core nobody told to look";
    EXPECT_EQ(low->queue_core, CORE_ME)
        << "the second declined thread followed the first onto a core that now runs above it";

    dispatch_as(CORE_PEER);

    EXPECT_EQ(kernel().current(CORE_PEER), under) << "the idle core's dispatch did not take it";
}

// A core's level is what its next pass seats, READY threads included, so the first thread a
// pass places on an idle core raises that core for the second.
TEST_F(Placement, two_threads_declined_in_one_pass_do_not_pile_onto_one_idle_core)
{
    Duo d = duo();
    Thread* const under = parked(SLOT_T, PRIO_UNDER, d.runner);
    Thread* const low = parked(SLOT_U, PRIO_LOW, d.runner);

    {
        IrqLock lock;
        ASSERT_TRUE(sched::wake_no_resched(under, lock));
        ASSERT_TRUE(sched::wake_no_resched(low, lock));
        sched::place_ready(under, lock);
        sched::place_ready(low, lock);
    }

    ASSERT_EQ(under->queue_core, CORE_PEER) << "fixture: the first goes to the idle core";
    EXPECT_EQ(low->queue_core, CORE_ME)
        << "the second thread was moved to a core that will run the first ahead of it, which "
           "the placement read as idle from its running thread alone";
}

// The drop: a thread both cores declined stays with the core that readied it, and the core
// that later falls below it is not its holder, so nothing on the holder's side notices.
TEST_F(Placement, a_core_that_falls_below_a_peers_ready_thread_asks_that_peer_to_push_it)
{
    Kept h = kept(PRIO_UNDER);
    ASSERT_EQ(h.t->queue_core, CORE_ME) << "fixture: both cores were at or above the thread";
    ASSERT_EQ(owed_at(CORE_PEER), 0) << "fixture: placing it asked nobody";

    hog_parks(h);

    ASSERT_EQ(kernel().current(CORE_PEER), kernel().idle(CORE_PEER))
        << "fixture: the peer fell to its idle";
    EXPECT_NE(owed_at(CORE_ME), 0)
        << "the peer fell below a thread waiting behind a higher priority here and asked this "
           "core nothing, so the thread waits for as long as FIFO keeps the runner on the CPU";
    EXPECT_TRUE(drop_asked(CORE_PEER, CORE_ME))
        << "the ask carried no request naming the core that fell";

    drain(CORE_PEER);
    dispatch_as(CORE_ME);

    ASSERT_EQ(kernel().current(CORE_ME), h.runner) << "fixture: this core keeps its runner";
    EXPECT_EQ(h.t->queue_core, CORE_PEER)
        << "the holder took the request and pushed nothing, so the drop was asked for and lost";
    EXPECT_NE(owed_at(CORE_PEER), 0) << "the thread was pushed to a core nobody told to look";

    dispatch_as(CORE_PEER);

    EXPECT_EQ(kernel().current(CORE_PEER), h.t) << "the pushed thread was not the peer's pick";
}

// The asker reads a holder's level and never its structure, so a holder running above it is
// asked whatever it holds; the holder re-reads the asker over its own structure and moves only a
// thread the asker may run.
TEST_F(Placement, a_drop_ask_to_a_holder_with_nothing_to_push_moves_nothing)
{
    Kept h = kept(PRIO_UNDER);
    h.t->affinity = 1u << CORE_ME;

    hog_parks(h);

    ASSERT_EQ(kernel().current(CORE_PEER), kernel().idle(CORE_PEER))
        << "fixture: the peer fell to its idle";

    drain(CORE_PEER);
    dispatch_as(CORE_ME);

    EXPECT_EQ(h.t->queue_core, CORE_ME)
        << "the holder pushed a thread whose mask does not name the core that fell";
    EXPECT_FALSE(drop_asked(CORE_PEER, CORE_ME)) << "the holder's dispatch left the request standing";
    EXPECT_EQ(owed_at(CORE_PEER), 0) << "the core that fell was asked to take a thread it may not run";
}

// Strictly above: a core falling to a thread's priority would run it only behind what it
// already runs, which is the equal wait the thread is allowed on its own core.
TEST_F(Placement, a_drop_to_a_threads_own_priority_is_not_a_drop_for_that_thread)
{
    Kept h = kept(PRIO_UNDER);
    {
        IrqLock lock;
        sched::set_prio(h.hog, PRIO_UNDER, lock);
    }
    drain(CORE_ME);

    dispatch_as(CORE_PEER);

    ASSERT_EQ(kernel().current(CORE_PEER), h.hog) << "fixture: the peer keeps its lowered hog";

    settle();
    pass_as(CORE_ME);

    EXPECT_EQ(h.t->queue_core, CORE_ME)
        << "a core that fell only to the thread's own priority was handed it, so the thread "
           "traded an equal wait here for an equal wait there at the cost of a push";
    EXPECT_EQ(owed_at(CORE_PEER), 0) << "the core that fell was asked to take the thread";
}

TEST_F(Placement, a_thread_waiting_behind_an_equal_on_its_own_core_is_pushed_to_a_dropping_core)
{
    Kept h = kept(PRIO_RUNNER);

    hog_parks(h);

    ASSERT_EQ(kernel().current(CORE_PEER), kernel().idle(CORE_PEER))
        << "fixture: the peer fell to its idle";
    EXPECT_NE(owed_at(CORE_ME), 0)
        << "the peer fell below a thread waiting behind an equal here and asked this core "
           "nothing, so the thread waits for the runner to park while the peer idles";

    drain(CORE_PEER);
    dispatch_as(CORE_ME);

    EXPECT_EQ(h.t->queue_core, CORE_PEER) << "the holder did not push what the fallen core asked";
}

// A lowering of a running thread moves no list a peer's placement would see until that core's
// own pass seats it, so the lowering asks that pass for it and leaves the seat's record high.
TEST_F(Placement, lowering_a_peers_running_thread_asks_that_peer_for_the_pass_that_sees_the_drop)
{
    Kept h = kept(PRIO_UNDER);

    {
        IrqLock lock;
        sched::set_prio(h.hog, PRIO_PEER_LOW, lock);
    }

    EXPECT_NE(owed_at(CORE_PEER), 0)
        << "the peer's running thread fell below a thread this core holds and the peer was "
           "not asked for the pass that would see it";

    drain(CORE_ME);
    dispatch_as(CORE_PEER);

    ASSERT_EQ(kernel().current(CORE_PEER), h.hog) << "fixture: the peer keeps its hog";
    EXPECT_NE(owed_at(CORE_ME), 0)
        << "the peer's pass seated the lowered thread and saw no drop, its record of what it "
           "seated having followed the lowering down";
}

// A core that has not started has no scheduler to take a doorbell with, so nothing is placed
// there; and its start is itself a fall from nothing, so what waits for it is asked for then.
TEST_F(Placement, a_core_is_placed_on_only_once_started_and_asks_for_what_waits_when_it_starts)
{
    Thread* const runner = seat_pool(SLOT_RUNNER, PRIO_RUNNER);
    (void)add_peer_idle();
    {
        IrqLock lock;
        sched::reschedule(nullptr, lock);
    }
    ASSERT_EQ(kernel().current(CORE_ME), runner) << "fixture: the runner runs here";
    ASSERT_EQ(kernel().current(CORE_PEER), nullptr) << "fixture: the peer has not started";

    Thread* const t = seat_pool(SLOT_T, PRIO_UNDER);

    EXPECT_EQ(t->queue_core, CORE_ME)
        << "a thread was placed on a core that cannot yet take the doorbell asking it to look";
    EXPECT_EQ(owed_at(CORE_PEER), 0) << "a core that has not started was asked for a pass";

    settle();
    g_core = CORE_PEER;
    sched::start();
    g_core = CORE_ME;

    ASSERT_EQ(kernel().current(CORE_PEER), kernel().idle(CORE_PEER))
        << "fixture: the peer started on its idle";
    EXPECT_NE(owed_at(CORE_ME), 0)
        << "the peer started below a thread waiting behind a higher priority here and asked "
           "for nothing, so the thread strands on a core that never looks again";

    dispatch_as(CORE_ME);

    EXPECT_EQ(t->queue_core, CORE_PEER) << "the holder did not push what the started core asked";

    dispatch_as(CORE_PEER);

    EXPECT_EQ(kernel().current(CORE_PEER), t) << "the started core's dispatch did not take it";
}

// The request is a hint and the holder's dispatch re-reads it: a core whose level rose again before
// the holder looked is no longer below the thread and gets nothing.
TEST_F(Placement, a_push_is_not_made_once_the_core_that_asked_no_longer_sits_below)
{
    Kept h = kept(PRIO_UNDER);
    h.hog->affinity = 1u << CORE_PEER;
    hog_parks(h);
    ASSERT_TRUE(drop_asked(CORE_PEER, CORE_ME)) << "fixture: the peer's fall stands as a request";

    wake_as(CORE_PEER, h.hog);
    ASSERT_EQ(kernel().current(CORE_PEER), h.hog) << "fixture: the peer rose again";
    drain(CORE_PEER);

    dispatch_as(CORE_ME);

    EXPECT_EQ(h.t->queue_core, CORE_ME)
        << "the holder pushed on a stale request, onto a core now running above the thread";
    EXPECT_EQ(owed_at(CORE_PEER), 0) << "a core above the thread was asked to take it";
    EXPECT_FALSE(drop_asked(CORE_PEER, CORE_ME)) << "the holder's dispatch left the request standing";
}

namespace
{
    // The FIFO decline walk, watched: once it has answered `g_after`, the thread `g_passed`
    // before it is widened, which only a walk revisiting what it already passed can see. A null
    // `g_passed` watches nothing.
    Thread* g_passed = nullptr;
    Thread const* g_after = nullptr;
    bool g_after_answered = false;
    uint32_t g_passed_answers = 0;
}

// sched.cc reaches policy_declined through the --wrap this suite's target links with.
extern "C" Thread* __real__ZN6kickos15policy_declinedENS_10KernelCoreEiPNS_9SchedWalkE(
    KernelCore core, int above, SchedWalk* walk);

extern "C" Thread* __wrap__ZN6kickos15policy_declinedENS_10KernelCoreEiPNS_9SchedWalkE(
    KernelCore core, int above, SchedWalk* walk)
{
    if (g_passed != nullptr and g_after_answered)
    {
        g_passed->affinity = KICKOS_CORE_SET_ALL;
    }
    Thread* const t =
        __real__ZN6kickos15policy_declinedENS_10KernelCoreEiPNS_9SchedWalkE(core, above, walk);
    if (g_passed == nullptr)
    {
        return t;
    }
    if (t == g_after)
    {
        g_after_answered = true;
    }
    if (t == g_passed)
    {
        g_passed_answers++;
    }
    return t;
}

// Each READY thread in the band is visited once per pass. A walk that restarts from the top of
// the band after each thread it moves re-reads every thread ahead of it, which is quadratic.
TEST_F(Placement, a_decline_pass_does_not_revisit_a_thread_it_already_passed)
{
    constexpr uint8_t PRIO_SPAWNER = 2;
    Thread* const spawner = seat_pool(SLOT_RUNNER, PRIO_SPAWNER);
    Thread* const peer_idle = add_peer_idle();
    {
        IrqLock lock;
        sched::reschedule(nullptr, lock);
    }
    Thread* const pinned = seat_pool(SLOT_T, PRIO_UNDER);
    pinned->affinity = 1u << CORE_ME;
    Thread* const wide = seat_pool(SLOT_U, PRIO_UNDER);
    Thread* const top = seat_pool(SLOT_HOG, PRIO_RUNNER);
    ASSERT_EQ(wide->queue_core, CORE_ME) << "fixture: the peer had not started as each arrived";
    seat_running_on(peer_idle, CORE_PEER);
    {
        IrqLock lock;
        park_join(spawner, top);
    }
    wake_next_park(leave_parked);
    settle();
    g_after = wide;
    g_after_answered = false;
    g_passed_answers = 0;
    g_passed = pinned;

    pass_as(CORE_ME);
    g_passed = nullptr;

    ASSERT_EQ(kernel().current(CORE_ME), top) << "fixture: the pass takes the highest";
    ASSERT_TRUE(g_after_answered) << "fixture: the walk never reached the wide thread";
    EXPECT_EQ(wide->queue_core, CORE_PEER) << "the wide thread waits behind `top` while the peer idles";
    EXPECT_EQ(g_passed_answers, 0u)
        << "the walk returned to a thread it had passed before the one it moved";
}

// A core's level is published at every change of its bitmap, so a span that readies a thread
// there and takes no pass has already moved what the next placer reads.
TEST_F(Placement, a_level_changed_in_a_span_with_no_pass_is_seen_by_the_next_placer)
{
    Duo d = duo();
    Thread* const x = parked(SLOT_HOG, PRIO_HOG, d.runner);
    x->affinity = 1u << CORE_PEER;
    Thread* const y = parked(SLOT_T, PRIO_UNDER, d.runner);
    uint32_t const was = g_core;
    g_core = CORE_PEER;
    {
        IrqLock lock;
        EXPECT_TRUE(sched::wake_no_resched(x, lock)) << "fixture: the thread was parked";
    }
    g_core = was;
    ASSERT_TRUE(x->state == ThreadState::READY and x->queue_core == CORE_PEER)
        << "fixture: the peer readied a thread on itself and took no pass";

    wake_as(CORE_ME, y);

    EXPECT_EQ(y->queue_core, CORE_ME)
        << "the placer read the peer as idle: its level had risen in a span with no pass, and "
           "a cell published only at a pass end still said idle";
}

namespace
{
    int cell_level(uint32_t core)
    {
        return static_cast<int>(kernel().sched_out[core].level.load()) - 1;
    }

    int bitmap_top(uint32_t core)
    {
        uint32_t const bm = kernel().ready_bitmap[core];
        if (bm == 0)
        {
            return -1;
        }
        return 31 - __builtin_clz(bm);
    }

    // Straight through the policy, so no placement moves the thread off the core under test.
    void link_on_me(Thread* t)
    {
        IrqLock lock;
        t->queue_core = static_cast<uint8_t>(CORE_ME);
        t->rq_prio = t->prio;
        t->state.to<ThreadState::READY>();
        policy_on_ready(t);
    }

    void unlink_from_me(Thread* t)
    {
        IrqLock lock;
        policy_on_remove(t);
        testfix::seat_blocked(t);
    }

    Thread* bare(int slot, uint8_t prio)
    {
        Thread* const t = new (&g_fx.t[slot]) Thread{};
        t->base_prio = prio;
        t->prio = prio;
        t->affinity = 1u << CORE_ME;
        t->id = static_cast<uint16_t>(slot + 1);
        return t;
    }
}

// The cell is stored only where an edit moves the top, so every edit that moves it, and none
// that does not, must leave it naming the top.
TEST_F(Placement, a_started_cores_level_follows_the_top_of_its_bitmap_through_every_edit)
{
    (void)duo();
    ASSERT_EQ(cell_level(CORE_ME), bitmap_top(CORE_ME)) << "fixture: started with the runner seated";
    Thread* const lo = bare(SLOT_T, PRIO_LOW);
    Thread* const eq = bare(SLOT_U, PRIO_RUNNER);
    Thread* const hi = bare(SLOT_HOG, PRIO_HOG);
    struct Step
    {
        Thread* t;
        bool link;
        char const* what;
    };
    Step const steps[] = {
        {lo, true, "a link below the top"},        {hi, true, "a link above the top"},
        {eq, true, "a link into a non-empty list"}, {lo, false, "an unlink below the top"},
        {hi, false, "an unlink of the top"},        {eq, false, "an unlink leaving its list"},
        {hi, true, "a link above the top again"},   {lo, true, "a link below it again"},
        {hi, false, "an unlink of the top again"},  {lo, false, "the last unlink below"},
    };
    for (Step const& st : steps)
    {
        if (st.link)
        {
            link_on_me(st.t);
        }
        else
        {
            unlink_from_me(st.t);
        }
        EXPECT_EQ(cell_level(CORE_ME), bitmap_top(CORE_ME))
            << "after " << st.what << ", peers read a level the bitmap no longer has";
    }
}

// A peer places only on a started core, and the start is the only moment a cell leaves zero.
TEST_F(Placement, a_core_publishes_its_level_at_its_start_and_not_before)
{
    Thread* const runner = seat_pool(SLOT_RUNNER, PRIO_RUNNER);
    (void)add_peer_idle();
    {
        IrqLock lock;
        sched::reschedule(nullptr, lock);
    }
    ASSERT_EQ(kernel().current(CORE_ME), runner) << "fixture: the runner runs here";
    EXPECT_EQ(kernel().sched_out[CORE_PEER].level.load(), 0u)
        << "a core read as started before it seated anything";
    settle();
    g_core = CORE_PEER;
    sched::start();
    g_core = CORE_ME;
    ASSERT_EQ(kernel().current(CORE_PEER), kernel().idle(CORE_PEER))
        << "fixture: the peer started on its idle";
    EXPECT_EQ(cell_level(CORE_PEER), static_cast<int>(KICKOS_PRIO_IDLE))
        << "a started core still reads as not started, so no peer ever places on it";
}

namespace
{
    // What a pass on CORE_ME decides about a wake it declines, with the peer's ready structure,
    // bitmap, seat and record either intact or poisoned. The peer runs `hog_prio`.
    uint32_t declined_wake_goes_to(uint8_t hog_prio, bool poison)
    {
        Kept h = kept(PRIO_UNDER);
        uint32_t const was = g_core;
        g_core = CORE_PEER;
        {
            IrqLock lock;
            sched::set_prio(h.hog, hog_prio, lock);
        }
        g_core = was;
        Thread* const y = parked(SLOT_U, PRIO_UNDER, h.runner);
        if (poison)
        {
            Kernel& k = kernel();
            for (uint32_t p = 0; p < KICKOS_NUM_PRIO; p++)
            {
                k.ready[CORE_PEER][p].head = reinterpret_cast<ListNode*>(0x1);
                k.ready[CORE_PEER][p].tail = reinterpret_cast<ListNode*>(0x1);
            }
            k.ready_bitmap[CORE_PEER] = 0;
            k.current(CORE_PEER) = nullptr;
            k.seated_prio[CORE_PEER] = 0;
        }
        wake_as(CORE_ME, y);
        uint32_t const where = y->queue_core;
        // The poisoned structure is never walked again: the next arm resets the whole instance.
        return where;
    }
}

// The placer reads a peer's level cell and what is on its way there, never the peer's lists,
// bitmap, running thread or seated record: poisoning all four moves no decision.
// A peer's cell is compared before anything on its way there is read, and the comparison must
// not shade the boundary: one level below takes the thread, its own level does not.
TEST_F(Placement, a_declined_wake_takes_a_peer_one_level_below_and_not_one_at_its_own)
{
    static_assert(PRIO_LOW + 1 == PRIO_UNDER, "the arm needs a peer exactly one level below");
    uint32_t const one_below = declined_wake_goes_to(PRIO_LOW, false);
    reset();
    uint32_t const level_with = declined_wake_goes_to(PRIO_UNDER, false);

    EXPECT_EQ(one_below, CORE_PEER) << "a peer one level below the wake was passed over";
    EXPECT_EQ(level_with, CORE_ME) << "a peer level with the wake was taken as below it";
}

TEST_F(Placement, no_pass_reads_a_peers_ready_structure)
{
    uint32_t const above = declined_wake_goes_to(PRIO_HOG, false);
    reset();
    uint32_t const above_poisoned = declined_wake_goes_to(PRIO_HOG, true);
    reset();
    uint32_t const below = declined_wake_goes_to(PRIO_PEER_LOW, false);
    reset();
    uint32_t const below_poisoned = declined_wake_goes_to(PRIO_PEER_LOW, true);

    ASSERT_EQ(above, CORE_ME) << "fixture: a peer above the wake keeps it off";
    ASSERT_EQ(below, CORE_PEER) << "fixture: a peer below the wake takes it";
    EXPECT_EQ(above_poisoned, above) << "a placement read the peer's bitmap";
    EXPECT_EQ(below_poisoned, below) << "a placement read the peer's running thread";
}

// A placer counts a thread on its way to a core, or raised there by a peer, at its priority. Where
// that priority goes before the core seats it, the core falls for whoever declined it meanwhile,
// and no pass of its own has seen it higher.
namespace
{
    constexpr uint8_t PRIO_ABOVE = 13;   // this core's runner
    constexpr uint8_t PRIO_WAITER = 12;  // declined by both cores
    constexpr uint8_t PRIO_BELOW = 10;   // what the peer runs
    constexpr uint8_t PRIO_COUNTED = 15; // what the peer is counted at

    struct Counted
    {
        Thread* runner; // RUNNING on CORE_ME, pinned
        Thread* low;    // RUNNING on CORE_PEER at PRIO_BELOW, pinned
        Thread* extra;  // parked, pinned to CORE_PEER
        Thread* waiter; // parked, for either core
    };

    Counted counted(uint8_t extra_prio)
    {
        Counted c{};
        c.runner = seat_pool(SLOT_RUNNER, PRIO_ABOVE);
        c.runner->affinity = 1u << CORE_ME;
        (void)add_peer_idle();
        {
            IrqLock lock;
            sched::reschedule(nullptr, lock);
        }
        c.low = seat_pool(SLOT_HOG, PRIO_BELOW);
        c.low->affinity = 1u << CORE_PEER;
        seat_running_on(c.low, CORE_PEER);
        c.extra = parked(SLOT_U, extra_prio, c.runner);
        c.extra->affinity = 1u << CORE_PEER;
        c.waiter = parked(SLOT_T, PRIO_WAITER, c.runner);
        pass_as(CORE_PEER);
        settle();
        return c;
    }

    void set_prio_as(uint32_t core, Thread* t, uint8_t p)
    {
        uint32_t const was = g_core;
        g_core = core;
        {
            IrqLock lock;
            sched::set_prio(t, p, lock);
        }
        g_core = was;
    }

    uint32_t asks_of_this_core()
    {
        return kernel().sched_out[CORE_PEER].drop_asked[CORE_ME].load();
    }

    void wake_declined(Counted const& c)
    {
        wake_as(CORE_ME, c.waiter);
        ASSERT_EQ(c.waiter->queue_core, CORE_ME) << "fixture: both cores declined the waiter";
        ASSERT_EQ(kernel().current(CORE_ME), c.runner) << "fixture: this core runs its runner";
    }

    // The peer's dispatch, then this core's, then the peer's: the ask, the push, the switch.
    void expect_waiter_taken(Counted const& c, uint32_t asked)
    {
        dispatch_as(CORE_PEER);
        EXPECT_EQ(asks_of_this_core(), asked + 1u) << "the peer fell and did not ask once";
        dispatch_as(CORE_ME);
        dispatch_as(CORE_PEER);
        EXPECT_EQ(kernel().current(CORE_PEER), c.waiter)
            << "a ready thread waits behind a higher one while the peer runs below it";
    }
}

TEST_F(Placement, a_boost_the_peer_ends_before_applying_it_is_a_fall)
{
    Counted const c = counted(PRIO_LOW);
    set_prio_as(CORE_ME, c.low, PRIO_COUNTED);
    ASSERT_NO_FATAL_FAILURE(wake_declined(c));
    uint32_t const asked = asks_of_this_core();
    set_prio_as(CORE_PEER, c.low, PRIO_BELOW);
    expect_waiter_taken(c, asked);
}

// The boost rides a request already on its way, which was staged for a lower priority.
TEST_F(Placement, a_boost_carried_by_a_request_already_on_its_way_and_undone_is_a_fall)
{
    Counted const c = counted(PRIO_LOW);
    set_prio_as(CORE_ME, c.low, PRIO_BELOW - 1u);
    ASSERT_EQ(c.low->reseat_owed, 1u) << "fixture: a request is on its way";
    uint32_t const staged = kernel().sched_out[CORE_ME].staged[CORE_PEER];
    set_prio_as(CORE_ME, c.low, PRIO_COUNTED);
    ASSERT_EQ(kernel().sched_out[CORE_ME].staged[CORE_PEER], staged)
        << "fixture: the boost sent no request of its own";
    ASSERT_NO_FATAL_FAILURE(wake_declined(c));
    uint32_t const asked = asks_of_this_core();
    set_prio_as(CORE_PEER, c.low, PRIO_BELOW);
    expect_waiter_taken(c, asked);
}

TEST_F(Placement, a_boost_ended_from_this_core_before_the_peer_applies_it_is_a_fall)
{
    Counted const c = counted(PRIO_LOW);
    set_prio_as(CORE_ME, c.low, PRIO_COUNTED);
    ASSERT_NO_FATAL_FAILURE(wake_declined(c));
    uint32_t const asked = asks_of_this_core();
    set_prio_as(CORE_ME, c.low, PRIO_BELOW);
    expect_waiter_taken(c, asked);
}

TEST_F(Placement, a_thread_parking_ahead_of_its_boost_is_a_fall_though_an_equal_follows_it)
{
    Counted const c = counted(PRIO_BELOW);
    wake_as(CORE_ME, c.extra);
    dispatch_as(CORE_PEER);
    ASSERT_EQ(kernel().current(CORE_PEER), c.low) << "fixture: an equal waits on the peer";
    settle();
    set_prio_as(CORE_ME, c.low, PRIO_COUNTED);
    ASSERT_NO_FATAL_FAILURE(wake_declined(c));
    uint32_t const asked = asks_of_this_core();
    uint32_t const was = g_core;
    g_core = CORE_PEER;
    {
        IrqLock lock;
        park_join(c.low, c.runner);
    }
    wake_next_park(leave_parked);
    g_core = was;
    expect_waiter_taken(c, asked);
}

TEST_F(Placement, a_thread_lowered_on_its_way_to_the_peer_is_a_fall)
{
    Counted const c = counted(PRIO_COUNTED);
    wake_as(CORE_ME, c.extra);
    ASSERT_EQ(c.extra->state, ThreadState::HANDED) << "fixture: the thread is on its way";
    ASSERT_NO_FATAL_FAILURE(wake_declined(c));
    uint32_t const asked = asks_of_this_core();
    set_prio_as(CORE_ME, c.extra, PRIO_LOW);
    expect_waiter_taken(c, asked);
}

TEST_F(Placement, a_thread_masked_off_the_peer_on_its_way_there_is_a_fall)
{
    Counted const c = counted(PRIO_COUNTED);
    wake_as(CORE_ME, c.extra);
    ASSERT_EQ(c.extra->state, ThreadState::HANDED) << "fixture: the thread is on its way";
    ASSERT_NO_FATAL_FAILURE(wake_declined(c));
    uint32_t const asked = asks_of_this_core();
    sched::set_affinity(c.extra, 1u << CORE_ME);
    expect_waiter_taken(c, asked);
}

TEST_F(Placement, a_ready_thread_raised_and_lowered_between_two_passes_is_a_fall)
{
    Counted const c = counted(PRIO_LOW);
    wake_as(CORE_ME, c.extra);
    dispatch_as(CORE_PEER);
    settle();
    set_prio_as(CORE_PEER, c.extra, PRIO_COUNTED);
    ASSERT_NO_FATAL_FAILURE(wake_declined(c));
    uint32_t const asked = asks_of_this_core();
    set_prio_as(CORE_PEER, c.extra, PRIO_LOW);
    expect_waiter_taken(c, asked);
}

// The usual course: the boost is applied, then ends. One fall, one ask, and none while it lasts.
TEST_F(Placement, a_boost_applied_and_ended_asks_once)
{
    Counted const c = counted(PRIO_LOW);
    uint32_t const asked = asks_of_this_core();
    set_prio_as(CORE_ME, c.low, PRIO_COUNTED);
    dispatch_as(CORE_PEER);
    ASSERT_NO_FATAL_FAILURE(wake_declined(c));
    pass_as(CORE_PEER);
    EXPECT_EQ(asks_of_this_core(), asked) << "a core that fell nowhere asked for a waiter";
    set_prio_as(CORE_PEER, c.low, PRIO_BELOW);
    pass_as(CORE_PEER);
    EXPECT_EQ(asks_of_this_core(), asked + 1u);
    pass_as(CORE_PEER);
    dispatch_as(CORE_PEER);
    EXPECT_EQ(asks_of_this_core(), asked + 1u) << "one fall was asked for twice";
}

// A pass ahead of the dispatch that applies the boost has not fallen: the boost still counts.
TEST_F(Placement, a_pass_while_a_boost_is_on_its_way_asks_nobody)
{
    Counted const c = counted(PRIO_LOW);
    uint32_t const asked = asks_of_this_core();
    set_prio_as(CORE_ME, c.low, PRIO_COUNTED);
    pass_as(CORE_PEER);
    EXPECT_EQ(asks_of_this_core(), asked) << "a core on its way up asked for a waiter";
}
