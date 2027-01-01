// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Whose turn a console written outside its ring is, over the REAL kernel/init/console.cc,
// kernel/thread/park.cc and kernel/sched/sched.cc: a user writer the line refuses waits, and the end of
// the line gives it to the highest, the first of equals, before who wrote last can take it again. Each
// thread runs on a context of its own, so it parks and goes on as it does in the kernel.

#include <string.h>
#include <ucontext.h>

#include <string>

#include <kickos/cap.h>
#include <kickos/console_tx.h>
#include <kickos/endpoint.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/sched.h>
#include <kickos/sync.h>
#include <kickos/thread.h>

#include <kickos/sys/errno.h>

#include "device_seam.h"
#include "isolated_arm.h"
#include "kseam_test.h"

using namespace kickos;
using namespace kickos::testfix;

namespace
{
    constexpr uint8_t PRIO_LOW = 4;
    constexpr uint8_t PRIO_MIDDLE = 6;
    constexpr uint8_t PRIO_HIGH = 8;
    constexpr uint8_t PRIO_PUBLISHER = 10;
    // A gap between two bytes of a line, past its writer's entry.
    constexpr uint32_t GAP_INSIDE_THE_LINE = 6u;
    constexpr int FLOOD_LINES = 20;

    class ConsoleTurn : public KSeam
    {
    };

    struct Runner
    {
        Thread* t;
        ucontext_t ctx;
        char const* line;
        int took;
        bool done;
        alignas(16) char stack[128u * 1024u];
    };
    Runner g_runners[5];
    ucontext_t g_main_ctx;
    Runner* g_running = nullptr;

    Runner& runner_of(Thread const* t)
    {
        for (Runner& r : g_runners)
        {
            if (r.t == t)
            {
                return r;
            }
        }
        ADD_FAILURE() << "fixture: no such runner";
        return g_runners[0];
    }

    void stop()
    {
        swapcontext(&g_running->ctx, &g_main_ctx);
    }

    // `r` runs until it parks, is preempted, stops or ends.
    void run(Runner& r)
    {
        g_running = &r;
        wake_next_park([](Thread*) {});
        run_at_next_switch(stop);
        swapcontext(&g_main_ctx, &r.ctx);
        run_at_next_switch(nullptr);
    }

    void write_line()
    {
        Runner& r = *g_running;
        r.took = kconsole_write_user(r.line, strlen(r.line), true);
        r.done = true;
    }

    void write_kernel_line()
    {
        Runner& r = *g_running;
        kputs(r.line);
        r.done = true;
    }

    // Prints without a pause.
    void flood()
    {
        Runner& r = *g_running;
        for (int i = 0; i < FLOOD_LINES; i++)
        {
            EXPECT_EQ(kconsole_write_user(r.line, strlen(r.line), true), static_cast<int>(strlen(r.line)));
        }
        r.done = true;
    }

    void publish()
    {
        {
            IrqLock lock;
            Endpoint const* const ep = endpoint();
            EXPECT_TRUE(cap_console_publish(kernel().endpoints.handle_for(kernel().endpoints.index_of(ep)), lock));
            console_handover_begin();
        }
        console_publish_drain();
        console_owner_set_user();
        g_running->done = true;
    }

    // A thread of `prio` that is to run `body`. It preempts who runs now where it is higher.
    Runner& seat(int slot, uint8_t prio, char const* line, void (*body)() = write_line)
    {
        Runner& r = g_runners[slot];
        r.t = seat_pool(slot, prio);
#if KICKOS_KERNEL_CORES > 1
        r.t->affinity = 1u;
#endif
        r.line = line;
        r.took = 0;
        r.done = false;
        getcontext(&r.ctx);
        r.ctx.uc_stack.ss_sp = r.stack;
        r.ctx.uc_stack.ss_size = sizeof(r.stack);
        r.ctx.uc_link = &g_main_ctx;
        makecontext(&r.ctx, body, 0);
        IrqLock lock;
        sched::reschedule(nullptr, lock);
        return r;
    }

    // The low thread stopped between two bytes of its line.
    Runner& low_inside_its_line(void (*body)() = write_line)
    {
        deviceseam::reset();
        Runner& low = seat(0, PRIO_LOW, "low\n", body);
        EXPECT_EQ(sched::current(), low.t);
        run_in_chunk_gap(stop, GAP_INSIDE_THE_LINE);
        run(low);
        EXPECT_FALSE(low.done) << "fixture: the low writer is past its line";
        return low;
    }

    // `r` asks for the line inside another's, and waits.
    void asks(Runner& r)
    {
        ASSERT_EQ(sched::current(), r.t) << "fixture: it does not run";
        run(r);
        ASSERT_FALSE(r.done);
        ASSERT_EQ(r.t->state, ThreadState::BLOCKED) << "it has the line beside another";
    }

    void ends(Runner& r)
    {
        ASSERT_TRUE(r.done);
        detach_ready(r.t);
        testfix::seat_blocked(r.t);
        if (sched::current() == r.t)
        {
            wake_next_park([](Thread*) {});
            IrqLock lock;
            sched::reschedule(nullptr, lock);
        }
    }

    // Every thread the scheduler picks runs, until none of them is ready.
    void run_all()
    {
        while (true)
        {
            Thread const* const t = sched::current();
            bool mine = false;
            for (Runner const& r : g_runners)
            {
                mine = mine or r.t == t;
            }
            if (not mine)
            {
                return;
            }
            Runner& r = runner_of(t);
            if (not r.done)
            {
                run(r);
            }
            if (r.done)
            {
                ends(r);
            }
        }
    }

    bool blocked(Runner const& r)
    {
        return r.t->state == ThreadState::BLOCKED;
    }

    // What a write that may not wait answers `r`, which does not run now.
    int offers(Runner const& r)
    {
        Thread* const was = sched::current();
        kernel().current(kickos_kernel_core()) = r.t;
        int const took = kconsole_write_user(r.line, strlen(r.line), false);
        kernel().current(kickos_kernel_core()) = was;
        return took;
    }

    // The retry of a wait with a bound.
    void expires(Runner& r)
    {
        EXPECT_TRUE(r.t->on_timer) << "it waits with no bound for a line whose end wakes nobody";
        IrqLock lock;
        thread_abort_park(r.t, -KOS_ETIMEDOUT, lock);
    }
}

TEST_F(ConsoleTurn, a_higher_writer_waits_for_one_line_of_a_flood)
{
    run_isolated([]() {
        Runner& low = low_inside_its_line(flood);
        Runner& high = seat(1, PRIO_HIGH, "top\n");
        ASSERT_NO_FATAL_FAILURE(asks(high));
        EXPECT_FALSE(high.t->on_timer) << "it polls for a line that is given on";
        run(low);
        EXPECT_EQ(deviceseam::g_wire, "low\n") << "the low writer kept the console";
        EXPECT_FALSE(blocked(high)) << "the end of the line woke nobody";
        EXPECT_EQ(offers(low), -KOS_EAGAIN) << "the low writer took the line ahead of it";
        run_all();
        EXPECT_TRUE(high.done and low.done);
        EXPECT_EQ(deviceseam::g_wire.substr(0, 12), "low\ntop\nlow\n");
    });
}

TEST_F(ConsoleTurn, the_highest_has_the_line_then_equals_in_their_order)
{
    run_isolated([]() {
        Runner& low = low_inside_its_line();
        Runner& first = seat(1, PRIO_MIDDLE, "1st\n");
        ASSERT_NO_FATAL_FAILURE(asks(first));
        Runner& second = seat(2, PRIO_MIDDLE, "2nd\n");
        ASSERT_NO_FATAL_FAILURE(asks(second));
        Runner& high = seat(3, PRIO_HIGH, "top\n");
        ASSERT_NO_FATAL_FAILURE(asks(high));
        run(low);
        EXPECT_FALSE(blocked(high));
        EXPECT_TRUE(blocked(first));
        EXPECT_TRUE(blocked(second));
        run_all();
        EXPECT_EQ(deviceseam::g_wire, "low\ntop\n1st\n2nd\n");
        EXPECT_TRUE(first.done and second.done and high.done);
    });
}

// A promise is no lock: a higher writer that comes before the promised one has run goes first, and so
// does a line of the kernel, which would be lost.
TEST_F(ConsoleTurn, a_higher_writer_and_the_kernel_go_ahead_of_a_promise)
{
    run_isolated([]() {
        Runner& low = low_inside_its_line();
        Runner& middle = seat(1, PRIO_MIDDLE, "mid\n");
        ASSERT_NO_FATAL_FAILURE(asks(middle));
        run(low);
        ASSERT_FALSE(blocked(middle));
        Runner& high = seat(2, PRIO_HIGH, "top\n");
        run(high);
        ASSERT_TRUE(high.done);
        kputs("kernel\n");
        EXPECT_EQ(offers(low), -KOS_EAGAIN) << "the promise went with the higher line";
        run_all();
        EXPECT_EQ(deviceseam::g_wire, "low\ntop\nkernel\nmid\n");
    });
}

// The promised writer is awake and has not run yet. Another that waits is raised above it, and lines of the
// kernel and of an interrupt end, which wake nobody: the promise stays with who is awake.
TEST_F(ConsoleTurn, a_line_that_wakes_nobody_moves_no_promise)
{
    run_isolated([]() {
        Runner& low = low_inside_its_line();
        Runner& raised = seat(1, PRIO_MIDDLE - 1, "2nd\n");
        ASSERT_NO_FATAL_FAILURE(asks(raised));
        Runner& promised = seat(2, PRIO_MIDDLE, "1st\n");
        ASSERT_NO_FATAL_FAILURE(asks(promised));
        run(low);
        ASSERT_FALSE(blocked(promised));
        ASSERT_TRUE(blocked(raised));
        {
            IrqLock lock;
            sched::set_prio(raised.t, PRIO_MIDDLE + 1, lock);
        }
        kputs("kernel\n");
        g_in_isr = true;
        kputs("isr\n");
        g_in_isr = false;
        run_all();
        EXPECT_TRUE(promised.done) << "it waits, refused the line for one that sleeps";
        EXPECT_TRUE(raised.done) << "it has the line and was never woken";
        EXPECT_EQ(deviceseam::g_wire, "low\nkernel\nisr\n1st\n2nd\n");
    });
}

// Behind a line of the kernel, whose end wakes nobody, a writer offers again in a while.
TEST_F(ConsoleTurn, a_writer_behind_a_kernel_line_offers_again)
{
    run_isolated([]() {
        Runner& low = low_inside_its_line(write_kernel_line);
        Runner& high = seat(1, PRIO_HIGH, "top\n");
        ASSERT_NO_FATAL_FAILURE(asks(high));
        ASSERT_NO_FATAL_FAILURE(expires(high));
        ASSERT_NO_FATAL_FAILURE(asks(high));
        run(low);
        EXPECT_TRUE(blocked(high)) << "the scheduler ran under a kernel line";
        ASSERT_NO_FATAL_FAILURE(expires(high));
        run_all();
        EXPECT_EQ(high.took, 4);
        EXPECT_EQ(deviceseam::g_wire, "low\ntop\n");
    });
}

// A publish lands while two wait behind a line: that line ends, then each of them is woken and told.
TEST_F(ConsoleTurn, a_publish_leaves_no_writer_waiting)
{
    run_isolated([]() {
        Runner& low = low_inside_its_line();
        Runner& first = seat(1, PRIO_MIDDLE, "1st\n");
        ASSERT_NO_FATAL_FAILURE(asks(first));
        Runner& second = seat(2, PRIO_MIDDLE, "2nd\n");
        ASSERT_NO_FATAL_FAILURE(asks(second));
        Runner& publisher = seat(3, PRIO_PUBLISHER, "", publish);
        ASSERT_NO_FATAL_FAILURE(asks(publisher));
        run(low);
        run_all();
        EXPECT_TRUE(publisher.done);
        EXPECT_TRUE(first.done and second.done) << "a writer waits for a line nobody writes";
        EXPECT_EQ(first.took, -KOS_EBUSY);
        EXPECT_EQ(second.took, -KOS_EBUSY);
        EXPECT_EQ(deviceseam::g_wire, "low\n");
    });
}

// Who has the line and is slain before it writes gives it on with its exit.
TEST_F(ConsoleTurn, a_slain_writer_gives_its_turn_on)
{
    run_isolated([]() {
        Runner& low = low_inside_its_line();
        Runner& last = seat(1, PRIO_MIDDLE, "end\n");
        ASSERT_NO_FATAL_FAILURE(asks(last));
        Runner& slain = seat(2, PRIO_HIGH, "no\n");
        ASSERT_NO_FATAL_FAILURE(asks(slain));
        run(low);
        ASSERT_EQ(sched::current(), slain.t);
        ASSERT_TRUE(blocked(last));
        kconsole_slain();
        slain.done = true;
        EXPECT_FALSE(blocked(last)) << "the slain writer kept its turn";
        ends(slain);
        run_all();
        EXPECT_EQ(deviceseam::g_wire, "low\nend\n");
    });
}
