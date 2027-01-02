// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What a round-robin slice is charged and who runs when it ends. A preempted thread comes back to
// the rest of its slice, never to a fresh one: a fresh one at every resume would let a thread
// preempted at every turn keep the core from its equal-priority peer for good.

#include <kickos/config/board.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/sched.h>
#include <kickos/sync.h>
#include <kickos/thread.h>
#include <kickos/time.h>

#include <kickos/sys/abi.h>

#include "kseam_test.h"

using namespace kickos;
using namespace kickos::testfix;

namespace
{
    constexpr uint8_t PRIO_PAIR = 8;
    constexpr uint8_t PRIO_HIGH = PRIO_PAIR + 4;
    constexpr uint32_t QUANTUM_NS = 1000000u;
    constexpr uint64_t MIN_NS = KICKOS_TIMER_MIN_DELTA_NS;
    constexpr uint64_t START_NS = 1000000u;

    uint32_t g_word = 0;

    Thread* rr(int slot, uint32_t quantum = QUANTUM_NS)
    {
        Thread* const t = spawn(slot, PRIO_PAIR);
        t->policy = Policy::RR;
        t->quantum_ns = quantum;
        return t;
    }

    Thread* running()
    {
        return kernel().current(kickos_kernel_core());
    }

    uint64_t slice_end()
    {
        return kernel().slice_end_ns[kickos_kernel_core()];
    }

    void resched()
    {
        IrqLock lock;
        sched::reschedule(nullptr, lock);
    }

    void tick()
    {
        IrqLock lock;
        sched::tick_rr(g_now_ns, lock);
    }

    void set_prio(Thread* t, uint8_t prio)
    {
        IrqLock lock;
        sched::set_prio(t, prio, lock);
        sched::reschedule(nullptr, lock);
    }

    void stays_parked(Thread*)
    {
    }

    void park(Thread* t)
    {
        wake_next_park(stays_parked);
        IrqLock lock;
        park_queueless(park_cancel_pending(t))(t, WAIT_SLEEP, nullptr, lock);
        sched::reschedule(nullptr, lock);
    }

    // `high`, above the pair, takes the core now and leaves it `for_ns` later.
    void preempt(Thread* high, uint64_t for_ns)
    {
        {
            IrqLock lock;
            sched::wake(high, lock);
        }
        ASSERT_EQ(running(), high);
        g_now_ns += for_ns;
        park(high);
    }

    // A thread above the pair, parked.
    Thread* preempter(int slot)
    {
        Thread* const t = spawn(slot, PRIO_HIGH);
        resched();
        park(t);
        return t;
    }

    // Half of the slice of `t`, which runs, is spent and its rest resumed.
    void resume_on_a_rest(Thread* t, Thread* high)
    {
        uint64_t const rest = slice_end() - g_now_ns - QUANTUM_NS / 2u;
        g_now_ns += QUANTUM_NS / 2u;
        preempt(high, QUANTUM_NS);
        ASSERT_EQ(running(), t);
        ASSERT_EQ(slice_end(), g_now_ns + rest);
    }
}

class RrSlice : public kickos::testfix::KSeam
{
protected:
    void SetUp() override
    {
        kickos::testfix::KSeam::SetUp();
        g_now_ns = START_NS;
    }
};

TEST_F(RrSlice, a_first_run_gets_a_whole_quantum)
{
    Thread* const a = rr(0);
    resched();
    ASSERT_EQ(running(), a);
    EXPECT_EQ(slice_end(), g_now_ns + QUANTUM_NS);
}

TEST_F(RrSlice, a_quantum_below_the_min_delta_is_raised_to_it)
{
    Thread* const a = rr(0, 1u);
    resched();
    ASSERT_EQ(running(), a);
    EXPECT_EQ(slice_end(), g_now_ns + MIN_NS);
}

TEST_F(RrSlice, a_preempted_thread_keeps_the_rest_of_its_slice)
{
    Thread* const a = rr(0);
    resched();
    Thread* const high = preempter(2);
    ASSERT_EQ(running(), a);
    Thread* const b = rr(1);
    g_now_ns += QUANTUM_NS / 4u;
    preempt(high, 5u * QUANTUM_NS);
    ASSERT_EQ(running(), a) << "a preemption cost the thread its turn";
    EXPECT_EQ(slice_end(), g_now_ns + QUANTUM_NS - QUANTUM_NS / 4u);
    g_now_ns = slice_end();
    tick();
    EXPECT_EQ(running(), b);
}

// The peer waits for one quantum of run time, however it is cut up.
TEST_F(RrSlice, a_thread_preempted_again_and_again_runs_one_quantum_and_no_more)
{
    Thread* const a = rr(0);
    resched();
    Thread* const high = preempter(2);
    ASSERT_EQ(running(), a);
    Thread* const b = rr(1);
    constexpr uint64_t RUN_NS = MIN_NS / 4u;
    uint64_t ran = 0;
    while (running() == a and ran <= 2u * QUANTUM_NS)
    {
        g_now_ns += RUN_NS;
        ran += RUN_NS;
        preempt(high, QUANTUM_NS);
    }
    EXPECT_EQ(running(), b);
    EXPECT_LE(ran, QUANTUM_NS);
    EXPECT_GE(ran, QUANTUM_NS - MIN_NS);
}

TEST_F(RrSlice, a_rest_below_the_min_delta_ends_the_turn)
{
    Thread* const a = rr(0);
    resched();
    Thread* const high = preempter(2);
    ASSERT_EQ(running(), a);
    Thread* const b = rr(1);
    g_now_ns = slice_end() - MIN_NS + 1u;
    preempt(high, 0u);
    ASSERT_EQ(running(), b);
    sched::yield();
    ASSERT_EQ(running(), a);
    EXPECT_EQ(slice_end(), g_now_ns + QUANTUM_NS);
}

// Booked in an interrupt and superseded there, it has not run.
TEST_F(RrSlice, a_booked_thread_that_never_ran_is_not_charged)
{
    Thread* const first = spawn(1, PRIO_PAIR);
    resched();
    Thread* const high = preempter(2);
    ASSERT_EQ(running(), first);
    Thread* const a = rr(0);
    g_in_isr = true;
    sched::yield();
    ASSERT_EQ(running(), a);
    g_now_ns += QUANTUM_NS / 2u;
    {
        IrqLock lock;
        sched::wake(high, lock);
    }
    g_in_isr = false;
    ASSERT_EQ(running(), high);
    park(high);
    ASSERT_EQ(running(), a);
    EXPECT_EQ(slice_end(), g_now_ns + QUANTUM_NS);
}

TEST_F(RrSlice, a_slice_that_runs_out_with_no_peer_is_followed_by_a_whole_one)
{
    Thread* const a = rr(0);
    resched();
    ASSERT_EQ(running(), a);
    g_now_ns = slice_end();
    tick();
    ASSERT_EQ(running(), a);
    EXPECT_EQ(slice_end(), g_now_ns + QUANTUM_NS);
}

TEST_F(RrSlice, a_rest_that_runs_out_is_followed_by_a_whole_quantum)
{
    Thread* const a = rr(0);
    resched();
    Thread* const high = preempter(2);
    ASSERT_EQ(running(), a);
    Thread* const b = rr(1);
    resume_on_a_rest(a, high);
    g_now_ns = slice_end();
    tick();
    ASSERT_EQ(running(), b);
    g_now_ns = slice_end();
    tick();
    ASSERT_EQ(running(), a);
    EXPECT_EQ(slice_end(), g_now_ns + QUANTUM_NS);
}

TEST_F(RrSlice, a_yield_to_a_peer_resumes_on_a_whole_quantum)
{
    Thread* const a = rr(0);
    resched();
    Thread* const high = preempter(2);
    ASSERT_EQ(running(), a);
    Thread* const b = rr(1);
    resume_on_a_rest(a, high);
    sched::yield();
    ASSERT_EQ(running(), b);
    g_now_ns = slice_end();
    tick();
    ASSERT_EQ(running(), a);
    EXPECT_EQ(slice_end(), g_now_ns + QUANTUM_NS);
}

namespace
{
    void wake_inside_the_old_slice(Thread*)
    {
        g_now_ns += QUANTUM_NS / 4u;
        EXPECT_EQ(word_wake(reinterpret_cast<uintptr_t>(&g_word), 1u, 1u), 1);
    }
}

TEST_F(RrSlice, a_wait_shorter_than_the_slice_resumes_on_a_whole_quantum)
{
    Thread* const a = rr(0);
    resched();
    Thread* const high = preempter(2);
    ASSERT_EQ(running(), a);
    Thread* const b = rr(1);
    resume_on_a_rest(a, high);
    g_word = KOS_WORD_WAITERS;
    wake_next_park(wake_inside_the_old_slice);
    ASSERT_EQ(word_wait(reinterpret_cast<uintptr_t>(&g_word), g_word, KOS_LIMIT_NONE), 1);
    ASSERT_EQ(running(), b);
    sched::yield();
    ASSERT_EQ(running(), a);
    EXPECT_EQ(slice_end(), g_now_ns + QUANTUM_NS);
}

TEST_F(RrSlice, a_yield_with_no_peer_keeps_the_slice)
{
    Thread* const a = rr(0);
    resched();
    ASSERT_EQ(running(), a);
    uint64_t const end = slice_end();
    g_now_ns += QUANTUM_NS / 2u;
    sched::yield();
    ASSERT_EQ(running(), a);
    EXPECT_EQ(slice_end(), end);
}

// A seating that outlasts the quantum, charged to the incoming slice, would leave the expiry
// pending at the return: every rotation then seats a thread that is rotated out before it runs.
TEST_F(RrSlice, a_rotation_starts_the_incoming_slice_after_seating_it)
{
    Thread* const a = rr(0);
    resched();
    ASSERT_EQ(running(), a);
    Thread* const b = rr(1);
    join_task(b, task(0));
    uint64_t const expiry = slice_end();
    g_now_ns = expiry;
    g_seat_cost_ns = 2u * QUANTUM_NS;
    tick();
    ASSERT_EQ(running(), b);
    ASSERT_EQ(g_now_ns, expiry + g_seat_cost_ns) << "the seating charged no time";
    EXPECT_EQ(slice_end(), g_now_ns + QUANTUM_NS);
}

TEST_F(RrSlice, a_lent_priority_that_ends_inside_the_slice_costs_no_turn)
{
    Thread* const a = rr(0);
    resched();
    ASSERT_EQ(running(), a);
    Thread* const b = rr(1);
    uint64_t const end = slice_end();
    g_now_ns += QUANTUM_NS / 4u;
    set_prio(a, PRIO_PAIR + 1);
    g_now_ns += QUANTUM_NS / 4u;
    set_prio(a, PRIO_PAIR);
    ASSERT_EQ(running(), a);
    EXPECT_EQ(slice_end(), end) << "the lent time was not charged";
    g_now_ns = end;
    tick();
    EXPECT_EQ(running(), b);
}

// The slice that follows one that ran out under a lent priority holds no turn at the thread's
// own, or a thread lent to again and again would keep the core from its peer.
TEST_F(RrSlice, a_slice_that_ran_out_under_a_lent_priority_gives_its_turn_to_a_peer)
{
    Thread* const a = rr(0);
    resched();
    ASSERT_EQ(running(), a);
    Thread* const b = rr(1);
    set_prio(a, PRIO_PAIR + 1);
    g_now_ns = slice_end();
    tick();
    ASSERT_EQ(running(), a);
    ASSERT_EQ(slice_end(), g_now_ns + QUANTUM_NS) << "fixture: no slice followed";
    g_now_ns += QUANTUM_NS / 2u;
    set_prio(a, PRIO_PAIR);
    ASSERT_EQ(running(), b);
    sched::yield();
    ASSERT_EQ(running(), a);
    EXPECT_EQ(slice_end(), g_now_ns + QUANTUM_NS) << "resumed on the rest of the lent slice";
}

// With no peer ready as the lend ends, the thread runs on at its own priority, so its turn there
// has begun: a whole slice at its next resume would hold a later peer for two.
TEST_F(RrSlice, a_lend_that_ends_with_no_peer_leaves_one_quantum_to_a_later_one)
{
    Thread* const a = rr(0);
    resched();
    Thread* const high = preempter(2);
    ASSERT_EQ(running(), a);
    set_prio(a, PRIO_PAIR + 1);
    g_now_ns = slice_end();
    tick();
    ASSERT_EQ(running(), a);
    set_prio(a, PRIO_PAIR);
    ASSERT_EQ(running(), a);
    Thread* const b = rr(1);
    constexpr uint64_t REST_NS = QUANTUM_NS / 10u;
    static_assert(REST_NS > MIN_NS);
    g_now_ns = slice_end() - REST_NS;
    preempt(high, QUANTUM_NS);
    ASSERT_EQ(running(), a);
    EXPECT_EQ(slice_end(), g_now_ns + REST_NS);
    g_now_ns = slice_end();
    tick();
    EXPECT_EQ(running(), b);
}

TEST_F(RrSlice, a_lent_slice_that_is_preempted_holds_no_turn_once_the_lend_ends)
{
    Thread* const a = rr(0);
    resched();
    Thread* const high = preempter(2);
    ASSERT_EQ(running(), a);
    Thread* const b = rr(1);
    set_prio(a, PRIO_PAIR + 1);
    g_now_ns = slice_end();
    tick();
    ASSERT_EQ(running(), a);
    g_now_ns += QUANTUM_NS / 2u;
    {
        IrqLock lock;
        sched::wake(high, lock);
    }
    ASSERT_EQ(running(), high);
    set_prio(a, PRIO_PAIR);
    park(high);
    ASSERT_EQ(running(), b);
    sched::yield();
    ASSERT_EQ(running(), a);
    EXPECT_EQ(slice_end(), g_now_ns + QUANTUM_NS) << "resumed on the rest of the lent slice";
}
