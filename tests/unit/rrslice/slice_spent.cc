// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The slice deadline is absolute, so a thread preempted across it has spent its slice. A resume
// that armed it a fresh quantum would let a thread preempted at every turn run on slivers
// forever while its equal-priority peer never gets the core.

#include <kickos/config/board.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/sched.h>
#include <kickos/sync.h>
#include <kickos/thread.h>

#include <kickos/sys/abi.h>

#include "kseam_test.h"

using namespace kickos;
using namespace kickos::testfix;

namespace
{
    constexpr uint8_t PRIO_PAIR = 8;
    constexpr uint32_t QUANTUM_NS = 1000000u;

    Thread* rr(int slot)
    {
        Thread* const t = spawn(slot, PRIO_PAIR);
        t->policy = Policy::RR;
        t->quantum_ns = QUANTUM_NS;
        t->slice_deadline_ns = UINT64_MAX;
        return t;
    }
}

class RrSlice : public kickos::testfix::KSeam
{
};

TEST_F(RrSlice, a_first_switch_in_arms_a_whole_quantum)
{
    Thread* const a = rr(0);
    g_now_ns = 1000000u;
    {
        IrqLock lock;
        policy_on_switch_in(a);
    }
    EXPECT_EQ(a->slice_deadline_ns, g_now_ns + QUANTUM_NS);
}

TEST_F(RrSlice, a_resume_inside_the_slice_keeps_its_deadline)
{
    Thread* const a = rr(0);
    g_now_ns = 1000000u;
    {
        IrqLock lock;
        policy_on_switch_in(a);
    }
    uint64_t const armed = a->slice_deadline_ns;
    g_now_ns += QUANTUM_NS / 2u;
    {
        IrqLock lock;
        policy_on_switch_in(a);
    }
    EXPECT_EQ(a->slice_deadline_ns, armed);
}

TEST_F(RrSlice, a_resume_past_the_slice_expires_it_instead_of_refunding_it)
{
    Thread* const a = rr(0);
    g_now_ns = 1000000u;
    {
        IrqLock lock;
        policy_on_switch_in(a);
    }
    g_now_ns += 5u * QUANTUM_NS;
    {
        IrqLock lock;
        policy_on_switch_in(a);
    }
    EXPECT_LE(a->slice_deadline_ns, g_now_ns + KICKOS_TIMER_MIN_DELTA_NS);
    EXPECT_GT(a->slice_deadline_ns, g_now_ns);
}

TEST_F(RrSlice, a_fresh_thread_is_armed_a_whole_quantum)
{
    Thread* const a = spawn(0, PRIO_PAIR); // slice_deadline_ns left at its fresh zero
    a->policy = Policy::RR;
    a->quantum_ns = QUANTUM_NS;
    g_now_ns = 1000000u;
    {
        IrqLock lock;
        policy_on_switch_in(a);
    }
    EXPECT_EQ(a->slice_deadline_ns, g_now_ns + QUANTUM_NS);
}

TEST_F(RrSlice, a_slice_that_runs_out_with_no_peer_is_followed_by_a_whole_one)
{
    Thread* const a = rr(0);
    g_now_ns = 1000000u;
    {
        IrqLock lock;
        sched::reschedule(nullptr, lock);
    }
    ASSERT_EQ(kernel().current(kickos_kernel_core()), a);
    g_now_ns = a->slice_deadline_ns;
    {
        IrqLock lock;
        sched::tick_rr(g_now_ns, lock);
    }
    ASSERT_EQ(kernel().current(kickos_kernel_core()), a);
    EXPECT_EQ(a->slice_deadline_ns, g_now_ns + QUANTUM_NS);
}

// A deadline kept across a yield to a peer has passed by the time the yielder resumes, which
// costs it a whole turn behind its peer for a min-delta sliver.
TEST_F(RrSlice, a_yield_to_a_peer_resumes_on_a_whole_quantum)
{
    Thread* const a = rr(0);
    g_now_ns = 1000000u;
    {
        IrqLock lock;
        sched::reschedule(nullptr, lock);
    }
    ASSERT_EQ(kernel().current(kickos_kernel_core()), a);
    Thread* const b = rr(1);
    g_now_ns += QUANTUM_NS / 2u;
    sched::yield();
    ASSERT_EQ(kernel().current(kickos_kernel_core()), b);
    g_now_ns = b->slice_deadline_ns;
    {
        IrqLock lock;
        sched::tick_rr(g_now_ns, lock);
    }
    ASSERT_EQ(kernel().current(kickos_kernel_core()), a);
    EXPECT_EQ(a->slice_deadline_ns, g_now_ns + QUANTUM_NS);
}

namespace
{
    uint32_t g_word = 0;

    void wake_before_the_old_deadline(Thread*)
    {
        g_now_ns += QUANTUM_NS / 4u;
        EXPECT_EQ(word_wake(reinterpret_cast<uintptr_t>(&g_word), 1u, 1u), 1);
    }
}

TEST_F(RrSlice, a_wait_shorter_than_the_slice_resumes_on_a_whole_quantum)
{
    Thread* const a = rr(0);
    g_now_ns = 1000000u;
    {
        IrqLock lock;
        sched::reschedule(nullptr, lock);
    }
    ASSERT_EQ(kernel().current(kickos_kernel_core()), a);
    Thread* const b = rr(1);
    g_now_ns += QUANTUM_NS / 2u;
    g_word = KOS_WORD_WAITERS;
    wake_next_park(wake_before_the_old_deadline);
    ASSERT_EQ(word_wait(reinterpret_cast<uintptr_t>(&g_word), g_word, KOS_LIMIT_NONE), 1);
    ASSERT_EQ(kernel().current(kickos_kernel_core()), b);
    sched::yield();
    ASSERT_EQ(kernel().current(kickos_kernel_core()), a);
    EXPECT_EQ(a->slice_deadline_ns, g_now_ns + QUANTUM_NS);
}

TEST_F(RrSlice, a_yield_with_no_peer_keeps_its_deadline)
{
    Thread* const a = rr(0);
    g_now_ns = 1000000u;
    {
        IrqLock lock;
        sched::reschedule(nullptr, lock);
    }
    ASSERT_EQ(kernel().current(kickos_kernel_core()), a);
    uint64_t const armed = a->slice_deadline_ns;
    g_now_ns += QUANTUM_NS / 2u;
    sched::yield();
    ASSERT_EQ(kernel().current(kickos_kernel_core()), a);
    EXPECT_EQ(a->slice_deadline_ns, armed);
}

// A seating that outlasts the quantum, charged to the incoming slice, would leave the expiry
// pending at the return: every rotation then seats a thread that is rotated out before it runs.
TEST_F(RrSlice, a_rotation_starts_the_incoming_slice_after_seating_it)
{
    Thread* const a = rr(0);
    g_now_ns = 1000000u;
    {
        IrqLock lock;
        sched::reschedule(nullptr, lock);
    }
    ASSERT_EQ(kernel().current(kickos_kernel_core()), a);
    Thread* const b = rr(1);
    uint64_t const expiry = a->slice_deadline_ns;
    g_now_ns = expiry;
    g_seat_cost_ns = 2u * QUANTUM_NS;
    {
        IrqLock lock;
        sched::tick_rr(g_now_ns, lock);
    }
    ASSERT_EQ(kernel().current(kickos_kernel_core()), b);
    ASSERT_EQ(g_now_ns, expiry + g_seat_cost_ns) << "the seating charged no time";
    EXPECT_EQ(b->slice_deadline_ns, g_now_ns + QUANTUM_NS);
}

// Its slice is armed again when it runs out under a lent priority, so a thread put back ahead of
// its peer when the lend ends would take one whole quantum after another.
TEST_F(RrSlice, a_slice_that_ran_out_under_a_lent_priority_still_gives_its_turn_to_a_peer)
{
    Thread* const a = rr(0);
    g_now_ns = 1000000u;
    {
        IrqLock lock;
        sched::reschedule(nullptr, lock);
    }
    ASSERT_EQ(kernel().current(kickos_kernel_core()), a);
    Thread* const b = rr(1);
    {
        IrqLock lock;
        sched::set_prio(a, PRIO_PAIR + 1, lock);
    }
    g_now_ns = a->slice_deadline_ns;
    {
        IrqLock lock;
        sched::tick_rr(g_now_ns, lock);
    }
    ASSERT_EQ(kernel().current(kickos_kernel_core()), a);
    ASSERT_EQ(a->slice_deadline_ns, g_now_ns + QUANTUM_NS) << "fixture: the slice was not armed again";
    {
        IrqLock lock;
        sched::set_prio(a, PRIO_PAIR, lock);
        sched::reschedule(nullptr, lock);
    }
    EXPECT_EQ(kernel().current(kickos_kernel_core()), b);
}
