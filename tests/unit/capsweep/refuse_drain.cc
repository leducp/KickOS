// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Refusing many parked senders in one lock hold: an endpoint dying under its senders, and a
// receive that cannot take a call refusing the callers queued ahead of a plain send. Both drains
// run masked, so what is gated is how often they search the queue: once per refusal is
// quadratic in the senders.

#include "../common/seam_pools.h"

#include <string.h>

#include <kickos/cap.h>
#include <kickos/endpoint.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/sched.h>
#include <kickos/sync.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>

#include "kseam_test.h"
#include "syscall_internal.h"

namespace
{
    kickos::List const* g_watched = nullptr;
    uint32_t g_searches = 0;
}

// sync.cc is reached through the --wrap this suite's target links with.
extern "C" kickos::Thread* __real__ZN6kickos14wq_pop_highestERNS_4ListE(kickos::List& q);

extern "C" kickos::Thread* __wrap__ZN6kickos14wq_pop_highestERNS_4ListE(kickos::List& q)
{
    if (&q == g_watched)
    {
        g_searches++;
    }
    return __real__ZN6kickos14wq_pop_highestERNS_4ListE(q);
}

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            class RefuseDrain : public KSeam
            {
            };

            constexpr uint8_t PRIO_SERVER = 4;
            constexpr uint8_t PRIO_PLAIN = 5;
            constexpr uint8_t PRIO_CALLER = 6;
            constexpr int SENDERS = 4;

            int handle_of(Endpoint* ep)
            {
                return kernel().endpoints.handle_for(kernel().endpoints.index_of(ep));
            }

            void watch(Endpoint* ep)
            {
                g_watched = &ep->send_waiters;
                g_searches = 0;
            }
        }

        TEST_F(RefuseDrain, an_endpoint_dying_under_its_senders_refuses_them_without_a_search)
        {
            Endpoint* const ep = endpoint();
            Thread* const server = spawn(0, PRIO_SERVER);
            attach_caps(server, KICKOS_CAP_FIRST_DYNAMIC + 1);
            cap_install_at(&server->task->caps, KICKOS_CAP_FIRST_DYNAMIC, handle_of(ep), CapType::CAP_ENDPOINT,
                           CAP_WAIT, KCAP_BADGE_NONE);
            ASSERT_TRUE(obj_ref_inc(CapType::CAP_ENDPOINT, handle_of(ep), CAP_WAIT))
                << "fixture: the cap took its references";
            Thread* senders[SENDERS] = {};
            for (int i = 0; i < SENDERS; i++)
            {
                senders[i] = spawn(1 + i, PRIO_PLAIN);
                park_plain_sender(senders[i], ep);
            }
            uint32_t const wait_cap =
                (static_cast<uint32_t>(cap_slot(server->task->caps.chunks, KICKOS_CAP_FIRST_DYNAMIC)->gen)
                 << KCAP_INDEX_BITS)
                | KICKOS_CAP_FIRST_DYNAMIC;
            watch(ep);
            {
                IrqLock lock;
                EXPECT_EQ(handle_close(server, wait_cap, lock), 0);
            }
            ASSERT_FALSE(endpoint_servable(ep)) << "fixture: the endpoint died";
            for (Thread* const s : senders)
            {
                EXPECT_EQ(s->wait_result, -KOS_ECONNREFUSED);
                EXPECT_NE(s->state, ThreadState::BLOCKED);
            }
            EXPECT_EQ(g_searches, 0u) << "every sender is refused, so none is searched for";
        }

        TEST_F(RefuseDrain, a_receive_refusing_calls_searches_the_queue_once)
        {
            Thread* const r = seat_pool(0, PRIO_SERVER);
            attach_caps(r, KICKOS_SEAM_CAP_WIDTH);
            {
                IrqLock lock;
                sched::reschedule(nullptr, lock);
            }
            ASSERT_EQ(sched::current(), r);
            Endpoint* const ep = endpoint();
            uint32_t ep_cap = 0;
            {
                IrqLock lock;
                ASSERT_EQ(cap_install(r, handle_of(ep), CapType::CAP_ENDPOINT, CAP_WAIT, &ep_cap),
                          0);
            }
            ep->recv_holders = 1;
            char send_buf[4] = {'a', 'b', 'c', 'd'};
            Thread* callers[SENDERS] = {};
            for (int i = 0; i < SENDERS; i++)
            {
                callers[i] = seat_pool(1 + i, PRIO_CALLER);
                park_plain_sender(callers[i], ep);
                callers[i]->call_state = CALL_SEND_WAIT;
                callers[i]->ipc.buf = reinterpret_cast<uintptr_t>(send_buf);
                callers[i]->ipc.len = sizeof(send_buf);
            }
            // Queued last and ranked below every caller: a pop reaches it only past them all.
            Thread* const plain = seat_pool(1 + SENDERS, PRIO_PLAIN);
            park_plain_sender(plain, ep);
            plain->ipc.buf = reinterpret_cast<uintptr_t>(send_buf);
            plain->ipc.len = sizeof(send_buf);

            char recv_buf[8] = {};
            kos_reply_recv_opts opts{};
            kos_reply_recv_opts_init(&opts, ep_cap, KOS_RECV_NO_INFO, KOS_NEVER);
            watch(ep);
            int32_t const n =
                endpoint_reply_recv(KOS_REPLY_NONE, reinterpret_cast<uintptr_t>(recv_buf),
                                    kos_call_lens_pack(0, sizeof(recv_buf)),
                                    reinterpret_cast<uintptr_t>(&opts));

            EXPECT_EQ(n, static_cast<int32_t>(sizeof(send_buf))) << "the plain send was taken";
            EXPECT_EQ(memcmp(recv_buf, send_buf, sizeof(send_buf)), 0);
            EXPECT_EQ(plain->wait_result, static_cast<intptr_t>(sizeof(send_buf)));
            for (Thread* const c : callers)
            {
                EXPECT_EQ(c->wait_result, -KOS_ENOTSUP);
                EXPECT_EQ(c->call_state, CALL_NONE);
                EXPECT_NE(c->state, ThreadState::BLOCKED);
            }
            EXPECT_TRUE(ep->send_waiters.empty());
            EXPECT_EQ(r->prio, PRIO_SERVER) << "the refused callers still lend the receiver";
            EXPECT_EQ(g_searches, 1u) << "the queue is searched again for every refused caller";
        }
    }
}
