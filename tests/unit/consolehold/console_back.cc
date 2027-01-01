// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Standard output going back to the kernel console once its driver is gone for good, over the REAL
// kernel/init/console.cc, kernel/syscall/cap.cc and kernel/syscall/syscall_ipc.cc: nobody can start
// another driver and the kernel has the device, whichever of the two comes last.

#include <string>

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

#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>

#include "device_seam.h"
#include "isolated_arm.h"
#include "kseam_test.h"
#include "syscall_internal.h"

using namespace kickos;
using namespace kickos::testfix;

namespace
{
    constexpr uint8_t PRIO_WRITER = 8;
    constexpr uint8_t PRIO_BESIDE = 6;

    class ConsoleBack : public KSeam
    {
    };

    Thread* g_writer = nullptr;
    Endpoint* g_ep = nullptr;
    Task* g_driver = nullptr;
    // The writer's own capability on the console's endpoint, which can start another driver.
    uint32_t g_keeper = KCAP_INVALID;
    char g_line[4] = {'a', 'b', 'c', 'd'};

    int handle_of(Endpoint const* ep)
    {
        return kernel().endpoints.handle_for(kernel().endpoints.index_of(ep));
    }

    void stage()
    {
        deviceseam::reset();
        g_writer = seat_pool(0, PRIO_WRITER);
        attach_caps(g_writer, KICKOS_SEAM_CAP_WIDTH);
        {
            IrqLock lock;
            sched::reschedule(nullptr, lock);
        }
        ASSERT_EQ(sched::current(), g_writer);
        g_ep = endpoint();
        IrqLock lock;
        ASSERT_TRUE(obj_ref_inc(CapType::CAP_ENDPOINT, handle_of(g_ep), CAP_HANDOUT));
        ASSERT_EQ(cap_install(g_writer, handle_of(g_ep), CapType::CAP_ENDPOINT, CAP_HANDOUT, &g_keeper), 0);
        g_driver = task(0);
        ASSERT_TRUE(deviceseam::publish(g_ep, g_driver));
    }

    void driver_ends()
    {
        IrqLock lock;
        task_end(g_driver, 0, true, lock);
    }

    // The last thread of the dead driver lets go of the device, as sched::exit_current then does.
    void device_released()
    {
        deviceseam::g_window_free = true;
        IrqLock lock;
        console_on_driver_death();
        console_wake(lock, cap_console_back(lock));
    }

    void no_other_driver()
    {
        IrqLock lock;
        ASSERT_EQ(handle_close(g_writer, g_keeper, lock), 0);
    }

    // A thread parked on the console by a send of g_line, through the standard output or its own
    // capability.
    Thread* parked(int slot, bool by_stdout)
    {
        Thread* const s = seat_pool(slot, PRIO_BESIDE);
        park_plain_sender(s, g_ep);
        s->ipc.buf = reinterpret_cast<uintptr_t>(g_line);
        s->ipc.len = sizeof(g_line);
        s->sent_to_stdout = static_cast<uint8_t>(by_stdout);
        return s;
    }

    int32_t write_stdout()
    {
        return endpoint_send(KOS_CAP_STDOUT, reinterpret_cast<uintptr_t>(g_line), sizeof(g_line),
                             KOS_POLL.ns);
    }

    void expect_back(Thread* by_stdout, Thread* by_own)
    {
        EXPECT_EQ(cap_console_endpoint(), nullptr);
        EXPECT_NE(by_stdout->state, ThreadState::BLOCKED) << "a writer waits for good";
        EXPECT_EQ(by_stdout->wait_result, 0) << "its line is lost, or counted as written";
        EXPECT_EQ(by_own->wait_result, -KOS_ECONNREFUSED);
        EXPECT_EQ(write_stdout(), -KOS_EBADF) << "the next write does not go to the kernel console";
        EXPECT_EQ(kconsole_write_user(g_line, sizeof(g_line), true), 4);
        EXPECT_EQ(deviceseam::g_wire, std::string(diag::kConsoleReclaimed) + "abcd");
    }
}

// Between a driver's death and its restart the writers wait, and the endpoint keeps their place.
TEST_F(ConsoleBack, a_writer_waits_while_another_driver_can_be_started)
{
    run_isolated([]() {
        ASSERT_NO_FATAL_FAILURE(stage());
        Thread* const w = parked(1, true);
        driver_ends();
        ASSERT_EQ(deviceseam::g_reclaims, 1u) << "fixture: the console was not reclaimed";
        EXPECT_EQ(w->wait_kind, WAIT_EP_SEND);
        EXPECT_EQ(cap_console_endpoint(), g_ep);
        EXPECT_EQ(write_stdout(), -KOS_EAGAIN) << "a write does not wait for the restart";
    });
}

TEST_F(ConsoleBack, the_last_who_could_start_another_leaves_after_the_reclaim)
{
    run_isolated([]() {
        ASSERT_NO_FATAL_FAILURE(stage());
        Thread* const out = parked(1, true);
        Thread* const own = parked(2, false);
        driver_ends();
        no_other_driver();
        expect_back(out, own);
        EXPECT_EQ(kernel().endpoints.refs()[kernel().endpoints.index_of(g_ep)], 0u)
            << "standard output kept its reference";
    });
}

// Nobody can start another driver, and a thread of the dead one still holds the device: a write to the
// kernel console would be refused, so the writers wait for the device, those that come now too.
TEST_F(ConsoleBack, the_device_comes_back_last)
{
    run_isolated([]() {
        ASSERT_NO_FATAL_FAILURE(stage());
        deviceseam::g_window_free = false;
        Thread* const out = parked(1, true);
        Thread* const own = parked(2, false);
        no_other_driver();
        driver_ends();
        ASSERT_EQ(deviceseam::g_reclaims, 0u) << "fixture: the reclaim did not wait for the window";
        EXPECT_EQ(out->wait_kind, WAIT_EP_SEND) << "a writer was answered before it can write anywhere";
        EXPECT_EQ(write_stdout(), -KOS_EAGAIN) << "a write is refused for good";
        device_released();
        expect_back(out, own);
    });
}

// The console goes to another driver after all: standard output is its again.
TEST_F(ConsoleBack, a_publish_after_it_takes_standard_output_again)
{
    run_isolated([]() {
        ASSERT_NO_FATAL_FAILURE(stage());
        no_other_driver();
        driver_ends();
        ASSERT_EQ(cap_console_endpoint(), nullptr);
        Endpoint* const next = endpoint();
        ASSERT_TRUE(deviceseam::publish(next, task(1)));
        EXPECT_EQ(cap_console_endpoint(), next);
        EXPECT_EQ(kconsole_write_user(g_line, sizeof(g_line), true), -KOS_EBUSY);
        EXPECT_EQ(write_stdout(), -KOS_EAGAIN);
    });
}
