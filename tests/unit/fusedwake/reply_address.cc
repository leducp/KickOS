// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A reply address reaches the caller that waits in the very call it names, for the thread that
// answers, and no one else, over the real IPC code.

#include <string.h>

#include <kickos/cap.h>
#include <kickos/endpoint.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/reply.h>
#include <kickos/sched.h>
#include <kickos/sync.h>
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
    constexpr uint32_t ON_PEER = 2u; // an answered caller never takes the server's core
    constexpr uint8_t PRIO_SERVER = 5;
    constexpr int CALLERS = 4;

    uint8_t g_buf[CALLERS][4];

    class ReplyAddress : public KSeam
    {
      protected:
        // The server running, with a right to receive on `ep_`.
        void SetUp() override
        {
            KSeam::SetUp();
            server_ = seat_pool(0, PRIO_SERVER);
            server_->affinity = ON_ME;
            attach_caps(server_, KICKOS_SEAM_CAP_WIDTH);
            ep_ = endpoint();
            IrqLock lock;
            int const obj = kernel().endpoints.handle_for(kernel().endpoints.index_of(ep_));
            ASSERT_EQ(cap_install(server_, obj, CapType::CAP_ENDPOINT, CAP_WAIT, &cap_), 0);
            ep_->recv_holders = 1;
            sched::reschedule(nullptr, lock);
            ASSERT_EQ(sched::current(), server_);
        }

        Thread* seat_caller(int i, uint8_t prio)
        {
            Thread* const t = seat_pool(1 + i, prio);
            t->affinity = ON_PEER;
            return t;
        }

        // `t` calls, and the server takes it at once: the call's address.
        kos_reply_t take_call(Thread* t, int i)
        {
            {
                IrqLock lock;
                memset(g_buf[i], i, sizeof(g_buf[i]));
                park_plain_sender(t, ep_);
                t->call_id += REPLY_CALL_STEP;
                t->ipc.buf = reinterpret_cast<uintptr_t>(g_buf[i]);
                t->ipc.len = sizeof(g_buf[i]);
                t->call_rx_cap = sizeof(g_buf[i]);
                t->call_state = CALL_SEND_WAIT;
            }
            uint8_t request[4] = {};
            kos_reply_recv_opts opts{};
            kos_reply_recv_opts_init(&opts, cap_, 0u, KOS_NEVER);
            EXPECT_EQ(endpoint_reply_recv(KOS_REPLY_NONE, reinterpret_cast<uintptr_t>(request),
                                          kos_call_lens_pack(0, sizeof(request)),
                                          reinterpret_cast<uintptr_t>(&opts)),
                      static_cast<int32_t>(sizeof(request)));
            EXPECT_EQ(t->wait_server(), server_) << "fixture: the call was not taken";
            t->wait_result = WAIT_RESULT_POISON;
            return opts.info.reply_to;
        }

        int answer(kos_reply_t reply_to, uint8_t with)
        {
            return endpoint_reply(reply_to, reinterpret_cast<uintptr_t>(&with), 1u);
        }

        void expect_waiting(Thread* t, Thread* on)
        {
            EXPECT_EQ(t->state, ThreadState::BLOCKED);
            EXPECT_EQ(t->wait_server(), on);
            EXPECT_EQ(t->call_state, CALL_REPLY_WAIT);
            EXPECT_EQ(t->wait_result, WAIT_RESULT_POISON);
        }

        Thread* server_ = nullptr;
        Endpoint* ep_ = nullptr;
        uint32_t cap_ = KCAP_INVALID;
    };

    void time_out(Thread* t)
    {
        IrqLock lock;
        thread_abort_park(t, -KOS_ETIMEDOUT, lock);
    }
}

// Each caller kept lends its priority until it is answered, whatever the order.
TEST_F(ReplyAddress, kept_callers_are_answered_in_any_order_and_lend_until_then)
{
    constexpr uint8_t PRIO[CALLERS] = {9, 12, 7, 10};
    Thread* t[CALLERS];
    kos_reply_t kept[CALLERS];
    for (int i = 0; i < CALLERS; i++)
    {
        t[i] = seat_caller(i, PRIO[i]);
        kept[i] = take_call(t[i], i);
    }
    EXPECT_EQ(server_->prio, 12);
    struct Step
    {
        int caller;
        uint8_t left; // the server's priority once that caller is answered
    };
    for (Step const step : {Step{3, 12}, Step{1, 9}, Step{0, 7}, Step{2, PRIO_SERVER}})
    {
        int const i = step.caller;
        expect_waiting(t[i], server_);
        EXPECT_EQ(answer(kept[i], static_cast<uint8_t>(0xA0 + i)), 0);
        EXPECT_NE(t[i]->state, ThreadState::BLOCKED);
        EXPECT_EQ(t[i]->wait_result, 1);
        EXPECT_EQ(g_buf[i][0], 0xA0 + i);
        EXPECT_EQ(server_->prio, step.left) << "after caller " << i;
        EXPECT_EQ(answer(kept[i], 0u), -KOS_ESRCH) << "one call was answered twice";
    }
}

// The address of a call that timed out, beside a later call of the same thread the server keeps
// too, at each distance a counter of 8, 16 or 32 bits comes round.
TEST_F(ReplyAddress, an_address_kept_past_its_call_reaches_no_later_one)
{
    int i = 0;
    for (int const bits : {0, 8, 16, 32})
    {
        Thread* const caller = seat_caller(i, 9);
        kos_reply_t const stale = take_call(caller, i);
        time_out(caller);
        EXPECT_EQ(server_->prio, PRIO_SERVER) << "a caller that gave up still lends";
        caller->call_id += ((1ull << bits) - 1u) * REPLY_CALL_STEP;
        kos_reply_t const live = take_call(caller, i);

        EXPECT_EQ(answer(stale, 0xBAu), -KOS_ESRCH) << "after 2^" << bits << " calls";
        expect_waiting(caller, server_);
        EXPECT_EQ(server_->prio, 9);
        EXPECT_EQ(answer(live, 0x60u), 0);
        EXPECT_EQ(g_buf[i][0], 0x60u);
        i++;
    }
}

TEST_F(ReplyAddress, a_caller_waiting_on_another_server_is_not_reached)
{
    Thread* const caller = seat_caller(0, 9);
    kos_reply_t const address = take_call(caller, 0);
    Thread* const other = seat_caller(1, 3);
    {
        IrqLock lock;
        reply_donor_unpark(caller);
        reply_donor_park(other, caller);
    }
    EXPECT_EQ(answer(address, 0xBAu), -KOS_ESRCH);
    expect_waiting(caller, other);
    EXPECT_EQ(g_buf[0][0], 0u);
}

// No number a server makes up reaches the caller that waits on it, its own address excepted.
TEST_F(ReplyAddress, a_made_up_number_names_no_caller)
{
    Thread* const caller = seat_caller(0, 9);
    kos_reply_t const live = take_call(caller, 0);
    for (uint32_t const who : {0u, 0xFEu, REPLY_FAR})
    {
        EXPECT_EQ(answer((live & ~0xFFull) | who, 0xBAu), -KOS_ESRCH) << "low byte " << who;
    }
    EXPECT_EQ(answer(KOS_REPLY_NONE, 0xBAu), -KOS_ESRCH);
    EXPECT_EQ(answer(~KOS_REPLY_NONE, 0xBAu), -KOS_ESRCH);
    EXPECT_EQ(answer(live + REPLY_CALL_STEP, 0xBAu), -KOS_ESRCH);
    EXPECT_EQ(answer(server_->call_id, 0xBAu), -KOS_ESRCH) << "the server's own";
    expect_waiting(caller, server_);
    EXPECT_EQ(answer(live, 0x60u), 0);
}
