// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The refusals of a send and of a call, in the order <kickos/sys.h> states them, over the real
// IPC code: a refusal leaves the receiver parked, a send to a waiting receiver is taken whatever
// its deadline, and a call, whose reply is a wait of its own, is not.

#include <string.h>

#include <kickos/cap.h>
#include <kickos/endpoint.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/sched.h>
#include <kickos/thread.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>

#include "kseam_test.h"
#include "syscall_internal.h"

using namespace kickos;
using namespace kickos::testfix;

namespace
{
    constexpr uint32_t ON_ME = 1u;
    constexpr uint8_t PRIO_CALLER = 9;
    constexpr uint8_t PRIO_RECEIVER = 5;
    constexpr uint64_t POLL = 0u;
    constexpr uint64_t PASSED = 1u;

    uint8_t g_tx[4];
    uint8_t g_rx[4];
    kos_recv_info g_info;
    uint64_t g_deadline_seen;

    class Rendezvous : public KSeam
    {
      protected:
        // The caller running, with a right to send to `ep_`.
        void SetUp() override
        {
            KSeam::SetUp();
            g_now_ns = 2u * PASSED;
            caller_ = seat_pool(0, PRIO_CALLER);
            caller_->affinity = ON_ME;
            attach_caps(caller_, KICKOS_SEAM_CAP_WIDTH);
            ep_ = endpoint();
            IrqLock lock;
            ASSERT_EQ(cap_install(caller_, handle(), CapType::CAP_ENDPOINT, CAP_SIGNAL, &cap_), 0);
            ep_->recv_holders = 1;
            sched::reschedule(nullptr, lock);
            ASSERT_EQ(sched::current(), caller_);
            memset(g_tx, 0x5A, sizeof(g_tx));
            memset(g_rx, 0, sizeof(g_rx));
        }

        int handle() const
        {
            return kernel().endpoints.handle_for(kernel().endpoints.index_of(ep_));
        }

        // A receiver parked on `ep_` as endpoint_recv_locked leaves it.
        void park_receiver(bool with_info, int slot = 1)
        {
            receiver_ = seat_pool(slot, PRIO_RECEIVER);
            receiver_->affinity = ON_ME;
            attach_caps(receiver_, KICKOS_SEAM_CAP_WIDTH);
            detach_ready(receiver_);
            IrqLock lock;
            testfix::seat_blocked(receiver_);
            receiver_->ipc.buf = reinterpret_cast<uintptr_t>(g_rx);
            receiver_->ipc.len = sizeof(g_rx);
            receiver_->ipc.badge_out = 0;
            if (with_info)
            {
                receiver_->ipc.badge_out = reinterpret_cast<uintptr_t>(&g_info);
            }
            receiver_->wait_result = WAIT_RESULT_POISON;
            receiver_->wait_kind = WAIT_EP_RECV;
            receiver_->wait_obj = ep_;
            receiver_->wait_queue = &ep_->recv_waiters;
            ep_->recv_waiters.push_back(&receiver_->link);
        }

        // Every reply capability the receiver may hold, taken.
        void fill_the_reply_bound()
        {
            IrqLock lock;
            uint32_t cap = KCAP_INVALID;
            while (cap_can_take_reply(receiver_))
            {
                ASSERT_EQ(cap_install_reply(receiver_, caller_, &cap), 0);
            }
        }

        int32_t send(uint64_t deadline)
        {
            return endpoint_send(cap_, reinterpret_cast<uintptr_t>(g_tx), sizeof(g_tx), deadline);
        }

        int32_t call(uint64_t deadline)
        {
            return endpoint_call(cap_, reinterpret_cast<uintptr_t>(g_tx), sizeof(g_tx),
                                 sizeof(g_tx), deadline);
        }

        void expect_receiver_untouched()
        {
            EXPECT_EQ(receiver_->state, ThreadState::BLOCKED) << "a refusal woke the receiver";
            EXPECT_EQ(receiver_->wait_queue, &ep_->recv_waiters) << "or took it off its queue";
        }

        Thread* caller_ = nullptr;
        Thread* receiver_ = nullptr;
        Endpoint* ep_ = nullptr;
        uint32_t cap_ = KCAP_INVALID;
    };

    Thread* g_server;
    uint8_t g_server_prio;

    void see_the_server(Thread* parked)
    {
        g_server_prio = g_server->prio;
        IrqLock lock;
        thread_abort_park(parked, -KOS_ETIMEDOUT, lock);
    }

    void time_out(Thread* parked)
    {
        g_deadline_seen = parked->deadline_ns;
        IrqLock lock;
        thread_abort_park(parked, -KOS_ETIMEDOUT, lock);
    }
}

TEST_F(Rendezvous, a_send_to_a_waiting_receiver_is_taken_whatever_its_deadline)
{
    int slot = 1;
    for (uint64_t const deadline : {POLL, PASSED})
    {
        ASSERT_NO_FATAL_FAILURE(park_receiver(true, slot));
        slot++;
        EXPECT_EQ(send(deadline), static_cast<int32_t>(sizeof(g_tx)));
        EXPECT_EQ(receiver_->wait_result, static_cast<intptr_t>(sizeof(g_tx)));
        EXPECT_EQ(g_rx[0], 0x5A);
        EXPECT_EQ(g_info.reply_cap, KOS_CAP_NONE) << "a send leaves nothing to answer";
    }
}

TEST_F(Rendezvous, a_send_no_receiver_waits_for_answers_its_deadline)
{
    EXPECT_EQ(send(POLL), -KOS_EAGAIN);
    EXPECT_EQ(send(PASSED), -KOS_ETIMEDOUT);
}

// The receiver without metadata could take no call: the deadline is asked first.
TEST_F(Rendezvous, a_call_answers_its_deadline_ahead_of_what_the_receiver_lacks)
{
    ASSERT_NO_FATAL_FAILURE(park_receiver(false));
    EXPECT_EQ(call(POLL), -KOS_EAGAIN);
    EXPECT_EQ(call(PASSED), -KOS_ETIMEDOUT);
    expect_receiver_untouched();
}

TEST_F(Rendezvous, a_call_to_a_receiver_without_metadata_is_refused_ahead_of_its_reply_bound)
{
    ASSERT_NO_FATAL_FAILURE(park_receiver(false));
    ASSERT_NO_FATAL_FAILURE(fill_the_reply_bound());
    EXPECT_EQ(call(KOS_LIMIT_NONE), -KOS_ENOTSUP);
    expect_receiver_untouched();
    receiver_->ipc.badge_out = reinterpret_cast<uintptr_t>(&g_info);
    EXPECT_EQ(call(KOS_LIMIT_NONE), -KOS_EMFILE);
    expect_receiver_untouched();
}

TEST_F(Rendezvous, an_endpoint_dead_for_good_refuses_ahead_of_the_deadline)
{
    ep_->recv_holders = 0;
    EXPECT_EQ(send(POLL), -KOS_ECONNREFUSED);
    EXPECT_EQ(call(POLL), -KOS_ECONNREFUSED);
}

// A caller waits for the server's answer and lends to it from the queue; a sender waits for no one
// in particular.
TEST_F(Rendezvous, a_parked_call_lends_to_the_server_and_a_parked_send_does_not)
{
    Thread* const server = seat_pool(1, PRIO_RECEIVER);
    server->affinity = ON_ME;
    {
        IrqLock lock;
        endpoint_server_set(ep_, server);
    }
    g_server = server;
    wake_next_park(see_the_server);
    EXPECT_EQ(send(KOS_LIMIT_NONE), -KOS_ETIMEDOUT);
    EXPECT_EQ(g_server_prio, PRIO_RECEIVER) << "a send raised a busy server";

    wake_next_park(see_the_server);
    EXPECT_EQ(call(KOS_LIMIT_NONE), -KOS_ETIMEDOUT);
    EXPECT_EQ(g_server_prio, PRIO_CALLER) << "a call left its server where it was";
}

// Both parks of a call, and a send's, carry the deadline to the timer.
TEST_F(Rendezvous, every_park_arms_its_deadline)
{
    constexpr uint64_t SOON_NS = 1000000u;
    wake_next_park(time_out);
    g_deadline_seen = 0;
    EXPECT_EQ(send(deadline_in(SOON_NS)), -KOS_ETIMEDOUT);
    EXPECT_NE(g_deadline_seen, 0u) << "a parked send waits for ever";

    wake_next_park(time_out);
    g_deadline_seen = 0;
    caller_->deadline_ns = 0;
    EXPECT_EQ(call(deadline_in(SOON_NS)), -KOS_ETIMEDOUT);
    EXPECT_NE(g_deadline_seen, 0u) << "a call no receiver took waits for ever";

    ASSERT_NO_FATAL_FAILURE(park_receiver(true));
    wake_next_park(time_out);
    g_deadline_seen = 0;
    caller_->deadline_ns = 0;
    EXPECT_EQ(call(deadline_in(SOON_NS)), -KOS_ETIMEDOUT);
    EXPECT_NE(g_deadline_seen, 0u) << "a call its receiver holds waits for ever";
    EXPECT_EQ(caller_->call_state, CALL_NONE);
}
