// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What a receive answers and what it writes in its struct kos_recv: a message, bits, both, neither,
// and which of the two ends hears of a buffer that is refused. Over the real IPC and notification
// code, at one core and at two.

#include <string.h>

#include <kickos/cap.h>
#include <kickos/endpoint.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/notify.h>
#include <kickos/sched.h>
#include <kickos/sync.h>
#include <kickos/thread.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>

#include "ipc_seam.h"
#include "kseam_test.h"
#include "recv_form.h"
#include "syscall_internal.h"

using namespace kickos;
using namespace kickos::testfix;

static_assert(ARCH_USER_STORE_CHECKED == 1, "the K-seam posture leaves kernel stores unchecked");

namespace
{
    constexpr uint8_t PRIO_SERVER = 10;
    constexpr uint8_t PRIO_CLIENT = 7;
    constexpr uint32_t BADGE = 0x51u;
    constexpr uint32_t BIT = 1u;
    constexpr uint64_t SOON_NS = 1000000u;
    constexpr size_t CLIENTS = 2;
    constexpr size_t LEN = 4;

    Thread* g_server;
    Thread* g_client[CLIENTS];
    uint32_t g_client_cap[CLIENTS];
    Endpoint* g_ep;
    uint32_t g_note;
    uint8_t g_server_buf[8];
    uint8_t g_client_buf[CLIENTS][LEN];
    struct kos_recv g_recv;
    int32_t g_said[CLIENTS];
    // Whether the server was still parked in its receive once a client had been answered.
    bool g_server_waited_on;

    void seat_here([[maybe_unused]] Thread* t)
    {
#if KICKOS_KERNEL_CORES > 1
        t->affinity = 1u;
#endif
    }

    class Receive : public KSeam
    {
      protected:
        // The server running, with a right to receive on g_ep and to wait on g_note; each client
        // with a badged right to send.
        void SetUp() override
        {
            KSeam::SetUp();
            clear_refusals();
            g_server = seat_pool(0, PRIO_SERVER);
            seat_here(g_server);
            attach_caps(g_server, KICKOS_SEAM_CAP_WIDTH);
            g_ep = endpoint();
            g_ep->recv_holders = 1;
            g_ep->handout_holders = 1;
            int const obj = kernel().endpoints.handle_for(kernel().endpoints.index_of(g_ep));
            uint32_t ep_cap = KCAP_INVALID;
            {
                IrqLock lock;
                ASSERT_EQ(cap_install(g_server, obj, CapType::CAP_ENDPOINT, CAP_WAIT, &ep_cap), 0);
            }
            for (size_t i = 0; i < CLIENTS; i++)
            {
                g_client[i] = seat_pool(static_cast<int>(1u + i), PRIO_CLIENT);
                seat_here(g_client[i]);
                attach_caps(g_client[i], KICKOS_SEAM_CAP_WIDTH);
                IrqLock lock;
                ASSERT_EQ(cap_install_copy(g_client[i], obj, CapType::CAP_ENDPOINT, CAP_SIGNAL,
                                           BADGE + static_cast<uint32_t>(i), &g_client_cap[i]),
                          0);
                memset(g_client_buf[i], 0x11 * static_cast<int>(1u + i), LEN);
                g_said[i] = INT32_MIN;
            }
            {
                IrqLock lock;
                sched::reschedule(nullptr, lock);
            }
            ASSERT_EQ(sched::current(), g_server);
            ASSERT_EQ(notify_create(g_server, &g_note), 0);
            memset(g_server_buf, 0, sizeof(g_server_buf));
            g_recv = recv_on(ep_cap, KOS_NEVER);
            in_before_ = g_recv;
            g_server_waited_on = false;
        }

        void TearDown() override
        {
            clear_refusals();
        }

        static void clear_refusals()
        {
            g_ipc_seam_refuse_rw = 0;
            g_ipc_seam_refuse_write = 0;
            g_ipc_seam_refuse_read = 0;
            g_ipc_seam_refuse_write_from_copy = 0;
            g_ipc_seam_refuse_store = 0;
        }

        // Client `i` waits on the endpoint already, with a send or a call of `len` bytes.
        void queue(size_t i, bool call, size_t len = LEN)
        {
            Thread* const t = g_client[i];
            IrqLock lock;
            park_plain_sender(t, g_ep);
            t->ipc.buf = reinterpret_cast<uintptr_t>(g_client_buf[i]);
            t->ipc.len = len;
            t->ipc.badge = BADGE + static_cast<uint32_t>(i);
            if (call)
            {
                t->call_id += REPLY_CALL_STEP;
                t->call_rx_cap = LEN;
                t->call_state = CALL_SEND_WAIT;
            }
        }

        void accept_the_bit()
        {
            g_recv.event = {g_note, BIT};
        }

        int32_t receive(kos_reply_t reply_to = KOS_REPLY_NONE, size_t reply_len = 0u)
        {
            in_before_ = g_recv;
            return reply_recv(reply_to, g_server_buf, reply_len, sizeof(g_server_buf), &g_recv);
        }

        void expect_in_half_unwritten()
        {
            EXPECT_EQ(memcmp(&g_recv, &in_before_, RECV_OUT_AT), 0) << "the kernel wrote the IN half";
        }

        void expect_message(size_t i, size_t len, kos_reply_t reply_to, uint32_t bits)
        {
            EXPECT_EQ(g_recv.message, 1u);
            EXPECT_EQ(g_recv.len, len);
            EXPECT_EQ(g_recv.badge, BADGE + static_cast<uint32_t>(i));
            EXPECT_EQ(g_recv.reply_to, reply_to);
            EXPECT_EQ(g_recv.bits, bits);
            EXPECT_EQ(memcmp(g_server_buf, g_client_buf[i], len), 0);
            expect_in_half_unwritten();
        }

        void expect_no_message(uint32_t bits)
        {
            EXPECT_EQ(g_recv.message, 0u);
            EXPECT_EQ(g_recv.len, 0u);
            EXPECT_EQ(g_recv.badge, KOS_BADGE_NONE);
            EXPECT_EQ(g_recv.reply_to, KOS_REPLY_NONE);
            EXPECT_EQ(g_recv.bits, bits);
            expect_in_half_unwritten();
        }

        void expect_waits_to_send(size_t i)
        {
            EXPECT_EQ(g_client[i]->state, ThreadState::BLOCKED);
            EXPECT_EQ(g_client[i]->wait_kind, WAIT_EP_SEND);
            EXPECT_EQ(g_client[i]->wait_result, WAIT_RESULT_POISON);
        }

      private:
        struct kos_recv in_before_;
    };

    // Client `i` runs in place of the parked server and sends `len` bytes from `buf`.
    void send_from(size_t i, void const* buf, size_t len, uint64_t until = KOS_LIMIT_NONE)
    {
        kernel().current(core_at(0)) = g_client[i];
        g_said[i] = endpoint_send(g_client_cap[i], reinterpret_cast<uintptr_t>(buf), len, until);
        kernel().current(core_at(0)) = g_server;
    }

    void send_now(size_t i, size_t len = LEN)
    {
        send_from(i, g_client_buf[i], len);
    }

    bool server_waits()
    {
        return g_server->wait_kind == WAIT_EP_RECV and g_server->state == ThreadState::BLOCKED;
    }

    void time_out(Thread* parked)
    {
        IrqLock lock;
        thread_abort_park(parked, -KOS_ETIMEDOUT, lock);
    }

    void raise_the_bit()
    {
        ASSERT_EQ(notify_signal(g_server, g_note), 0);
    }

    uint32_t pending()
    {
        return pending_on(g_server, g_note);
    }

    uintptr_t at(void const* p)
    {
        return reinterpret_cast<uintptr_t>(p);
    }
}

// --- what came ------------------------------------------------------------------------------

TEST_F(Receive, a_message_that_waited_is_told_whole)
{
    queue(0, false);
    EXPECT_EQ(receive(), 0);
    expect_message(0, LEN, KOS_REPLY_NONE, 0u);
    EXPECT_EQ(g_client[0]->wait_result, static_cast<intptr_t>(LEN));
}

TEST_F(Receive, a_call_that_waited_is_told_with_its_address)
{
    queue(0, true);
    EXPECT_EQ(receive(), 0);
    expect_message(0, LEN, g_client[0]->call_id, 0u);
    EXPECT_EQ(g_client[0]->wait_kind, WAIT_EP_REPLY);
}

TEST_F(Receive, a_message_to_a_waiting_server_is_told_whole)
{
    accept_the_bit();
    wake_next_park([](Thread*) { send_now(0); });
    EXPECT_EQ(receive(), 0);
    EXPECT_EQ(g_said[0], static_cast<int32_t>(LEN));
    expect_message(0, LEN, KOS_REPLY_NONE, 0u);
}

TEST_F(Receive, a_call_to_a_waiting_server_is_told_with_its_address)
{
    wake_next_park([](Thread*) {
        wake_next_park(time_out);
        kernel().current(core_at(0)) = g_client[0];
        g_said[0] = endpoint_call(g_client_cap[0], at(g_client_buf[0]), LEN, LEN, KOS_LIMIT_NONE);
        kernel().current(core_at(0)) = g_server;
    });
    EXPECT_EQ(receive(), 0);
    EXPECT_EQ(g_said[0], -KOS_ETIMEDOUT) << "fixture: the caller waited for its reply";
    expect_message(0, LEN, g_client[0]->call_id, 0u);
}

// A message of 0 bytes is a message, and not the 0 bytes of none.
TEST_F(Receive, a_message_of_no_bytes_is_a_message)
{
    queue(0, false, 0u);
    EXPECT_EQ(receive(), 0);
    expect_message(0, 0u, KOS_REPLY_NONE, 0u);
    EXPECT_EQ(g_client[0]->wait_result, 0);

    accept_the_bit();
    wake_next_park([](Thread*) { send_now(1, 0u); });
    EXPECT_EQ(receive(), 0);
    EXPECT_EQ(g_said[1], 0);
    expect_message(1, 0u, KOS_REPLY_NONE, 0u);
}

TEST_F(Receive, a_pending_bit_is_answered_alone_ahead_of_a_message)
{
    accept_the_bit();
    raise_the_bit();
    queue(0, false);
    EXPECT_EQ(receive(), 0);
    expect_no_message(BIT);
    EXPECT_EQ(pending(), 0u);
    expect_waits_to_send(0);

    EXPECT_EQ(receive(), 0) << "with the same struct, nothing restored in it";
    expect_message(0, LEN, KOS_REPLY_NONE, 0u);
}

TEST_F(Receive, a_bit_ends_a_wait_alone)
{
    accept_the_bit();
    wake_next_park([](Thread*) { raise_the_bit(); });
    EXPECT_EQ(receive(), 0);
    expect_no_message(BIT);
    EXPECT_EQ(pending(), 0u);
}

TEST_F(Receive, a_message_and_a_bit_come_together)
{
    accept_the_bit();
    wake_next_park([](Thread*) {
        send_now(0);
        raise_the_bit();
    });
    EXPECT_EQ(receive(), 0);
    expect_message(0, LEN, KOS_REPLY_NONE, BIT);
    EXPECT_EQ(pending(), 0u);
}

TEST_F(Receive, a_bit_it_does_not_accept_stays_pending)
{
    raise_the_bit();
    queue(0, false);
    EXPECT_EQ(receive(), 0);
    expect_message(0, LEN, KOS_REPLY_NONE, 0u);
    EXPECT_EQ(pending(), BIT);
}

// --- what did not come ----------------------------------------------------------------------

TEST_F(Receive, a_deadline_that_passes_tells_that_nothing_came)
{
    g_recv.until.ns = static_cast<int64_t>(deadline_in(SOON_NS));
    accept_the_bit();
    wake_next_park(time_out);
    EXPECT_EQ(receive(), -KOS_ETIMEDOUT);
    expect_no_message(0u);

    g_recv.event = {};
    wake_next_park(time_out);
    EXPECT_EQ(receive(), -KOS_ETIMEDOUT);
    expect_no_message(0u);
}

TEST_F(Receive, a_bit_raised_as_the_deadline_passes_is_answered)
{
    accept_the_bit();
    wake_next_park([](Thread* parked) {
        time_out(parked);
        raise_the_bit();
    });
    EXPECT_EQ(receive(), 0);
    expect_no_message(BIT);
    EXPECT_EQ(pending(), 0u);
}

TEST_F(Receive, a_poll_takes_what_waits_and_tells_where_nothing_does)
{
    g_recv.until = KOS_POLL;
    for (bool const accepts : {false, true})
    {
        if (accepts)
        {
            accept_the_bit();
        }
        EXPECT_EQ(receive(), -KOS_EAGAIN);
        expect_no_message(0u);
    }
    queue(0, false);
    EXPECT_EQ(receive(), 0);
    expect_message(0, LEN, KOS_REPLY_NONE, 0u);
    raise_the_bit();
    EXPECT_EQ(receive(), 0);
    expect_no_message(BIT);
}

// The server is dying: a bit goes to the one after it.
TEST_F(Receive, a_cancelled_wait_tells_that_nothing_came_and_takes_no_bit)
{
    accept_the_bit();
    wake_next_park([](Thread* parked) {
        {
            IrqLock lock;
            thread_cancel_kind(parked, CANCEL_KILL, lock);
        }
        raise_the_bit();
    });
    EXPECT_EQ(receive(), -KOS_ECANCELED);
    expect_no_message(0u);
    EXPECT_EQ(pending(), BIT) << "a bit nobody was told of is lost";
}

// --- a client's bad buffer ------------------------------------------------------------------

TEST_F(Receive, a_waiting_client_s_bad_buffer_is_told_to_it_alone)
{
    for (bool const call : {true, false})
    {
        queue(0, call);
        queue(1, false);
        g_ipc_seam_refuse_read = at(g_client_buf[0]);
        EXPECT_EQ(receive(), 0) << "the server heard of its client's buffer";
        g_ipc_seam_refuse_read = 0;
        EXPECT_EQ(g_client[0]->wait_result, -KOS_EFAULT);
        EXPECT_EQ(g_client[0]->call_state, CALL_NONE);
        expect_message(1, LEN, KOS_REPLY_NONE, 0u);
    }
}

TEST_F(Receive, a_poll_past_a_client_s_bad_buffer_finds_nothing)
{
    g_recv.until = KOS_POLL;
    accept_the_bit();
    queue(0, true);
    g_ipc_seam_refuse_read = at(g_client_buf[0]);
    EXPECT_EQ(receive(), -KOS_EAGAIN);
    EXPECT_EQ(g_client[0]->wait_result, -KOS_EFAULT);
    expect_no_message(0u);
    EXPECT_EQ(g_server->prio, PRIO_SERVER);
}

namespace
{
    constexpr uint32_t ROUNDS_MAX = 50;
    uint32_t g_rounds;

    // Client 0 on the endpoint again each time the server gives the lock up between two takes, a
    // quarter of SOON_NS later, as one that outranks the server would be.
    void call_again()
    {
        if (g_client[0]->wait_kind == WAIT_EP_SEND or g_rounds == ROUNDS_MAX)
        {
            return;
        }
        g_rounds++;
        g_now_ns += SOON_NS / 4u;
        g_client[0]->call_id += REPLY_CALL_STEP;
        IrqLock lock;
        park_plain_sender(g_client[0], g_ep);
        g_client[0]->ipc.buf = at(g_client_buf[0]);
        g_client[0]->ipc.len = LEN;
        g_client[0]->call_rx_cap = LEN;
        g_client[0]->call_state = CALL_SEND_WAIT;
        run_in_chunk_gap(call_again, 1);
    }
}

// A client that calls again and again with a buffer nobody can read holds the server in no receive
// past its deadline.
TEST_F(Receive, a_client_with_a_bad_buffer_that_calls_again_does_not_put_the_deadline_off)
{
    for (bool const accepts : {false, true})
    {
        if (accepts)
        {
            accept_the_bit();
        }
        for (bool const polls : {true, false})
        {
            int32_t want = -KOS_ETIMEDOUT;
            uint32_t most = 5u;
            g_recv.until.ns = static_cast<int64_t>(deadline_in(SOON_NS));
            if (polls)
            {
                want = -KOS_EAGAIN;
                most = 2u;
                g_recv.until = KOS_POLL;
            }
            if (g_client[0]->wait_kind != WAIT_EP_SEND)
            {
                queue(0, true);
            }
            g_rounds = 0;
            g_ipc_seam_refuse_read = at(g_client_buf[0]);
            run_in_chunk_gap(call_again, 1);
            wake_next_park(time_out);
            EXPECT_EQ(receive(), want);
            run_in_chunk_gap(nullptr, 1);
            g_ipc_seam_refuse_read = 0;
            EXPECT_LE(g_rounds, most) << "the client kept the server in its receive";
            EXPECT_GE(g_rounds, 1u) << "fixture: the client never came back";
            expect_no_message(0u);
        }
    }
}

// A receive under KOS_POLL takes one client, a refused one included.
TEST_F(Receive, a_poll_refuses_one_client_and_leaves_the_next)
{
    g_recv.until = KOS_POLL;
    queue(0, false);
    queue(1, false);
    g_ipc_seam_refuse_read = at(g_client_buf[0]);
    EXPECT_EQ(receive(), -KOS_EAGAIN);
    EXPECT_EQ(g_client[0]->wait_result, -KOS_EFAULT);
    expect_waits_to_send(1);
    EXPECT_EQ(receive(), 0);
    expect_message(1, LEN, KOS_REPLY_NONE, 0u);
}

TEST_F(Receive, a_bad_buffer_sent_to_a_waiting_server_leaves_it_waiting)
{
    accept_the_bit();
    wake_next_park([](Thread*) {
        g_ipc_seam_refuse_read = at(g_client_buf[0]);
        send_now(0);
        g_ipc_seam_refuse_read = 0;
        g_server_waited_on = server_waits();
        send_now(1);
    });
    EXPECT_EQ(receive(), 0);
    EXPECT_EQ(g_said[0], -KOS_EFAULT);
    EXPECT_TRUE(g_server_waited_on) << "a client ended its server's receive";
    EXPECT_EQ(g_said[1], static_cast<int32_t>(LEN));
    expect_message(1, LEN, KOS_REPLY_NONE, 0u);
}

// The client names the memory the server receives in, which is no copy.
TEST_F(Receive, a_client_naming_the_server_s_buffer_is_told_alone)
{
    wake_next_park([](Thread*) {
        send_from(0, g_server_buf, LEN);
        g_server_waited_on = server_waits();
        send_now(1);
    });
    EXPECT_EQ(receive(), 0);
    EXPECT_EQ(g_said[0], -KOS_EFAULT);
    EXPECT_TRUE(g_server_waited_on);
    expect_message(1, LEN, KOS_REPLY_NONE, 0u);
}

TEST_F(Receive, a_client_that_cannot_take_its_reply_is_told_alone)
{
    queue(0, true);
    ASSERT_EQ(receive(), 0);
    kos_reply_t const first = g_recv.reply_to;
    queue(1, true);
    g_ipc_seam_refuse_write = at(g_client_buf[0]);
    EXPECT_EQ(receive(first, 1u), 0) << "the server heard of its client's buffer";
    g_ipc_seam_refuse_write = 0;
    EXPECT_EQ(g_client[0]->wait_result, -KOS_EFAULT);
    expect_message(1, LEN, g_client[1]->call_id, 0u);
}

TEST_F(Receive, a_reply_alone_to_a_client_that_cannot_take_it_succeeds)
{
    queue(0, true);
    ASSERT_EQ(receive(), 0);
    g_ipc_seam_refuse_write = at(g_client_buf[0]);
    EXPECT_EQ(endpoint_reply(g_recv.reply_to, at(g_server_buf), 1u), 0);
    g_ipc_seam_refuse_write = 0;
    EXPECT_EQ(g_client[0]->wait_result, -KOS_EFAULT);
}

TEST_F(Receive, a_client_that_gave_up_before_its_reply_is_no_error)
{
    queue(0, true);
    ASSERT_EQ(receive(), 0);
    kos_reply_t const first = g_recv.reply_to;
    time_out(g_client[0]);
    queue(1, false);
    EXPECT_EQ(receive(first, 1u), 0);
    expect_message(1, LEN, KOS_REPLY_NONE, 0u);
}

namespace
{
    bool g_client_waits;
    intptr_t g_server_result;

    void see_the_client_wait(Thread* parked)
    {
        g_client_waits = parked == g_client[0] and parked->wait_kind == WAIT_EP_SEND;
        g_server_result = g_server->wait_result;
        g_ipc_seam_refuse_store = 0;
        time_out(parked);
        wake_next_park(time_out);
    }
}

// The map loaded for the client holds the server's memory read-only: neither buffer is bad. The
// client waits for the server, which takes the message under its own map.
TEST_F(Receive, a_client_whose_map_refuses_the_server_s_store_waits_for_the_server_to_take_it)
{
    for (uintptr_t const refused : {at(g_server_buf), out_of(&g_recv)})
    {
        g_client_waits = false;
        g_server_result = 0;
        static uintptr_t store;
        store = refused;
        wake_next_park([](Thread*) {
            g_ipc_seam_refuse_store = store;
            send_from(0, g_client_buf[0], LEN, 0u);
            EXPECT_EQ(g_said[0], -KOS_EAGAIN) << "a poll that would wait";
            EXPECT_TRUE(server_waits());
            wake_next_park(see_the_client_wait);
            send_now(0);
        });
        EXPECT_EQ(receive(), -KOS_ETIMEDOUT);
        EXPECT_TRUE(g_client_waits) << "the client was refused for the server's memory";
        EXPECT_EQ(g_server_result, RECV_AGAIN) << "the server was not sent to take it itself";
        expect_no_message(0u);
    }
}

namespace
{
    constexpr uint8_t PRIO_SECOND = 9;
    constexpr uint8_t PRIO_URGENT = 14;

    Thread* g_second;
    uint32_t g_second_cap;
    struct kos_recv g_second_recv;
    uint8_t g_second_buf[8];
    int32_t g_second_rc;
    int32_t g_reply_rc;
    uint8_t g_server_prio;
    uint8_t g_second_prio;
    bool g_none_parked;

    // A second receiver parked on the endpoint behind the server, and the one that received last.
    void seat_second_receiver()
    {
        g_second = seat_pool(1 + static_cast<int>(CLIENTS), PRIO_SECOND);
        seat_here(g_second);
        attach_caps(g_second, KICKOS_SEAM_CAP_WIDTH);
        IrqLock lock;
        int const obj = kernel().endpoints.handle_for(kernel().endpoints.index_of(g_ep));
        ASSERT_EQ(cap_install_copy(g_second, obj, CapType::CAP_ENDPOINT, CAP_WAIT, KCAP_BADGE_NONE,
                                   &g_second_cap),
                  0);
        detach_ready(g_second);
        seat_blocked(g_second);
        g_second->ipc.buf = at(g_second_buf);
        g_second->ipc.len = sizeof(g_second_buf);
        g_second->ipc.recv_out = out_of(&g_second_recv);
        g_second->wait_kind = WAIT_EP_RECV;
        g_second->wait_obj = g_ep;
        g_second->wait_queue = &g_ep->recv_waiters;
        g_ep->recv_waiters.push_back(&g_second->link);
        endpoint_server_set(g_ep, g_second);
    }

    // The first receiver is killed before it runs, and the second runs.
    void kill_the_first_then_run_the_second(Thread* parked)
    {
        EXPECT_EQ(parked, g_client[0]);
        g_ipc_seam_refuse_store = 0;
        g_none_parked = g_ep->recv_waiters.empty();
        g_server_prio = g_server->prio;
        g_second_prio = g_second->prio;
        if (not g_none_parked)
        {
            time_out(parked);
            return;
        }
        {
            IrqLock lock;
            thread_cancel_kind(g_server, CANCEL_KILL, lock);
        }
        EXPECT_EQ(g_second->wait_result, RECV_AGAIN);
        kernel().current(core_at(0)) = g_second;
        g_second_recv = recv_on(g_second_cap, KOS_NEVER);
        g_second_rc =
            reply_recv_bytes(KOS_REPLY_NONE, g_second_buf, 0u, sizeof(g_second_buf), &g_second_recv);
        if (g_second_recv.reply_to != KOS_REPLY_NONE)
        {
            g_reply_rc = endpoint_reply(g_second_recv.reply_to, at(g_second_buf), 1u);
        }
        kernel().current(core_at(0)) = parked;
    }

    void call_urgently(Thread*)
    {
        {
            IrqLock lock;
            g_client[0]->base_prio = PRIO_URGENT;
            sched::set_prio(g_client[0], PRIO_URGENT, lock);
        }
        g_ipc_seam_refuse_store = at(g_server_buf);
        wake_next_park(kill_the_first_then_run_the_second);
        kernel().current(core_at(0)) = g_client[0];
        g_said[0] = endpoint_call(g_client_cap[0], at(g_client_buf[0]), LEN, LEN, KOS_LIMIT_NONE);
        kernel().current(core_at(0)) = g_server;
    }

    void send_past_its_map(Thread*)
    {
        g_ipc_seam_refuse_store = at(g_server_buf);
        wake_next_park(kill_the_first_then_run_the_second);
        send_now(0);
    }

    void receive_as_the_server()
    {
        (void)reply_recv(KOS_REPLY_NONE, g_server_buf, 0u, sizeof(g_server_buf), &g_recv);
    }
}

// Two servers on one endpoint, and a client whose map refuses the first one's memory: the first is
// killed before it takes the message, which the second then takes.
TEST_F(Receive, a_send_the_first_of_two_receivers_was_sent_to_take_is_not_left_behind)
{
    ASSERT_NO_FATAL_FAILURE(seat_second_receiver());
    wake_next_park(send_past_its_map);
    run_noreturn(receive_as_the_server);
    EXPECT_TRUE(g_none_parked) << "a receiver sleeps beside a client that waits";
    EXPECT_EQ(g_second_rc, static_cast<int32_t>(LEN));
    EXPECT_EQ(memcmp(g_second_buf, g_client_buf[0], LEN), 0);
    EXPECT_EQ(g_said[0], static_cast<int32_t>(LEN));
}

// The same with a call, lent until then to the receiver woken first and not to the one that received
// last.
TEST_F(Receive, a_call_the_first_of_two_receivers_was_sent_to_take_is_not_left_behind)
{
    ASSERT_NO_FATAL_FAILURE(seat_second_receiver());
    wake_next_park(call_urgently);
    run_noreturn(receive_as_the_server);
    EXPECT_TRUE(g_none_parked) << "a receiver sleeps beside a client that waits";
    EXPECT_EQ(g_server_prio, PRIO_URGENT);
    EXPECT_EQ(g_second_prio, PRIO_SECOND);
    EXPECT_EQ(g_second_rc, static_cast<int32_t>(LEN));
    EXPECT_EQ(g_reply_rc, 0);
    EXPECT_EQ(g_said[0], 1);
}

// --- the server's own ------------------------------------------------------------------------

TEST_F(Receive, a_bad_struct_does_nothing)
{
    queue(0, false);
    g_ipc_seam_refuse_rw = at(&g_recv);
    EXPECT_EQ(receive(), -KOS_EFAULT);
    expect_waits_to_send(0);
}

TEST_F(Receive, a_bad_buffer_is_told_and_leaves_the_client_waiting)
{
    accept_the_bit();
    raise_the_bit();
    queue(0, false);
    g_ipc_seam_refuse_rw = at(g_server_buf);
    EXPECT_EQ(receive(), -KOS_EFAULT);
    expect_no_message(0u);
    expect_waits_to_send(0);
    EXPECT_EQ(pending(), BIT);
}

// The buffer, then the struct, went away since the entry: the message has nowhere to go.
TEST_F(Receive, a_server_whose_memory_went_away_is_told_and_so_is_the_client)
{
    queue(0, false);
    g_ipc_seam_refuse_write = at(g_server_buf);
    EXPECT_EQ(receive(), -KOS_EFAULT);
    expect_no_message(0u);
    EXPECT_EQ(g_client[0]->wait_result, -KOS_EFAULT);

    for (uintptr_t const gone : {at(g_server_buf), out_of(&g_recv)})
    {
        static uintptr_t refused;
        refused = gone;
        g_ipc_seam_refuse_write = 0;
        wake_next_park([](Thread*) {
            g_ipc_seam_refuse_write = refused;
            send_now(1);
        });
        EXPECT_EQ(receive(), -KOS_EFAULT);
        EXPECT_EQ(g_said[1], -KOS_EFAULT);
    }
}

TEST_F(Receive, a_bit_that_cannot_be_told_beside_a_message_stays_pending)
{
    accept_the_bit();
    wake_next_park([](Thread*) {
        send_now(0);
        raise_the_bit();
        g_ipc_seam_refuse_write = at(&g_recv.bits);
    });
    EXPECT_EQ(receive(), 0) << "the message was dropped";
    expect_message(0, LEN, KOS_REPLY_NONE, 0u);
    EXPECT_EQ(pending(), BIT);
}
