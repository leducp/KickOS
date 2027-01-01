// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A thread of the task serving the published console holds no stdout: the REAL kernel/syscall/
// cap.cc resolves none for it, and the REAL
// kernel/init/console.cc then refuses its line at once instead of waiting. A task with a standard output of
// its own writes there, whatever the console does.

#include <string.h>

#include <stdio.h>

#include <kickos/cap.h>
#include <kickos/console_tx.h>
#include <kickos/diag.h>
#include <kickos/endpoint.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/sched.h>
#include <kickos/sync.h>
#include <kickos/task.h>
#include <kickos/thread.h>

#include <kickos/sys/errno.h>
#include <kickos/sys/rights.h>

#include "device_seam.h"
#include "isolated_arm.h"
#include "kseam_test.h"
#include "syscall_internal.h"

using namespace kickos;
using namespace kickos::testfix;

namespace
{
    constexpr uint8_t PRIO_MEMBER = 8;
    constexpr uint8_t PRIO_OTHER = 4;

    class ConsoleOwnTask : public KSeam
    {
    };

    bool g_member_parked = false;

    bool has_stdout(Thread* t)
    {
        IrqLock lock;
        return cap_lookup(t, KOS_CAP_STDOUT) != nullptr;
    }
}

// A thread of the driver's task finds no standard output, while any other thread's is the console. Its print then finds no
// endpoint, and the kernel console, published, refuses the line without waiting.
TEST_F(ConsoleOwnTask, a_driver_thread_spawned_after_the_publish_has_no_stdout_and_its_print_is_refused)
{
    run_isolated([]() {
        deviceseam::reset();
        Thread* const member = seat_pool(0, PRIO_MEMBER);
        attach_caps(member, KICKOS_SEAM_CAP_WIDTH);
        Thread* const client = seat_pool(1, PRIO_OTHER);
        attach_caps(client, KICKOS_SEAM_CAP_WIDTH);
        Task* const served = task(0);
        join_task(member, served);
        {
            IrqLock lock;
            sched::reschedule(nullptr, lock);
        }
        ASSERT_EQ(sched::current(), member);
        ASSERT_TRUE(deviceseam::publish(endpoint(), served));
        EXPECT_TRUE(has_stdout(client))
            << "fixture: a client spawned after the publish did not get the console";
        EXPECT_FALSE(has_stdout(member))
            << "the console's own task got the console as its stdout";
        char const line[] = "line\n";
        EXPECT_EQ(endpoint_send(KOS_CAP_STDOUT, reinterpret_cast<uintptr_t>(line), 5,
                                KOS_LIMIT_NONE),
                  -KOS_EBADF);
        g_member_parked = false;
        wake_next_park([](Thread*) { g_member_parked = true; });
        EXPECT_EQ(kconsole_write_user(line, 5, true), -KOS_EBUSY);
        EXPECT_FALSE(g_member_parked) << "the print waited on a console its own task owns";
        EXPECT_EQ(deviceseam::g_wire, "") << "the kernel wrote at a UART the driver owns";
    });
}

// The publisher serves the console from its own task, so it finds no standard output either.
TEST_F(ConsoleOwnTask, a_publish_for_the_callers_own_task_leaves_its_stdout_empty)
{
    run_isolated([]() {
        deviceseam::reset();
        Thread* const publisher = seat_pool(0, PRIO_MEMBER);
        attach_caps(publisher, KICKOS_SEAM_CAP_WIDTH);
        Task* const served = task(0);
        join_task(publisher, served);
        Endpoint* const ep = endpoint();
        int const idx = kernel().endpoints.index_of(ep);
        uint32_t const refs_before = kernel().endpoints.refs()[idx];
        ASSERT_TRUE(deviceseam::publish(ep, served));
        EXPECT_FALSE(has_stdout(publisher))
            << "the publisher's stdout names the console its own task serves";
        EXPECT_EQ(kernel().endpoints.refs()[idx], refs_before + 1u)
            << "one reference, the kernel's, for every thread's standard output";
    });
}

// The task that served the console before is a client of the next one, like any other.
TEST_F(ConsoleOwnTask, a_task_that_served_an_earlier_console_prints_to_the_next)
{
    run_isolated([]() {
        deviceseam::reset();
        Thread* const before = seat_pool(0, PRIO_MEMBER);
        attach_caps(before, KICKOS_SEAM_CAP_WIDTH);
        Task* const first = task(0);
        join_task(before, first);
        Thread* const after = seat_pool(1, PRIO_MEMBER);
        attach_caps(after, KICKOS_SEAM_CAP_WIDTH);
        Task* const second = task(1);
        join_task(after, second);
        ASSERT_TRUE(deviceseam::publish(endpoint(), first));
        EXPECT_FALSE(has_stdout(before));
        EXPECT_TRUE(has_stdout(after));
        ASSERT_TRUE(deviceseam::publish(endpoint(), second));
        EXPECT_TRUE(has_stdout(before));
        EXPECT_FALSE(has_stdout(after));
    });
}

// KOS_CAP_STDOUT is one entry for every thread: a task that could close it or narrow it would take the
// standard output away from all of them.
TEST_F(ConsoleOwnTask, no_task_closes_or_narrows_the_standard_output)
{
    run_isolated([]() {
        deviceseam::reset();
        Thread* const hostile = seat_pool(0, PRIO_MEMBER);
        attach_caps(hostile, KICKOS_SEAM_CAP_WIDTH);
        join_task(hostile, task(0));
        Thread* const other = seat_pool(1, PRIO_OTHER);
        attach_caps(other, KICKOS_SEAM_CAP_WIDTH);
        join_task(other, task(1));
        Endpoint* const ep = endpoint();
        int const idx = kernel().endpoints.index_of(ep);
        ASSERT_TRUE(deviceseam::publish(ep, task(2)));
        IrqLock lock;
        uint32_t const refs = kernel().endpoints.refs()[idx];
        CapEntry const before = *cap_lookup(other, KOS_CAP_STDOUT);
        EXPECT_EQ(cap_narrow(hostile, KOS_CAP_STDOUT, 0u, lock), -KOS_EPERM);
        EXPECT_EQ(cap_narrow(hostile, KOS_CAP_STDOUT, CAP_RIGHTS_ALL, lock), -KOS_EPERM);
        EXPECT_EQ(handle_close(hostile, KOS_CAP_STDOUT, lock), -KOS_EPERM);
        for (Thread* const t : {hostile, other})
        {
            CapEntry const* const e = cap_lookup(t, KOS_CAP_STDOUT);
            ASSERT_NE(e, nullptr) << "a thread lost its standard output";
            EXPECT_EQ(e->obj, before.obj);
            EXPECT_EQ(e->rights, CAP_SIGNAL);
            EXPECT_EQ(cap_badge(*e), static_cast<uint32_t>(KOS_RIGHT_WRITE));
        }
        EXPECT_EQ(kernel().endpoints.refs()[idx], refs);
    });
}

namespace
{
    int handle_of(Endpoint const* ep)
    {
        return kernel().endpoints.handle_for(kernel().endpoints.index_of(ep));
    }

    // `t`'s task given endpoint `ep` as its own standard output, as a create does.
    void give_stdout(Thread* t, Endpoint* ep)
    {
        IrqLock lock;
        ASSERT_TRUE(obj_ref_inc(CapType::CAP_ENDPOINT, handle_of(ep), CAP_SIGNAL));
        (void)cap_install_at(&t->task->caps, KCAP_STDOUT_INDEX, handle_of(ep), CapType::CAP_ENDPOINT, CAP_SIGNAL,
                             KOS_RIGHT_WRITE);
    }

    Endpoint* stdout_of(Thread* t)
    {
        IrqLock lock;
        int err = 0;
        return static_cast<Endpoint*>(cap_resolve_e(t, KOS_CAP_STDOUT, CapType::CAP_ENDPOINT, CAP_SIGNAL, &err));
    }

    int32_t write_now()
    {
        static char const line[] = "line\n";
        return endpoint_send(KOS_CAP_STDOUT, reinterpret_cast<uintptr_t>(line), 5, 0u);
    }

    // `t` parked on `ep` by a write to its standard output.
    void park_writer(Thread* t, Endpoint* ep)
    {
        park_plain_sender(t, ep);
        t->sent_to_stdout = 1u;
    }
}

// The console's publish, its driver's end for good and the task that serves it move the system's standard
// output alone. The private one is refused once nobody serves it, and nothing reaches the kernel console.
TEST_F(ConsoleOwnTask, a_task_s_own_standard_output_never_moves)
{
    run_isolated([]() {
        deviceseam::reset();
        Thread* const own = seat_pool(0, PRIO_MEMBER);
        attach_caps(own, KICKOS_SEAM_CAP_WIDTH);
        join_task(own, task(1));
        Thread* const other = seat_pool(1, PRIO_OTHER);
        attach_caps(other, KICKOS_SEAM_CAP_WIDTH);
        join_task(other, task(2));
        {
            IrqLock lock;
            sched::reschedule(nullptr, lock);
        }
        ASSERT_EQ(sched::current(), own);
        Endpoint* const sink = endpoint();
        sink->handout_holders = 1;
        ASSERT_NO_FATAL_FAILURE(give_stdout(own, sink));
        EXPECT_EQ(stdout_of(own), sink);
        EXPECT_EQ(stdout_of(other), nullptr) << "another task writes to it";

        Endpoint* const console = endpoint();
        Task* const driver = task(0);
        ASSERT_TRUE(deviceseam::publish(console, driver));
        EXPECT_EQ(stdout_of(own), sink);
        EXPECT_EQ(stdout_of(other), console);
        EXPECT_EQ(write_now(), -KOS_EAGAIN) << "a write waits for the task's own service";
        {
            IrqLock lock;
            task_end(driver, 0, true, lock);
        }
        ASSERT_EQ(stdout_of(other), nullptr) << "fixture: the console's driver is not gone for good";
        EXPECT_EQ(stdout_of(own), sink);

        sink->handout_holders = 0;
        EXPECT_EQ(write_now(), -KOS_ECONNREFUSED);
        EXPECT_EQ(deviceseam::g_wire, diag::kConsoleReclaimed);

        // Even where it serves the console itself.
        ASSERT_TRUE(deviceseam::publish(console, own->task));
        EXPECT_EQ(stdout_of(own), sink);
        IrqLock lock;
        EXPECT_EQ(cap_lookup(own, KOS_CAP_NONE), nullptr);
        EXPECT_EQ(handle_close(own, KOS_CAP_STDOUT, lock), -KOS_EPERM);
        EXPECT_EQ(cap_narrow(own, KOS_CAP_STDOUT, 0u, lock), -KOS_EPERM);
    });
}

namespace
{
    Thread* g_own = nullptr;
    Thread* g_other = nullptr;
    Endpoint* g_console = nullptr;

    // The console's endpoint is a task's own standard output too. Its writer and one of the system's are parked
    // there, and the driver has ended, with a holder left who can start another.
    void stage_shared_endpoint()
    {
        deviceseam::reset();
        g_own = seat_pool(1, PRIO_MEMBER);
        attach_caps(g_own, KICKOS_SEAM_CAP_WIDTH);
        join_task(g_own, task(1));
        g_other = seat_pool(2, PRIO_OTHER);
        attach_caps(g_other, KICKOS_SEAM_CAP_WIDTH);
        join_task(g_other, task(2));
        g_console = endpoint();
        g_console->handout_holders = 1;
        Task* const driver = task(0);
        ASSERT_NO_FATAL_FAILURE(give_stdout(g_own, g_console));
        ASSERT_TRUE(deviceseam::publish(g_console, driver));
        park_writer(g_own, g_console);
        park_writer(g_other, g_console);
        IrqLock lock;
        task_end(driver, 0, true, lock);
        ASSERT_EQ(g_own->wait_kind, WAIT_EP_SEND) << "its service may still be started again";
    }
}

TEST_F(ConsoleOwnTask, a_writer_to_its_own_output_is_refused_where_the_system_s_go_to_the_kernel_console)
{
    run_isolated([]() {
        ASSERT_NO_FATAL_FAILURE(stage_shared_endpoint());
        g_console->handout_holders = 0;
        IrqLock lock;
        g_console->console = EP_CONSOLE_HELD;
        console_wake(lock, cap_console_back(lock));
        EXPECT_EQ(g_other->wait_result, 0);
        EXPECT_EQ(g_own->wait_result, -KOS_ECONNREFUSED);
        EXPECT_NE(g_own->state, ThreadState::BLOCKED);
    });
}

TEST_F(ConsoleOwnTask, a_writer_to_its_own_output_does_not_follow_the_console_to_another_endpoint)
{
    run_isolated([]() {
        ASSERT_NO_FATAL_FAILURE(stage_shared_endpoint());
        Endpoint* const next = endpoint();
        ASSERT_TRUE(deviceseam::publish(next, task(3)));
        EXPECT_EQ(g_other->wait_obj, next);
        EXPECT_EQ(g_own->wait_obj, g_console);
        EXPECT_EQ(g_own->wait_kind, WAIT_EP_SEND) << "its service may still be started again";
    });
}

// The first endpoint has nobody left to serve it once the console is another's.
TEST_F(ConsoleOwnTask, a_writer_to_its_own_output_is_refused_where_the_console_leaves_it_dead)
{
    run_isolated([]() {
        ASSERT_NO_FATAL_FAILURE(stage_shared_endpoint());
        Endpoint* const next = endpoint();
        IrqLock lock;
        ASSERT_TRUE(cap_console_publish(handle_of(next), lock));
        g_console->handout_holders = 0;
        task_console_serve(task(3));
        console_wake(lock, cap_console_taken(lock));
        EXPECT_EQ(g_other->wait_obj, next);
        EXPECT_EQ(g_own->wait_result, -KOS_ECONNREFUSED);
        EXPECT_NE(g_own->state, ThreadState::BLOCKED);
    });
}

// An undone hand-over takes the system's writers back to the console before, and leaves this one where its
// task's output is.
TEST_F(ConsoleOwnTask, a_writer_to_its_own_output_stays_through_an_undone_hand_over)
{
    run_isolated([]() {
        ASSERT_NO_FATAL_FAILURE(stage_shared_endpoint());
        Endpoint* const next = endpoint();
        next->handout_holders = 1;
        Thread* const own = seat_pool(3, PRIO_MEMBER);
        attach_caps(own, KICKOS_SEAM_CAP_WIDTH);
        join_task(own, task(3));
        ASSERT_NO_FATAL_FAILURE(give_stdout(own, next));
        Thread* const other = seat_pool(4, PRIO_OTHER);
        attach_caps(other, KICKOS_SEAM_CAP_WIDTH);
        join_task(other, task(4));
        Thread* const publisher = sched::current();
        IrqLock lock;
        ASSERT_TRUE(cap_console_publish(handle_of(next), lock));
        console_handover_begin();
        park_writer(own, next);
        park_writer(other, next);
        ASSERT_TRUE(console_handover_undo(publisher, nullptr));
        EXPECT_EQ(other->wait_obj, g_console);
        EXPECT_EQ(own->wait_obj, next) << "it went to the system's console";
        EXPECT_EQ(own->wait_kind, WAIT_EP_SEND);
    });
}
