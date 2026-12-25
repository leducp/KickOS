// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A thread of the task serving the published console holds no stdout: the REAL kernel/syscall/
// cap.cc resolves none for it, and the REAL
// kernel/init/console.cc then refuses its line at once instead of waiting.

#include <string.h>

#include <stdio.h>

#include <kickos/cap.h>
#include <kickos/console_tx.h>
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

// Capability 0 is one entry for every thread: a task that could close it or narrow it would take the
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
