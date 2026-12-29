// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The record of a fault whose thread's end ends the console's driver too, over the REAL
// kernel/init/console.cc, kernel/syscall/syscall_ipc.cc, kernel/task/task.cc and
// kernel/sched/sched.cc: a driver that waits is not handed it, and the reclaim writes it, once,
// whether the thread created the driver, a task further up, or shares a task with one that did.

#include <string.h>

#include <string>

#include <kickos/arch/arch.h>
#include <kickos/cap.h>
#include <kickos/console_tx.h>
#include <kickos/diag.h>
#include <kickos/endpoint.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/notify.h>
#include <kickos/sched.h>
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

namespace consoleleaves
{
    extern void (*g_at_shutdown)(void);
}

namespace
{
    constexpr uint8_t PRIO = 6;
    constexpr int SLOT_BYSTANDER = 0;
    constexpr int SLOT_TOP = 1;
    constexpr int SLOT_CREATOR = 2;
    constexpr int SLOT_BESIDE = 3;
    constexpr int SLOT_DRIVER = 4;

    std::string const RECORD = "\n=== RECORD\n  PC=0x100\n";

    class ConsoleEnding : public KSeam
    {
    };

    Endpoint* g_ep = nullptr;
    Task* g_driver_task = nullptr;
    Thread* g_driver = nullptr;
    char g_taken[128] = {};

    // The ring whose storage holds the records once a publish disarms it, its device always free.
    char g_storage[256];
    int slot_free(void) { return 1; }
    void push(uint8_t b) { deviceseam::g_wire.push_back(static_cast<char>(b)); }
    void gate(void) {}
    console_tx_backend const BACKEND = {slot_free, push, gate, gate, nullptr};

    void run_as(Thread* t)
    {
        kernel().current(kickos_kernel_core()) = t;
    }

    // A task `creator` made, with one thread in pool slot `slot`.
    Thread* created_by(Thread* creator, int slot)
    {
        int err = 0;
        Task* t = nullptr;
        {
            IrqLock lock;
            t = task_held(kernel().threads.kill_tag_of(creator), &err, lock);
        }
        EXPECT_NE(t, nullptr) << err;
        Thread* const member = seat_pool(slot, PRIO);
        join_task(member, t);
        return member;
    }

    // The driver's thread parked in its receive.
    void driver_waits()
    {
        memset(g_taken, 0, sizeof(g_taken));
        detach_ready(g_driver);
        testfix::seat_blocked(g_driver);
        g_driver->ipc.buf = reinterpret_cast<uintptr_t>(g_taken);
        g_driver->ipc.len = sizeof(g_taken);
        g_driver->ipc.badge_out = 0;
        g_driver->wait_kind = WAIT_EP_RECV;
        g_driver->wait_obj = g_ep;
        g_driver->wait_queue = &g_ep->recv_waiters;
        g_ep->recv_waiters.push_back(&g_driver->link);
    }

    // A console published for a task `creator` made, whose thread holds the registers and waits.
    void stage_driver(Thread* creator)
    {
        g_driver = created_by(creator, SLOT_DRIVER);
        g_driver_task = g_driver->task;
        g_ep = endpoint();
        ASSERT_TRUE(obj_ref_inc(CapType::CAP_ENDPOINT,
                                kernel().endpoints.handle_for(kernel().endpoints.index_of(g_ep)), CAP_WAIT));
        ASSERT_TRUE(deviceseam::publish(g_ep, g_driver_task));
        deviceseam::g_window_free = false;
        driver_waits();
    }

    void stage()
    {
        deviceseam::reset();
        console_tx_init(&BACKEND, g_storage, sizeof(g_storage), -1);
        (void)seat_pool(SLOT_BYSTANDER, PRIO);
    }

    void print_record()
    {
        (void)kprintf_fault("\n=== RECORD\n");
        (void)kprintf_fault("  PC=0x%x\n", 0x100u);
        krecord_close();
    }

    void fault(Thread* t)
    {
        run_as(t);
        print_record();
        run_exit_faulted(KOS_EXIT_FAULT);
    }

    // `w`, above every other thread, parked until `t` ends.
    void watch_the_end_of(Task* t, Thread* w)
    {
        Kernel& k = kernel();
        int const i = k.notifies.alloc(w->task);
        Notification* const n = k.notifies.at(i);
        *n = Notification{};
        n->bound = w;
        k.notifies.refs()[i] = 1;
        int const obj = k.notifies.handle_for(i);
        w->notify_bound = notify_bound_store(obj);
        detach_ready(w);
        w->prio = PRIO + 4;
        w->base_prio = PRIO + 4;
        IrqLock lock;
        task_watch_arm(t, obj, 0u, KOS_TASK_ENDED, lock);
        testfix::seat_blocked(w);
        n->accept = 1u;
        w->wait_queue = nullptr;
        w->wait_kind = WAIT_NOTIFY;
        w->wait_obj = n;
        w->wait_result = WAIT_RESULT_POISON;
    }

    // Ends the system and, at the chip's shutdown, runs `check`.
    void shut_down(void (*check)())
    {
        static void (*s_check)();
        s_check = check;
        consoleleaves::g_at_shutdown = []() {
            s_check();
            fflush(nullptr);
            if (::testing::Test::HasFailure())
            {
                _exit(1);
            }
            _exit(0);
        };
        kickos_terminate(0);
        FAIL() << "the system did not end";
    }

    // The slain driver runs its exit, the last holder of the registers.
    void driver_exits()
    {
        ASSERT_EQ(g_driver->cancel_kind, CANCEL_SLAY) << "the driver was left running";
        ASSERT_EQ(deviceseam::g_wire, "") << "the kernel wrote on a device the driver holds";
        deviceseam::g_window_free = true;
        run_as(g_driver);
        run_exit(KOS_EXIT_CANCELLED);
    }

    void expect_written_by_the_reclaim()
    {
        EXPECT_STREQ(g_taken, "") << "the record went to a driver about to end";
        driver_exits();
        EXPECT_EQ(deviceseam::g_wire, RECORD + diag::kConsoleReclaimed);
        EXPECT_EQ(deviceseam::g_reclaims, 1u);
    }
}

TEST_F(ConsoleEnding, the_driver_s_creator_faults)
{
    run_isolated([]() {
        stage();
        Thread* const creator = created_by(kernel().threads.slots(), SLOT_CREATOR);
        ASSERT_NO_FATAL_FAILURE(stage_driver(creator));
        fault(creator);
        expect_written_by_the_reclaim();
    });
}

TEST_F(ConsoleEnding, a_thread_two_tasks_up_faults)
{
    run_isolated([]() {
        stage();
        Thread* const top = created_by(kernel().threads.slots(), SLOT_TOP);
        Thread* const creator = created_by(top, SLOT_CREATOR);
        ASSERT_NO_FATAL_FAILURE(stage_driver(creator));
        fault(top);
        EXPECT_STREQ(g_taken, "") << "the record went to a driver about to end";
        ASSERT_EQ(creator->cancel_kind, CANCEL_SLAY);
        run_as(creator);
        run_exit(KOS_EXIT_CANCELLED);
        expect_written_by_the_reclaim();
    });
}

// Its fault ends its task, whose other thread created the driver.
TEST_F(ConsoleEnding, a_thread_beside_the_creator_faults)
{
    run_isolated([]() {
        stage();
        Thread* const creator = created_by(kernel().threads.slots(), SLOT_CREATOR);
        Thread* const beside = seat_pool(SLOT_BESIDE, PRIO);
        join_task(beside, creator->task);
        ASSERT_NO_FATAL_FAILURE(stage_driver(creator));
        fault(beside);
        EXPECT_STREQ(g_taken, "") << "the record went to a driver about to end";
        ASSERT_EQ(creator->cancel_kind, CANCEL_SLAY);
        run_as(creator);
        run_exit(KOS_EXIT_CANCELLED);
        expect_written_by_the_reclaim();
    });
}

TEST_F(ConsoleEnding, another_thread_of_the_driver_faults)
{
    run_isolated([]() {
        stage();
        ASSERT_NO_FATAL_FAILURE(stage_driver(kernel().threads.slots()));
        Thread* const beside = seat_pool(SLOT_BESIDE, PRIO);
        join_task(beside, g_driver_task);
        fault(beside);
        expect_written_by_the_reclaim();
    });
}

// The creator is slain after its record's last line and before its exit.
TEST_F(ConsoleEnding, the_creator_is_slain_between_its_record_and_its_exit)
{
    run_isolated([]() {
        stage();
        Thread* const creator = created_by(kernel().threads.slots(), SLOT_CREATOR);
        ASSERT_NO_FATAL_FAILURE(stage_driver(creator));
        run_as(creator);
        print_record();
        kconsole_slain();
        run_exit(KOS_EXIT_CANCELLED);
        expect_written_by_the_reclaim();
    });
}

// A panic while the record waits for the driver's end writes it, once, ahead of its own lines.
TEST_F(ConsoleEnding, a_panic_before_the_driver_has_ended_writes_the_record_once)
{
    run_isolated([]() {
        stage();
        Thread* const creator = created_by(kernel().threads.slots(), SLOT_CREATOR);
        ASSERT_NO_FATAL_FAILURE(stage_driver(creator));
        fault(creator);
        run_as(kernel().threads.slots());
        kpanic_enter();
        EXPECT_EQ(deviceseam::g_wire, RECORD + KDIAG_FATAL);
    });
}

// A watcher of the task's end runs before the dying thread again: the record is already the driver's,
// so no line the watcher sends goes ahead of it.
TEST_F(ConsoleEnding, a_watcher_woken_by_the_task_s_end_finds_the_record_handed_over)
{
    run_isolated([]() {
        stage();
        Thread* const creator = created_by(kernel().threads.slots(), SLOT_CREATOR);
        ASSERT_NO_FATAL_FAILURE(stage_driver(creator));
        Thread* const other = created_by(kernel().threads.slots(), SLOT_BESIDE);
        Thread* const watcher = created_by(kernel().threads.slots(), SLOT_TOP);
        watch_the_end_of(other->task, watcher);
        static std::string seen;
        run_at_next_switch([]() { seen = g_taken; });
        fault(other);
        ASSERT_NE(watcher->state, ThreadState::BLOCKED) << "fixture: the watcher was not woken";
        EXPECT_EQ(seen, RECORD) << "the task's end was announced ahead of the record";
    });
}

// The system ends before the driver has: the record kept from it is written, and only then.
TEST_F(ConsoleEnding, a_shutdown_before_the_driver_has_ended_writes_the_record_once)
{
    run_isolated([]() {
        stage();
        Thread* const creator = created_by(kernel().threads.slots(), SLOT_CREATOR);
        ASSERT_NO_FATAL_FAILURE(stage_driver(creator));
        fault(creator);
        ASSERT_EQ(deviceseam::g_wire, "");
        run_as(kernel().threads.slots());
        shut_down([]() {
            EXPECT_EQ(deviceseam::g_wire, RECORD);
            EXPECT_EQ(deviceseam::g_reclaims, 1u);
        });
    });
}

// Handed over and never written: the same. Written: the driver keeps its device to the end.
TEST_F(ConsoleEnding, a_shutdown_writes_only_what_the_driver_has_not)
{
    for (bool const written : {false, true})
    {
        static bool s_written;
        s_written = written;
        run_isolated([]() {
            stage();
            Thread* const creator = created_by(kernel().threads.slots(), SLOT_CREATOR);
            ASSERT_NO_FATAL_FAILURE(stage_driver(creator));
            fault(created_by(kernel().threads.slots(), SLOT_BESIDE));
            ASSERT_EQ(std::string(g_taken), RECORD);
            if (s_written)
            {
                IrqLock lock;
                console_held_written();
            }
            run_as(kernel().threads.slots());
            shut_down([]() {
                std::string want = RECORD;
                uint32_t reclaims = 1u;
                if (s_written)
                {
                    want = "";
                    reclaims = 0u;
                }
                EXPECT_EQ(deviceseam::g_wire, want);
                EXPECT_EQ(deviceseam::g_reclaims, reclaims) << "the device of a driver with nothing held was reset";
            });
        });
    }
}

// Another thread of the driver's task returns: the one that took the record may not have written it.
TEST_F(ConsoleEnding, a_helper_of_the_driver_that_exits_writes_nothing_for_it)
{
    run_isolated([]() {
        stage();
        Thread* const creator = created_by(kernel().threads.slots(), SLOT_CREATOR);
        ASSERT_NO_FATAL_FAILURE(stage_driver(creator));
        Thread* const helper = seat_pool(SLOT_TOP, PRIO);
        join_task(helper, g_driver_task);
        fault(created_by(kernel().threads.slots(), SLOT_BESIDE));
        ASSERT_EQ(std::string(g_taken), RECORD);
        run_as(helper);
        run_exit(0);
        run_as(creator);
        run_exit(0);
        driver_exits();
        EXPECT_EQ(deviceseam::g_wire, RECORD + diag::kConsoleReclaimed);
    });
}

// The controls: a driver that goes on is handed the record at once, and what it has written is
// not written again when it ends.
TEST_F(ConsoleEnding, a_thread_the_driver_outlives_has_its_record_handed_over_once)
{
    run_isolated([]() {
        stage();
        Thread* const creator = created_by(kernel().threads.slots(), SLOT_CREATOR);
        ASSERT_NO_FATAL_FAILURE(stage_driver(creator));
        Thread* const other = created_by(kernel().threads.slots(), SLOT_BESIDE);
        fault(other);
        EXPECT_EQ(std::string(g_taken), RECORD) << "the waiting driver was not handed the record";
        // Its next receive.
        {
            IrqLock lock;
            console_held_written();
        }
        run_as(creator);
        run_exit(0);
        driver_exits();
        EXPECT_EQ(deviceseam::g_wire, diag::kConsoleReclaimed);
    });
}

// A driver that ends by itself has written what it was handed.
TEST_F(ConsoleEnding, a_driver_that_exits_after_a_record_does_not_have_it_written_twice)
{
    run_isolated([]() {
        stage();
        Thread* const creator = created_by(kernel().threads.slots(), SLOT_CREATOR);
        ASSERT_NO_FATAL_FAILURE(stage_driver(creator));
        Thread* const other = created_by(kernel().threads.slots(), SLOT_BESIDE);
        fault(other);
        ASSERT_EQ(std::string(g_taken), RECORD);
        deviceseam::g_window_free = true;
        run_as(g_driver);
        run_exit_as(0, sched::EXIT_TASK);
        EXPECT_EQ(deviceseam::g_wire, diag::kConsoleReclaimed);
    });
}

// Its stack went wild with the record in hand: its task ends as a fault, and it wrote nothing.
TEST_F(ConsoleEnding, a_driver_with_a_wild_stack_leaves_its_record_to_the_reclaim)
{
    run_isolated([]() {
        stage();
        Thread* const creator = created_by(kernel().threads.slots(), SLOT_CREATOR);
        ASSERT_NO_FATAL_FAILURE(stage_driver(creator));
        g_driver->task_role = TASK_ROLE_ENTRY;
        fault(created_by(kernel().threads.slots(), SLOT_BESIDE));
        ASSERT_EQ(std::string(g_taken), RECORD);
        deviceseam::g_window_free = true;
        run_as(g_driver);
        ASSERT_NE(kickos_fault_contain_wild_stack(&g_driver->ctx, "\n=== CONTAINED ===\n", "SP",
                                                  0x10u),
                  nullptr);
        run_as(g_driver);
        run_noreturn([]() { kickos_thread_slay_exit(nullptr); });
        EXPECT_EQ(g_driver_task->exit_status, KOS_EXIT_FAULT);
        EXPECT_NE(deviceseam::g_wire.find(RECORD), std::string::npos) << deviceseam::g_wire;
        EXPECT_EQ(deviceseam::g_reclaims, 1u);
    });
}

// Handed the record and ended before it ran again.
TEST_F(ConsoleEnding, a_driver_ended_with_a_record_it_never_wrote_leaves_it_to_the_reclaim)
{
    run_isolated([]() {
        stage();
        Thread* const creator = created_by(kernel().threads.slots(), SLOT_CREATOR);
        ASSERT_NO_FATAL_FAILURE(stage_driver(creator));
        Thread* const other = created_by(kernel().threads.slots(), SLOT_BESIDE);
        fault(other);
        ASSERT_EQ(std::string(g_taken), RECORD);
        run_as(creator);
        run_exit(0);
        driver_exits();
        EXPECT_EQ(deviceseam::g_wire, RECORD + diag::kConsoleReclaimed);
    });
}
