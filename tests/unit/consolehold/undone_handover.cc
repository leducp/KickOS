// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The standard output across a hand-over of the console and its undo, over the REAL
// kernel/init/console.cc, kernel/syscall/cap.cc and kernel/syscall/syscall_ipc.cc: where the
// writers parked before it and since end up, whoever had the console before.

#include <string.h>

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
#include "recv_form.h"

using namespace kickos;
using namespace kickos::testfix;

namespace
{
    constexpr uint8_t PRIO_WRITER = 8;
    constexpr uint8_t PRIO_BESIDE = 6;

    class ConsoleUndone : public KSeam
    {
    };

    Thread* g_writer = nullptr;
    Thread* g_publisher = nullptr;
    Endpoint* g_ep = nullptr;
    Task* g_driver = nullptr;
    char g_line[4] = {'a', 'b', 'c', 'd'};
    char g_taken[8] = {};

    int handle_of(Endpoint const* ep)
    {
        return kernel().endpoints.handle_for(kernel().endpoints.index_of(ep));
    }

    // An endpoint a creator holds HANDOUT on.
    Endpoint* held_endpoint()
    {
        Endpoint* const ep = endpoint();
        EXPECT_TRUE(obj_ref_inc(CapType::CAP_ENDPOINT, handle_of(ep), CAP_HANDOUT));
        return ep;
    }

    // The creator's half of a hand-over, by a thread that does not run.
    void hand_over(Endpoint* ep)
    {
        Thread* const was = sched::current();
        kernel().current(kickos_kernel_core()) = g_publisher;
        {
            IrqLock lock;
            ASSERT_TRUE(cap_console_publish(handle_of(ep), lock));
            console_handover_begin();
        }
        kernel().current(kickos_kernel_core()) = was;
    }

    void undo()
    {
        IrqLock lock;
        ASSERT_TRUE(console_handover_undo(g_publisher, nullptr));
    }

    void stage()
    {
        deviceseam::reset();
        memset(g_taken, 0, sizeof(g_taken));
        g_writer = seat_pool(0, PRIO_WRITER);
        attach_caps(g_writer, KICKOS_SEAM_CAP_WIDTH);
        {
            IrqLock lock;
            sched::reschedule(nullptr, lock);
        }
        ASSERT_EQ(sched::current(), g_writer);
        g_publisher = seat_pool(1, PRIO_BESIDE);
        detach_ready(g_publisher);
        g_ep = held_endpoint();
    }

    // The console with a driver that holds no register, which alone lets another be published.
    Endpoint* stage_live_driver()
    {
        stage();
        Endpoint* const old = held_endpoint();
        g_driver = task(0);
        EXPECT_TRUE(deviceseam::publish(old, g_driver));
        return old;
    }

    void end_driver()
    {
        IrqLock lock;
        task_end(g_driver, 0, true, lock);
    }

    // A thread parked on `ep` by a send of g_line, through the standard output or its own capability.
    Thread* parked_on(int slot, Endpoint* ep, bool by_stdout)
    {
        Thread* const s = seat_pool(slot, PRIO_BESIDE);
        park_plain_sender(s, ep);
        s->ipc.buf = reinterpret_cast<uintptr_t>(g_line);
        s->ipc.len = sizeof(g_line);
        s->sent_to_stdout = static_cast<uint8_t>(by_stdout);
        return s;
    }

    Thread* driver_receiving(int slot, Endpoint* ep)
    {
        Thread* const r = seat_pool(slot, PRIO_BESIDE);
        detach_ready(r);
        testfix::seat_blocked(r);
        r->ipc.buf = reinterpret_cast<uintptr_t>(g_taken);
        r->ipc.len = sizeof(g_taken);
        static struct kos_recv told;
        r->ipc.recv_out = out_of(&told);
        r->wait_kind = WAIT_EP_RECV;
        r->wait_obj = ep;
        r->wait_queue = &ep->recv_waiters;
        ep->recv_waiters.push_back(&r->link);
        ep->recv_holders = static_cast<uint8_t>(ep->recv_holders + 1u);
        return r;
    }

    int32_t write_stdout()
    {
        return endpoint_send(KOS_CAP_STDOUT, reinterpret_cast<uintptr_t>(g_line), sizeof(g_line),
                             KOS_LIMIT_NONE);
    }
}

// The kernel's console takes no parked writer: one that came through the standard output wakes with
// nothing taken and its next write goes to the kernel. One holding the endpoint itself stays.
TEST_F(ConsoleUndone, a_writer_waiting_for_the_driver_writes_again_to_the_kernel_s_console)
{
    run_isolated([]() {
        ASSERT_NO_FATAL_FAILURE(stage());
        hand_over(g_ep);
        Thread* const holder = parked_on(2, g_ep, false);
        wake_next_park([](Thread* parked) {
            EXPECT_EQ(parked->wait_kind, WAIT_EP_SEND);
            undo();
        });
        EXPECT_EQ(write_stdout(), 0) << "the writer sleeps on, or its line is refused";
        EXPECT_EQ(write_stdout(), -KOS_EBADF) << "standard output still names an endpoint";
        EXPECT_EQ(kconsole_write_user(g_line, sizeof(g_line), true), 4);
        EXPECT_EQ(deviceseam::g_wire, "abcd");
        EXPECT_EQ(holder->wait_kind, WAIT_EP_SEND) << "a sender of its own capability was answered";
        EXPECT_EQ(g_ep->send_waiters.head, &holder->link);
    });
}

TEST_F(ConsoleUndone, a_call_waiting_for_the_driver_is_refused)
{
    run_isolated([]() {
        ASSERT_NO_FATAL_FAILURE(stage());
        hand_over(g_ep);
        wake_next_park([](Thread*) { undo(); });
        EXPECT_EQ(endpoint_call(KOS_CAP_STDOUT, reinterpret_cast<uintptr_t>(g_line), sizeof(g_line),
                                sizeof(g_line), KOS_LIMIT_NONE),
                  -KOS_ECONNREFUSED);
    });
}

// A restarting console handed over on another endpoint and undone: standard output names the first
// again, with the writers that waited there and then those that came to the other.
TEST_F(ConsoleUndone, a_restarting_console_gets_its_endpoint_and_its_writers_back)
{
    run_isolated([]() {
        Endpoint* const old = stage_live_driver();
        end_driver();
        ASSERT_EQ(deviceseam::g_reclaims, 1u) << "fixture: the console was not reclaimed";
        Thread* const before = parked_on(2, old, true);
        hand_over(g_ep);
        Thread* const since = parked_on(3, g_ep, true);
        undo();
        EXPECT_EQ(cap_console_endpoint(), old);
        EXPECT_EQ(old->console, EP_CONSOLE_ENDED);
        EXPECT_EQ(g_ep->console, EP_CONSOLE_NONE);
        EXPECT_EQ(old->send_waiters.head, &before->link);
        EXPECT_EQ(old->send_waiters.tail, &since->link) << "the second writer was left behind";
        EXPECT_EQ(since->wait_obj, old);
        EXPECT_TRUE(g_ep->send_waiters.empty());
        EXPECT_EQ(kernel().endpoints.refs()[kernel().endpoints.index_of(g_ep)], 1u)
            << "the undone hand-over kept its reference";
    });
}

namespace
{
    constexpr uint8_t PRIO_READY = 10;
    constexpr uint8_t PRIO_CALLER = 14;

    // A caller through the standard output, waiting on the hand-over's endpoint.
    Thread* calling_stdout(int slot)
    {
        Thread* const t = seat_pool(slot, PRIO_CALLER);
        park_plain_sender(t, g_ep);
        t->sent_to_stdout = 1u;
        t->call_state = CALL_SEND_WAIT;
        return t;
    }
}

// The caller lent to the thread serving the hand-over's endpoint and, through a call of that thread,
// to the one that undoes it: moved, it lends there no more, and nobody is woken.
TEST_F(ConsoleUndone, the_thread_that_undoes_it_and_loses_a_loan_leaves_the_core)
{
    run_isolated([]() {
        (void)stage_live_driver();
        end_driver();
        hand_over(g_ep);
        Thread* const server = seat_pool(2, PRIO_BESIDE);
        testfix::seat_blocked(server);
        detach_ready(server);
        server->call_state = CALL_REPLY_WAIT;
        reply_donor_park(g_writer, server);
        endpoint_server_set(g_ep, server);
        Thread* const caller = calling_stdout(3);
        {
            IrqLock lock;
            pi_raise(server, PRIO_CALLER, lock);
        }
        ASSERT_EQ(g_writer->prio, PRIO_CALLER) << "fixture: the caller lends down the chain";
        Thread* const ready = seat_pool(4, PRIO_READY);
        undo();
        EXPECT_EQ(caller->state, ThreadState::BLOCKED);
        EXPECT_EQ(g_writer->prio, PRIO_WRITER);
        EXPECT_EQ(sched::current(), ready) << "it keeps the core below a ready thread";
    });
}

TEST_F(ConsoleUndone, a_ready_server_the_moved_caller_raises_takes_the_core)
{
    run_isolated([]() {
        Endpoint* const old = stage_live_driver();
        end_driver();
        Thread* const server = seat_pool(2, PRIO_BESIDE);
        endpoint_server_set(old, server);
        hand_over(g_ep);
        (void)calling_stdout(3);
        undo();
        EXPECT_EQ(server->prio, PRIO_CALLER);
        EXPECT_EQ(sched::current(), server);
    });
}

// The creator lets go of the first endpoint once it published the second: the writers of the first
// are no less the console's, and come ahead of those of the second.
TEST_F(ConsoleUndone, writers_of_the_console_before_wait_the_hand_over_out_and_go_first)
{
    run_isolated([]() {
        Endpoint* const old = stage_live_driver();
        end_driver();
        old->handout_holders = 0;
        uint32_t cap = KCAP_INVALID;
        ASSERT_TRUE(obj_ref_inc(CapType::CAP_ENDPOINT, handle_of(old), CAP_HANDOUT));
        ASSERT_EQ(cap_install(g_writer, handle_of(old), CapType::CAP_ENDPOINT, CAP_HANDOUT, &cap), 0);
        Thread* const first = parked_on(2, old, true);
        Thread* const second = parked_on(3, old, true);
        hand_over(g_ep);
        Thread* const since = parked_on(4, g_ep, true);
        IrqLock lock;
        ASSERT_EQ(handle_close(g_writer, cap, lock), 0);
        EXPECT_EQ(first->wait_kind, WAIT_EP_SEND) << "refused with a hand-over under way";
        EXPECT_EQ(cap_console_taken(lock), nullptr);
        EXPECT_EQ(old->console, EP_CONSOLE_NONE);
        EXPECT_EQ(g_ep->send_waiters.head, &first->link);
        EXPECT_EQ(first->link.next, &second->link);
        EXPECT_EQ(second->link.next, &since->link);
        EXPECT_EQ(since->link.next, nullptr);
    });
}

// A driver holding no register serves on through a hand-over it is no part of: once that is undone
// its receive takes what was written meanwhile, and the kernel still keeps off the device.
TEST_F(ConsoleUndone, a_live_driver_keeps_its_console)
{
    run_isolated([]() {
        Endpoint* const old = stage_live_driver();
        hand_over(g_ep);
        EXPECT_EQ(old->console, EP_CONSOLE_SERVED) << "its own senders are refused meanwhile";
        Thread* const r = driver_receiving(2, old);
        Thread* const w = parked_on(3, g_ep, true);
        undo();
        EXPECT_EQ(cap_console_endpoint(), old);
        EXPECT_TRUE(task_serves_console(g_driver));
        EXPECT_EQ(r->wait_result, 0) << "the driver was not handed the line";
        EXPECT_EQ(w->wait_result, 4);
        EXPECT_EQ(memcmp(g_taken, g_line, sizeof(g_line)), 0);
        kputs("kernel\n");
        EXPECT_EQ(deviceseam::g_wire, "") << "the kernel wrote beside a live driver";
        EXPECT_EQ(deviceseam::g_reclaims, 0u);
        end_driver();
        EXPECT_EQ(deviceseam::g_reclaims, 1u) << "its death gives the console back no more";
    });
}

// The same endpoint published again: its driver's receive is held off, then goes on.
TEST_F(ConsoleUndone, a_live_driver_published_over_on_its_own_endpoint_serves_on)
{
    run_isolated([]() {
        Endpoint* const old = stage_live_driver();
        Thread* const r = driver_receiving(2, old);
        hand_over(old);
        Thread* const w = parked_on(3, old, true);
        undo();
        EXPECT_EQ(old->console, EP_CONSOLE_SERVED);
        EXPECT_EQ(r->wait_result, 0);
        EXPECT_EQ(w->wait_result, 4);
    });
}

// The driver ends while its console is being handed on: the undo leaves the console as that death
// would have, reclaimed, and with nobody left to serve it the writers write to the kernel's.
TEST_F(ConsoleUndone, a_driver_that_ended_meanwhile_leaves_the_console_to_the_kernel)
{
    run_isolated([]() {
        Endpoint* const old = stage_live_driver();
        old->handout_holders = 0;
        hand_over(g_ep);
        Thread* const before = parked_on(2, old, true);
        Thread* const since = parked_on(3, g_ep, true);
        end_driver();
        EXPECT_EQ(deviceseam::g_reclaims, 0u) << "reclaimed while it is handed over";
        EXPECT_EQ(before->wait_kind, WAIT_EP_SEND) << "refused with a hand-over under way";
        EXPECT_FALSE(endpoint_takes_to(old, g_writer)) << "a line may go to a thread of the dead driver";
        undo();
        EXPECT_EQ(deviceseam::g_reclaims, 1u);
        EXPECT_EQ(deviceseam::g_wire, diag::kConsoleReclaimed);
        EXPECT_EQ(cap_console_endpoint(), nullptr) << "standard output still names a dead endpoint";
        EXPECT_EQ(before->wait_result, 0);
        EXPECT_EQ(since->wait_result, 0);
    });
}

// The dead driver's thread let go of the registers and still sweeps its capabilities, so its exit has
// yet to reclaim: a hand-over begun then, on another core or by a higher thread, starts from the
// reclaimed console and its undo goes back to that, not to a driver nobody will end again.
TEST_F(ConsoleUndone, a_reclaim_still_owed_is_made_before_the_hand_over)
{
    run_isolated([]() {
        Endpoint* const old = stage_live_driver();
        old->handout_holders = 0;
        Thread* const member = seat_pool(2, PRIO_WRITER + 1);
        attach_caps(member, KICKOS_SEAM_CAP_WIDTH);
        join_task(member, g_driver);
        member->task_role = TASK_ROLE_ENTRY;
        kernel().live = 3;
        {
            IrqLock lock;
            sched::reschedule(nullptr, lock);
        }
        ASSERT_EQ(sched::current(), member);
        deviceseam::g_window_free = false;
        run_in_chunk_gap([]() {
            EXPECT_EQ(deviceseam::g_reclaims, 0u) << "fixture: the reclaim is made already";
            deviceseam::g_window_free = true;
            hand_over(g_ep);
            undo();
        }, 1);
        run_exit(0);
        EXPECT_EQ(deviceseam::g_reclaims, 1u) << "the console was never reclaimed, or twice";
        EXPECT_EQ(deviceseam::g_wire, diag::kConsoleReclaimed);
        EXPECT_EQ(cap_console_endpoint(), nullptr) << "a dead driver serves the console";
        EXPECT_FALSE(endpoint_servable(old)) << "a writer would wait for good";
    });
}

// A receiver and a sender of their own capabilities both parked on the endpoint during the hand-over,
// which hands nothing to a receiver. Undone, it is an ordinary endpoint and they meet.
TEST_F(ConsoleUndone, a_receiver_and_a_sender_parked_meanwhile_meet)
{
    run_isolated([]() {
        ASSERT_NO_FATAL_FAILURE(stage());
        hand_over(g_ep);
        Thread* const r = driver_receiving(2, g_ep);
        Thread* const s = parked_on(3, g_ep, false);
        undo();
        EXPECT_EQ(r->wait_result, 0) << "the receiver sleeps on beside a sender";
        EXPECT_EQ(s->wait_result, 4);
        EXPECT_EQ(memcmp(g_taken, g_line, sizeof(g_line)), 0);
    });
}
