// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A far call's payload is landed by its RECEIVER, out of the call slot its record holds, in
// the receive that parked it, and a far reply's by its CALLER, out of the reply slot it holds,
// in the call that parked it; the doorbell service copies neither. Every way either thread can
// leave settles what it holds: the landing answers or releases it, and an exit that never lands
// gives it back.
//
// The arm is node 1, the far side, and writes that node's half of every ring by hand. THE
// SERVICE IS DRIVEN FROM A PARK'S WAKER, which is where a doorbell lands on a parked thread;
// what the waker reads of the thread's buffer is the state the masked body left.

#include "../common/seam_pools.h"

#include <string.h>

#include <kickos/ampwindow.h>
#include <kickos/arch/arch.h>
#include <kickos/cap.h>
#include <kickos/diag.h>
#include <kickos/endpoint.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/notify.h>
#include <kickos/sched.h>
#include <kickos/sync.h>
#include <kickos/thread.h>
#include <kickos/watch.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>

#include "amp_hold_seam.h"
#include "ipc_seam.h"
#include "kseam_test.h"
#include "syscall_internal.h"

// The trap's entry point. Returns the incoming thread's context, or nullptr for a refusal.
extern "C" struct arch_context* kickos_ipc_fastpath(uint32_t* args);

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            constexpr uint32_t ME = 0;
            constexpr uint32_t PEER = 1;
            // The partition's entries: port 2 is served here, 3 and 5 by the peer.
            constexpr uint32_t PORT_SERVED = 2;
            constexpr amp::Lane SERVED = amp::lane_of(amp::Class::CALL, ME, PORT_SERVED);
            // Inside the mint width, minted by neither node.
            constexpr uint32_t PORT_UNMINTED = 7u;

            constexpr uint8_t PRIO_RECEIVER = 10;
            constexpr uint8_t PRIO_ABOVE = 20;
            constexpr uint8_t PRIO_BELOW = 5;

            constexpr uint8_t POISON = 0xEEu;
            constexpr uint8_t CALL_FILL = 0x40u;
            constexpr uint32_t CALL_LEN = 8;
            constexpr uint32_t RECV_CAP = 16;
            constexpr amp::ReplyTag PEER_TAG = {0x0A0B0C0Du, 0x00001234u};

            // The word peer `from` leaves in this node's inbox of replies as it stops.
            Atomic<uint32_t, Order::ACQUIRE | Order::RELEASE>& notice_of(uint32_t from)
            {
                return amp::ring_for(amp::Class::REPLY, ME, from).head.stopped;
            }

            // This node's rows seated the way boot does.
            void amp_reset()
            {
                for (uint32_t from = 1; from < amp::NODE_MAX; from++)
                {
                    notice_of(from).store(0u);
                }
                amp::window_init();
                amp::calls_open();
            }

            amp::Ring& call_ring()
            {
                return amp::ring_for(amp::Class::CALL, ME, PEER);
            }

            // The ring this node answers the peer into, the peer being its consumer.
            amp::Ring& answer_ring()
            {
                return amp::ring_for(amp::Class::REPLY, PEER, ME);
            }

            // The peer publishing one well-formed call on this node's port.
            void peer_calls(uint8_t fill)
            {
                amp::Ring& r = call_ring();
                uint32_t const head = r.head.v[SERVED.index].load();
                amp::Slot& s = r.slot[SERVED.base + head % SERVED.slots];
                s.port.store(PORT_SERVED);
                s.tag = PEER_TAG;
                s.len.store(CALL_LEN);
                for (uint32_t i = 0; i < CALL_LEN; i++)
                {
                    s.payload[i] = static_cast<uint8_t>(fill + i);
                }
                r.head.v[SERVED.index].store(head + 1u);
            }

            // The route of the peer's sends: its caller's, marked a send.
            constexpr amp::ReplyTag PEER_SEND_TAG = {PEER_TAG.thread, PEER_TAG.seq | amp::REPLY_SEND};

            // The peer publishing one send on this node's port.
            void peer_sends(uint8_t fill)
            {
                peer_calls(fill);
                amp::Ring& r = call_ring();
                uint32_t const at = r.head.v[SERVED.index].load() - 1u;
                r.slot[SERVED.base + at % SERVED.slots].tag = PEER_SEND_TAG;
            }

            // The doorbell's body.
            void doorbell()
            {
                kickos_amp_node_service();
            }

            bool answered_as_at(uint32_t index, amp::ReplyTag const& tag, uint32_t len,
                                uint32_t word)
            {
                amp::Slot const& s = answer_ring().slot[index % amp::RING_SLOTS];
                return s.len.load() == len and s.port.load() == amp::PORT_REPLY
                       and s.badge.load() == word and s.tag.thread == tag.thread
                       and s.tag.seq == tag.seq;
            }

            bool answered_with_at(uint32_t index, uint32_t word)
            {
                return answered_as_at(index, PEER_TAG, 0u, word);
            }

            bool answered_empty_at(uint32_t index)
            {
                return answered_with_at(index, KOS_BADGE_NONE);
            }

            bool refused_at(uint32_t index)
            {
                return answered_with_at(index, amp::REPLY_REFUSED);
            }

            // The peer's send taken by a receiver that landed `len` of it.
            bool acked_at(uint32_t index, uint32_t len)
            {
                return answered_as_at(index, PEER_SEND_TAG, len, KOS_BADGE_NONE);
            }

            bool send_refused_at(uint32_t index)
            {
                return answered_as_at(index, PEER_SEND_TAG, 0u, amp::REPLY_REFUSED);
            }

            bool faulted_at(uint32_t index, amp::ReplyTag const& tag)
            {
                return answered_as_at(index, tag, 0u, amp::REPLY_FAULTED);
            }

            // --- one receive, and what the service left behind it ------------------------
            uint8_t g_rbuf[RECV_CAP];
            uint8_t g_rbuf_at_service[RECV_CAP];
            uint32_t g_hold_at_service = 0;
            uint32_t g_tail_before = 0;
            uint32_t g_tail_at_service = 0;
            void (*g_after_service)() = nullptr;

            void poison_rbuf()
            {
                memset(g_rbuf, POISON, sizeof(g_rbuf));
                memset(g_rbuf_at_service, 0, sizeof(g_rbuf_at_service));
            }

            bool rbuf_holds_the_call(uint8_t const* buf)
            {
                for (uint32_t i = 0; i < CALL_LEN; i++)
                {
                    if (buf[i] != static_cast<uint8_t>(CALL_FILL + i))
                    {
                        return false;
                    }
                }
                for (uint32_t i = CALL_LEN; i < RECV_CAP; i++)
                {
                    if (buf[i] != POISON)
                    {
                        return false;
                    }
                }
                return true;
            }

            bool rbuf_untouched(uint8_t const* buf)
            {
                for (uint32_t i = 0; i < RECV_CAP; i++)
                {
                    if (buf[i] != POISON)
                    {
                        return false;
                    }
                }
                return true;
            }

            void call_arrives(Thread* parked)
            {
                peer_calls(CALL_FILL);
                g_tail_before = call_ring().tail.v[SERVED.index].load();
                amp::node_service(kickos::IrqLock());
                memcpy(g_rbuf_at_service, g_rbuf, sizeof(g_rbuf));
                g_hold_at_service = parked->far_hold;
                g_tail_at_service = call_ring().tail.v[SERVED.index].load();
                if (g_after_service != nullptr)
                {
                    g_after_service();
                }
            }

            class AmpHold : public KSeam
            {
              protected:
                void SetUp() override
                {
                    KSeam::SetUp();
                    amp_reset();
                    amphold::g_raises = 0;
                    amphold::g_printed.clear();
                    amphold::g_kprinted.clear();
                    amphold::g_offers = 0;
                    amphold::g_offers_again = 0;
                    amphold::g_console_full = false;
                    amphold::g_raise_mask = 0;
                    g_after_service = nullptr;
                    amphold::g_after_snapshot = nullptr;
                    amphold::g_snapshot_hooks = 0;
                    g_ipc_seam_refuse_write = 0;
                    poison_rbuf();
                }

                void TearDown() override
                {
                    g_ipc_seam_refuse_write = 0;
                    g_ipc_seam_refuse_read = 0;
                    amphold::g_after_snapshot = nullptr;
                }
            };

            // A pool thread running, with the served port bound to an endpoint it can wait on.
            Thread* seat_receiver(int slot, uint8_t prio, uint32_t* out_ep)
            {
                Thread* const r = seat_pool(slot, prio);
                attach_caps(r, KICKOS_SEAM_CAP_WIDTH);
                IrqLock lock;
                sched::reschedule(nullptr, lock);
                EXPECT_EQ(amp_port_bind_local(r, PORT_SERVED, out_ep), 0);
                return r;
            }

            int32_t receive(uint32_t ep, kos_reply_recv_opts* opts, uint32_t flags)
            {
                kos_reply_recv_opts_init(opts, ep, flags, KOS_NEVER);
                return endpoint_reply_recv(KOS_REPLY_NONE, reinterpret_cast<uintptr_t>(g_rbuf),
                                           kos_call_lens_pack(0, RECV_CAP),
                                           reinterpret_cast<uintptr_t>(opts));
            }
        }

        // The whole call side: nothing is copied under the mask, the receiver lands the bytes and
        // is handed the reply address beside them, and the slot stays the caller's record until
        // that reply, which releases it.
        TEST_F(AmpHold, a_far_call_is_landed_by_its_receiver_and_not_by_the_service)
        {
            uint32_t ep = KCAP_INVALID;
            Thread* const r = seat_receiver(1, PRIO_RECEIVER, &ep);
            ASSERT_EQ(sched::current(), r);
            wake_next_park(call_arrives);

            kos_reply_recv_opts opts{};
            int32_t const rc = receive(ep, &opts, 0);

            EXPECT_TRUE(rbuf_untouched(g_rbuf_at_service))
                << "the masked service copied the payload into the receiver's buffer";
            EXPECT_NE(g_hold_at_service, 0u) << "the service woke the receiver holding nothing";
            EXPECT_EQ(g_tail_at_service, g_tail_before) << "the service released the call slot";
            ASSERT_EQ(rc, static_cast<int32_t>(CALL_LEN));
            EXPECT_TRUE(rbuf_holds_the_call(g_rbuf));
            EXPECT_EQ(r->far_hold, 0u) << "the landing left the hold standing";
            ASSERT_NE(opts.info.reply_to, KOS_REPLY_NONE);
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), g_tail_before)
                << "the slot left the caller's record before the reply";

            ASSERT_EQ(sched::current(), r);
            uint32_t const answers = answer_ring().head.v[0].load();
            uint8_t const answer[4] = {1u, 2u, 3u, 4u};
            ASSERT_EQ(endpoint_reply(opts.info.reply_to, reinterpret_cast<uintptr_t>(answer),
                                     sizeof(answer)),
                      0);
            EXPECT_EQ(answer_ring().head.v[0].load(), answers + 1u);
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), g_tail_before + 1u)
                << "the reply held the slot";

            EXPECT_EQ(endpoint_reply(opts.info.reply_to, reinterpret_cast<uintptr_t>(answer),
                                     sizeof(answer)),
                      -KOS_ESRCH)
                << "the address survived the reply it answered";
            EXPECT_EQ(answer_ring().head.v[0].load(), answers + 1u)
                << "a second reply answered the far caller again";
        }

        TEST_F(AmpHold, a_far_call_is_cut_to_the_buffer_of_the_receiver_parked_for_it)
        {
            uint32_t ep = KCAP_INVALID;
            Thread* const r = seat_receiver(1, PRIO_RECEIVER, &ep);
            ASSERT_EQ(sched::current(), r);
            wake_next_park(call_arrives);
            kos_reply_recv_opts opts{};
            kos_reply_recv_opts_init(&opts, ep, 0, KOS_NEVER);
            EXPECT_EQ(endpoint_reply_recv(KOS_REPLY_NONE, reinterpret_cast<uintptr_t>(g_rbuf),
                                          kos_call_lens_pack(0, CALL_LEN - 1u),
                                          reinterpret_cast<uintptr_t>(&opts)),
                      static_cast<int32_t>(CALL_LEN - 1u));
            EXPECT_EQ(g_rbuf[CALL_LEN - 1u], POISON) << "the landing ran past the buffer";
            EXPECT_EQ(endpoint_reply(opts.info.reply_to, reinterpret_cast<uintptr_t>(g_rbuf), 0u), 0);
        }

        // A reply from a buffer the boundary check refuses still answers the far caller, as a
        // fault, and spends the address.
        TEST_F(AmpHold, a_far_reply_from_a_refused_buffer_answers_a_fault_and_spends_the_address)
        {
            uint32_t ep = KCAP_INVALID;
            Thread* const r = seat_receiver(1, PRIO_RECEIVER, &ep);
            ASSERT_EQ(sched::current(), r);
            wake_next_park(call_arrives);
            kos_reply_recv_opts opts{};
            ASSERT_EQ(receive(ep, &opts, 0), static_cast<int32_t>(CALL_LEN));
            ASSERT_NE(opts.info.reply_to, KOS_REPLY_NONE);

            uint32_t const answers = answer_ring().head.v[0].load();
            uint8_t const answer[4] = {1u, 2u, 3u, 4u};
            g_ipc_seam_refuse_rw = reinterpret_cast<uintptr_t>(answer);
            int const rc = endpoint_reply(opts.info.reply_to,
                                          reinterpret_cast<uintptr_t>(answer), sizeof(answer));
            g_ipc_seam_refuse_rw = 0;

            EXPECT_EQ(rc, -KOS_EFAULT);
            EXPECT_EQ(answer_ring().head.v[0].load(), answers + 1u)
                << "the far caller was left waiting on a spent address";
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), g_tail_before + 1u)
                << "the refusal held the slot";
            EXPECT_EQ(endpoint_reply(opts.info.reply_to, reinterpret_cast<uintptr_t>(answer),
                                     sizeof(answer)),
                      -KOS_ESRCH)
                << "the address outlived the refusal";
        }

        // The receiver's own buffer refuses the landing: it is told the fault, handed nothing, and
        // the far caller is answered.
        TEST_F(AmpHold, a_landing_the_receivers_buffer_refuses_answers_the_record_and_discloses_nothing)
        {
            uint32_t ep = KCAP_INVALID;
            seat_receiver(1, PRIO_RECEIVER, &ep);
            wake_next_park(call_arrives);
            uint32_t const answers = answer_ring().head.v[0].load();
            uint32_t const faults = amp::counts(ME).of[KOS_AMP_COUNT_DELIVER_FAULT].load();
            g_ipc_seam_refuse_write = reinterpret_cast<uintptr_t>(g_rbuf);

            kos_reply_recv_opts opts{};
            int32_t const rc = receive(ep, &opts, 0);
            g_ipc_seam_refuse_write = 0;

            EXPECT_EQ(g_tail_at_service, g_tail_before);
            EXPECT_EQ(rc, -KOS_EFAULT);
            EXPECT_EQ(opts.info.reply_to, KOS_REPLY_NONE);
            EXPECT_EQ(amp::counts(ME).of[KOS_AMP_COUNT_DELIVER_FAULT].load(), faults + 1u);
            ASSERT_EQ(answer_ring().head.v[0].load(), answers + 1u);
            EXPECT_TRUE(faulted_at(answers, PEER_TAG)) << "the far caller was told it was answered";
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), g_tail_before + 1u);
        }

        // A far send's landing refused is answered as a local send's copy refused: the fault, and
        // no count its sender could offer the rest again on.
        TEST_F(AmpHold, a_far_send_whose_landing_is_refused_answers_its_sender_the_fault)
        {
            uint32_t ep = KCAP_INVALID;
            seat_receiver(1, PRIO_RECEIVER, &ep);
            uint32_t const answers = answer_ring().head.v[0].load();
            peer_sends(CALL_FILL);
            doorbell();
            g_ipc_seam_refuse_write = reinterpret_cast<uintptr_t>(g_rbuf);

            kos_reply_recv_opts opts{};
            int32_t const rc = receive(ep, &opts, KOS_RECV_NO_INFO);
            g_ipc_seam_refuse_write = 0;

            EXPECT_EQ(rc, -KOS_EFAULT);
            ASSERT_EQ(answer_ring().head.v[0].load(), answers + 1u) << "the sender is unanswered";
            EXPECT_TRUE(faulted_at(answers, PEER_SEND_TAG)) << "the sender was answered a count";
        }

        // A reply whose bytes the server's buffer refuses reaches its far caller as the fault,
        // as a local caller is answered.
        TEST_F(AmpHold, a_far_reply_the_servers_buffer_refuses_answers_the_caller_the_fault)
        {
            uint32_t ep = KCAP_INVALID;
            seat_receiver(1, PRIO_RECEIVER, &ep);
            wake_next_park(call_arrives);
            kos_reply_recv_opts opts{};
            ASSERT_EQ(receive(ep, &opts, 0), static_cast<int32_t>(CALL_LEN));
            ASSERT_NE(opts.info.reply_to, KOS_REPLY_NONE);
            uint32_t const answers = answer_ring().head.v[0].load();
            uint8_t const answer[4] = {1u, 2u, 3u, 4u};
            g_ipc_seam_refuse_read = reinterpret_cast<uintptr_t>(answer);

            int const rc = endpoint_reply(opts.info.reply_to, reinterpret_cast<uintptr_t>(answer),
                                          sizeof(answer));
            g_ipc_seam_refuse_read = 0;

            EXPECT_EQ(rc, -KOS_EFAULT);
            ASSERT_EQ(answer_ring().head.v[0].load(), answers + 1u);
            EXPECT_TRUE(faulted_at(answers, PEER_TAG)) << "the far caller was answered empty";
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), g_tail_before + 1u);
        }

        namespace
        {
            bool g_receiver_parked = false;

        void refuse_the_park(Thread* parked)
        {
            g_receiver_parked = true;
            IrqLock lock;
            thread_abort_park(parked, -KOS_ETIMEDOUT, lock);
        }

        bool rbuf_holds(uint8_t fill);

        void send_arrives(Thread*)
        {
            peer_sends(0x70u);
            amp::node_service(kickos::IrqLock());
        }

        // The receiver takes one send parked, as a server's first receive does.
        void received_once(uint32_t ep)
        {
            wake_next_park(send_arrives);
            kos_reply_recv_opts opts{};
            ASSERT_EQ(receive(ep, &opts, KOS_RECV_NO_INFO), static_cast<int32_t>(CALL_LEN));
            ASSERT_TRUE(rbuf_holds(0x70u));
        }

        bool rbuf_holds(uint8_t fill)
        {
            for (uint32_t i = 0; i < CALL_LEN; i++)
            {
                if (g_rbuf[i] != static_cast<uint8_t>(fill + i))
                {
                    return false;
                }
            }
            return true;
        }
        }

        // A send that finds its receiver busy stays in its slot until that receiver comes back
        // for it, as a local send waits for a receiver; nothing is answered meanwhile, and the
        // landing answers the sender the count its receiver took, with no reply address.
        TEST_F(AmpHold, a_far_send_with_no_receiver_parked_waits_in_its_slot_for_one)
        {
            uint32_t ep = KCAP_INVALID;
            Thread* const r = seat_receiver(1, PRIO_RECEIVER, &ep);
            received_once(ep);
            ASSERT_EQ(sched::current(), r);
            uint32_t const answers = answer_ring().head.v[0].load();
            peer_sends(CALL_FILL);
            uint32_t const tail_before = call_ring().tail.v[SERVED.index].load();

            doorbell();

            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail_before)
                << "the send was dropped";
            EXPECT_EQ(answer_ring().head.v[0].load(), answers) << "the send was answered unread";

            g_receiver_parked = false;
            wake_next_park(refuse_the_park);
            kos_reply_recv_opts opts{};
            int32_t const rc = receive(ep, &opts, KOS_RECV_NO_INFO);
            EXPECT_FALSE(g_receiver_parked) << "the receiver parked beside a send waiting for it";
            ASSERT_EQ(rc, static_cast<int32_t>(CALL_LEN));
            EXPECT_TRUE(rbuf_holds_the_call(g_rbuf));
            EXPECT_EQ(r->far_hold, 0u);
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail_before + 1u)
                << "the landed send kept its slot";
            ASSERT_EQ(answer_ring().head.v[0].load(), answers + 1u) << "the sender is unanswered";
            EXPECT_TRUE(acked_at(answers, CALL_LEN));
        }

        // A send's receiver asking for metadata is handed none to reply with, and a receiver
        // taking less than the send is the count its sender is answered.
        TEST_F(AmpHold, a_far_send_landed_is_answered_its_receivers_count_and_no_reply_address)
        {
            uint32_t ep = KCAP_INVALID;
            seat_receiver(1, PRIO_RECEIVER, &ep);
            received_once(ep);
            uint32_t const answers = answer_ring().head.v[0].load();
            peer_sends(CALL_FILL);
            doorbell();

            g_receiver_parked = false;
            wake_next_park(refuse_the_park);
            constexpr uint32_t SHORT = 3u;
            kos_reply_recv_opts opts{};
            kos_reply_recv_opts_init(&opts, ep, 0u, KOS_NEVER);
            opts.info.reply_to = 0u;
            int32_t const rc = endpoint_reply_recv(KOS_REPLY_NONE, reinterpret_cast<uintptr_t>(g_rbuf),
                                                   kos_call_lens_pack(0, SHORT),
                                                   reinterpret_cast<uintptr_t>(&opts));

            EXPECT_FALSE(g_receiver_parked);
            ASSERT_EQ(rc, static_cast<int32_t>(SHORT));
            EXPECT_EQ(opts.info.reply_to, KOS_REPLY_NONE) << "a send handed its receiver a reply";
            ASSERT_EQ(answer_ring().head.v[0].load(), answers + 1u);
            EXPECT_TRUE(acked_at(answers, SHORT));
        }

        namespace
        {
            uint32_t g_call_answered = 0;
            bool g_parked_past_the_call = false;

            // A call the parked receiver cannot answer, then a send it takes.
            void unanswerable_call_then_send(Thread* parked)
            {
                uint32_t const answers = answer_ring().head.v[0].load();
                peer_calls(CALL_FILL);
                amp::node_service(kickos::IrqLock());
                g_call_answered = answer_ring().head.v[0].load() - answers;
                g_parked_past_the_call =
                    parked->state == ThreadState::BLOCKED and parked->far_hold == 0u;
                send_arrives(parked);
            }

            // The call answered `word` with its slot back, and the send behind it taken.
            void expect_call_refused_and_send_taken(uint32_t word, uint32_t answers, uint32_t tail)
            {
                ASSERT_EQ(answer_ring().head.v[0].load(), answers + 2u);
                EXPECT_TRUE(answered_with_at(answers, word)) << "the call's answer";
                EXPECT_TRUE(rbuf_holds(0x70u)) << "the receiver was handed the call";
                EXPECT_TRUE(acked_at(answers + 1u, CALL_LEN)) << "the send behind it";
                EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail + 2u);
            }
        }

        // A receiver taking no metadata answers no call: a far one is refused with the reason a
        // local one is, by a receiver still parked for the next send.
        TEST_F(AmpHold, a_far_call_reaching_an_infoless_receiver_is_refused_and_leaves_it_parked)
        {
            uint32_t ep = KCAP_INVALID;
            seat_receiver(1, PRIO_RECEIVER, &ep);
            uint32_t const answers = answer_ring().head.v[0].load();
            uint32_t const tail = call_ring().tail.v[SERVED.index].load();
            wake_next_park(unanswerable_call_then_send);

            kos_reply_recv_opts opts{};
            ASSERT_EQ(receive(ep, &opts, KOS_RECV_NO_INFO), static_cast<int32_t>(CALL_LEN));

            EXPECT_EQ(g_call_answered, 1u) << "the call was not answered as it arrived";
            EXPECT_TRUE(g_parked_past_the_call) << "the refused call took the receiver";
            expect_call_refused_and_send_taken(amp::REPLY_NO_CALLS, answers, tail);
        }

        // The same for a call held before the receive that meets it.
        TEST_F(AmpHold, a_held_far_call_an_infoless_receive_meets_is_refused_and_the_send_behind_taken)
        {
            uint32_t ep = KCAP_INVALID;
            seat_receiver(1, PRIO_RECEIVER, &ep);
            uint32_t const answers = answer_ring().head.v[0].load();
            uint32_t const tail = call_ring().tail.v[SERVED.index].load();
            peer_calls(CALL_FILL);
            peer_sends(0x70u);
            doorbell();

            wake_next_park(refuse_the_park);
            kos_reply_recv_opts opts{};
            ASSERT_EQ(receive(ep, &opts, KOS_RECV_NO_INFO), static_cast<int32_t>(CALL_LEN));

            expect_call_refused_and_send_taken(amp::REPLY_NO_CALLS, answers, tail);
        }

        namespace
        {
            // The receiver takes one far call and keeps it unanswered.
            void take_and_keep(uint32_t ep, kos_reply_t* reply_to)
            {
                wake_next_park(call_arrives);
                kos_reply_recv_opts opts{};
                ASSERT_EQ(receive(ep, &opts, 0), static_cast<int32_t>(CALL_LEN));
                ASSERT_NE(opts.info.reply_to, KOS_REPLY_NONE);
                *reply_to = opts.info.reply_to;
            }

            int answer_one(kos_reply_t reply_to)
            {
                uint8_t const answer[1] = {1u};
                return endpoint_reply(reply_to, reinterpret_cast<uintptr_t>(answer), 1u);
            }
        }

        // Several far calls kept at once, the last answered first: its slot is given back once the
        // older one's is.
        TEST_F(AmpHold, a_receiver_keeps_several_far_calls_and_answers_them_in_any_order)
        {
            static_assert(SERVED.slots >= 2u, "the lane holds two calls at once");
            uint32_t ep = KCAP_INVALID;
            seat_receiver(1, PRIO_RECEIVER, &ep);
            uint32_t const answers = answer_ring().head.v[0].load();
            uint32_t const tail = call_ring().tail.v[SERVED.index].load();
            kos_reply_t first = KOS_REPLY_NONE;
            kos_reply_t second = KOS_REPLY_NONE;
            ASSERT_NO_FATAL_FAILURE(take_and_keep(ep, &first));
            ASSERT_NO_FATAL_FAILURE(take_and_keep(ep, &second));
            ASSERT_NE(first, second);

            EXPECT_EQ(answer_one(second), 0);
            EXPECT_EQ(answer_one(second), -KOS_ESRCH) << "one call was answered twice";
            EXPECT_EQ(answer_ring().head.v[0].load(), answers + 1u);
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail);
            EXPECT_EQ(answer_one(first), 0);
            EXPECT_EQ(answer_ring().head.v[0].load(), answers + 2u);
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail + 2u);
        }

        // A far caller waits on the task whose thread took its call: a thread of another task, or a
        // number that names no record, reaches it no more than a local caller.
        TEST_F(AmpHold, a_far_call_is_answered_by_any_thread_of_the_task_that_took_it)
        {
            uint32_t ep = KCAP_INVALID;
            Thread* const r = seat_receiver(1, PRIO_RECEIVER, &ep);
            kos_reply_t kept = KOS_REPLY_NONE;
            ASSERT_NO_FATAL_FAILURE(take_and_keep(ep, &kept));
            uint32_t const answers = answer_ring().head.v[0].load();
            Thread* const other = seat_pool(2, PRIO_ABOVE);
            {
                IrqLock lock;
                sched::reschedule(nullptr, lock);
            }
            ASSERT_EQ(sched::current(), other);
            EXPECT_EQ(answer_one(kept), -KOS_ESRCH) << "a stranger answered the call";
            EXPECT_EQ(answer_ring().head.v[0].load(), answers);
            join_task(other, r->task);
            EXPECT_EQ(answer_one(kept | 0xFF00u), -KOS_ESRCH) << "no record has that index";
            EXPECT_EQ(answer_one(kept + (1ull << 32)), -KOS_ESRCH);
            EXPECT_EQ(answer_ring().head.v[0].load(), answers);
            EXPECT_EQ(answer_one(kept), 0) << "a sibling of the receiver is refused";
            EXPECT_EQ(answer_ring().head.v[0].load(), answers + 1u);
            {
                IrqLock lock;
                sched::set_prio(other, PRIO_BELOW, lock);
                sched::reschedule(nullptr, lock);
            }
            ASSERT_EQ(sched::current(), r);
            EXPECT_EQ(answer_one(kept), -KOS_ESRCH) << "one call was answered twice";
            EXPECT_EQ(answer_ring().head.v[0].load(), answers + 1u);
        }

        // The end of the thread that took a far call answers it, whoever kept its address.
        TEST_F(AmpHold, a_far_call_s_receiver_ends_and_a_sibling_answers_nobody)
        {
            uint32_t ep = KCAP_INVALID;
            Thread* const r = seat_receiver(1, PRIO_RECEIVER, &ep);
            uint32_t const answers = answer_ring().head.v[0].load();
            kos_reply_t kept = KOS_REPLY_NONE;
            ASSERT_NO_FATAL_FAILURE(take_and_keep(ep, &kept));
            Thread* const other = seat_pool(2, PRIO_ABOVE);
            join_task(other, r->task);

            r->dying = true;
            cap_teardown(r, nullptr);

            ASSERT_EQ(answer_ring().head.v[0].load(), answers + 1u);
            EXPECT_TRUE(answered_empty_at(answers));
            {
                IrqLock lock;
                sched::reschedule(nullptr, lock);
            }
            ASSERT_EQ(sched::current(), other);
            EXPECT_EQ(answer_one(kept), -KOS_ESRCH);
            EXPECT_EQ(answer_ring().head.v[0].load(), answers + 1u);
        }

        // A server that ends answers every far call it kept, empty, and gives their slots back.
        TEST_F(AmpHold, a_dying_server_answers_every_far_call_it_kept)
        {
            uint32_t ep = KCAP_INVALID;
            Thread* const r = seat_receiver(1, PRIO_RECEIVER, &ep);
            uint32_t const answers = answer_ring().head.v[0].load();
            uint32_t const tail = call_ring().tail.v[SERVED.index].load();
            kos_reply_t kept = KOS_REPLY_NONE;
            ASSERT_NO_FATAL_FAILURE(take_and_keep(ep, &kept));
            ASSERT_NO_FATAL_FAILURE(take_and_keep(ep, &kept));

            r->dying = true;
            testfix::sweep(r);

            ASSERT_EQ(answer_ring().head.v[0].load(), answers + 2u);
            EXPECT_TRUE(answered_empty_at(answers));
            EXPECT_TRUE(answered_empty_at(answers + 1u));
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail + 2u);
        }

        // Sends waiting for a receiver reach it in the order they were published.
        TEST_F(AmpHold, far_sends_waiting_for_a_receiver_reach_it_in_their_order)
        {
            uint32_t ep = KCAP_INVALID;
            seat_receiver(1, PRIO_RECEIVER, &ep);
            received_once(ep);
            // One send past the lane's width, published once the first has given its slot back.
            // The peer drains every answer, so no take waits on the reply ring's room.
            answer_ring().tail.v[0].store(answer_ring().head.v[0].load());
            for (uint32_t i = 0; i < SERVED.slots; i++)
            {
                peer_sends(static_cast<uint8_t>(0x10u * (i + 1u)));
                doorbell();
            }

            for (uint32_t i = 0; i <= SERVED.slots; i++)
            {
                answer_ring().tail.v[0].store(answer_ring().head.v[0].load());
                if (i == 1u)
                {
                    peer_sends(static_cast<uint8_t>(0x10u * (SERVED.slots + 1u)));
                    doorbell();
                }
                uint8_t const fill = static_cast<uint8_t>(0x10u * (i + 1u));
                g_receiver_parked = false;
                wake_next_park(refuse_the_park);
                kos_reply_recv_opts opts{};
                ASSERT_EQ(receive(ep, &opts, KOS_RECV_NO_INFO), static_cast<int32_t>(CALL_LEN));
                EXPECT_FALSE(g_receiver_parked);
                EXPECT_TRUE(rbuf_holds(fill)) << "send " << i << " out of order";
            }
        }

        // The last receiver leaving gives back every send that waited for it, and a send after it
        // is released at once.
        TEST_F(AmpHold, far_sends_waiting_for_a_receiver_go_back_when_the_last_receiver_leaves)
        {
            uint32_t ep = KCAP_INVALID;
            Thread* const r = seat_receiver(1, PRIO_RECEIVER, &ep);
            received_once(ep);
            peer_sends(0x10u);
            peer_sends(0x20u);
            uint32_t const tail_before = call_ring().tail.v[SERVED.index].load();
            doorbell();
            ASSERT_EQ(call_ring().tail.v[SERVED.index].load(), tail_before);

            uint32_t const answers = answer_ring().head.v[0].load();
            {
                IrqLock lock;
                ASSERT_EQ(handle_close(r, ep, lock), 0);
            }
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail_before + 2u)
                << "a send outlived every receiver of its port, holding its slot";
            ASSERT_EQ(answer_ring().head.v[0].load(), answers + 2u);
            EXPECT_TRUE(send_refused_at(answers));
            EXPECT_TRUE(send_refused_at(answers + 1u));
            peer_sends(CALL_FILL);
            doorbell();
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail_before + 3u)
                << "a port with no receiver left kept the send's slot";
        }

        namespace
        {
            void resync_under_the_hold();

            // A WAIT copy of the endpoint `src` names in s's table, in r's.
            uint32_t give_wait(Thread* s, uint32_t src, Thread* r)
            {
                IrqLock lock;
                CapEntry const* const e = cap_lookup(s, src);
                EXPECT_NE(e, nullptr);
                int const obj = e->obj;
                EXPECT_TRUE(obj_ref_inc(CapType::CAP_ENDPOINT, obj, CAP_WAIT));
                CapEntry const* const ne = cap_install_at(&r->task->caps, KICKOS_CAP_FIRST_DYNAMIC, obj,
                                                          CapType::CAP_ENDPOINT, CAP_WAIT,
                                                          KCAP_BADGE_NONE);
                return (static_cast<uint32_t>(ne->gen) << KCAP_INDEX_BITS)
                       | KICKOS_CAP_FIRST_DYNAMIC;
            }
        }

        // A port's receivers are each one of its servers: the one that received last leaving
        // gives back nothing held for the port, and the one still receiving takes every send.
        TEST_F(AmpHold, far_sends_held_for_a_port_outlive_one_of_its_two_receivers)
        {
            uint32_t ep = KCAP_INVALID;
            Thread* const first = seat_receiver(1, PRIO_RECEIVER, &ep);
            received_once(ep);
            Thread* const second = seat_pool(2, PRIO_ABOVE);
            attach_caps(second, KICKOS_SEAM_CAP_WIDTH);
            uint32_t const second_ep = give_wait(first, ep, second);
            ASSERT_EQ(sched::current(), first);
            peer_sends(0x10u);
            uint32_t const tail_before = call_ring().tail.v[SERVED.index].load();
            doorbell();

            {
                IrqLock lock;
                ASSERT_EQ(handle_close(first, ep, lock), 0);
            }
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail_before)
                << "the first receiver's exit gave back a send the second one serves";
            peer_sends(0x20u);
            doorbell();
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail_before)
                << "a send after the first receiver left was refused";

            {
                IrqLock lock;
                sched::reschedule(nullptr, lock);
            }
            ASSERT_EQ(sched::current(), second);
            for (uint8_t fill = 0x10u; fill <= 0x20u; fill = static_cast<uint8_t>(fill + 0x10u))
            {
                g_receiver_parked = false;
                wake_next_park(refuse_the_park);
                kos_reply_recv_opts opts{};
                ASSERT_EQ(receive(second_ep, &opts, KOS_RECV_NO_INFO),
                          static_cast<int32_t>(CALL_LEN));
                EXPECT_FALSE(g_receiver_parked);
                EXPECT_TRUE(rbuf_holds(fill)) << "send " << (fill >> 4) << " out of order";
            }
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail_before + 2u);
        }

        // A resynchronisation kills the records of the sends held for a port, and the room they
        // held goes to the sends after it.
        TEST_F(AmpHold, sends_held_after_resynchronisations_killed_every_earlier_one_still_wait)
        {
            uint32_t ep = KCAP_INVALID;
            seat_receiver(1, PRIO_RECEIVER, &ep);
            received_once(ep);
            // Past the held table's size: one held send per node per ring slot.
            for (uint32_t round = 0; round < 2u * amp::NODE_MAX * amp::RING_SLOTS; round++)
            {
                peer_sends(0x10u);
                doorbell();
                resync_under_the_hold();
                // The peer drains the answer the resynchronisation gave the dead send.
                answer_ring().tail.v[0].store(answer_ring().head.v[0].load());
            }
            peer_sends(CALL_FILL);
            uint32_t const tail_before = call_ring().tail.v[SERVED.index].load();
            doorbell();
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail_before)
                << "the dead records left no room to hold a later send";

            g_receiver_parked = false;
            wake_next_park(refuse_the_park);
            kos_reply_recv_opts opts{};
            ASSERT_EQ(receive(ep, &opts, KOS_RECV_NO_INFO), static_cast<int32_t>(CALL_LEN));
            EXPECT_FALSE(g_receiver_parked);
            EXPECT_TRUE(rbuf_holds_the_call(g_rbuf));
        }

        // A call that finds its receiver busy waits in its slot for that receiver, as a local
        // call waits for one, and the next receive takes it as a call it answers.
        TEST_F(AmpHold, a_far_call_with_no_receiver_parked_waits_in_its_slot_for_one)
        {
            uint32_t ep = KCAP_INVALID;
            Thread* const r = seat_receiver(1, PRIO_RECEIVER, &ep);
            ASSERT_EQ(sched::current(), r);
            uint32_t const answers = answer_ring().head.v[0].load();
            peer_calls(CALL_FILL);
            uint32_t const tail_before = call_ring().tail.v[SERVED.index].load();

            doorbell();

            EXPECT_EQ(r->far_hold, 0u) << "a running thread was handed the call";
            EXPECT_EQ(answer_ring().head.v[0].load(), answers) << "the call was answered unread";
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail_before)
                << "the call gave its slot back unread";

            g_receiver_parked = false;
            wake_next_park(refuse_the_park);
            kos_reply_recv_opts opts{};
            int32_t const rc = receive(ep, &opts, 0);
            EXPECT_FALSE(g_receiver_parked) << "the receiver parked beside a call waiting for it";
            ASSERT_EQ(rc, static_cast<int32_t>(CALL_LEN));
            EXPECT_TRUE(rbuf_holds_the_call(g_rbuf));
            ASSERT_NE(opts.info.reply_to, KOS_REPLY_NONE) << "the call reached its receiver as a send";
            uint8_t const answer[4] = {1u, 2u, 3u, 4u};
            ASSERT_EQ(endpoint_reply(opts.info.reply_to, reinterpret_cast<uintptr_t>(answer),
                                     sizeof(answer)),
                      0);
            ASSERT_EQ(answer_ring().head.v[0].load(), answers + 1u);
            amp::Slot const& back = answer_ring().slot[answers % amp::RING_SLOTS];
            EXPECT_EQ(back.len.load(), sizeof(answer));
            EXPECT_EQ(back.badge.load(), KOS_BADGE_NONE);
            EXPECT_EQ(back.payload[0], answer[0]);
            EXPECT_EQ(back.tag.seq, PEER_TAG.seq);
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail_before + 1u);
        }

        // The port's last receiver leaving refuses the call that waited for it, and a call after
        // it is refused on the spot.
        TEST_F(AmpHold, a_far_call_waiting_for_a_receiver_is_refused_when_the_last_one_leaves)
        {
            uint32_t ep = KCAP_INVALID;
            Thread* const r = seat_receiver(1, PRIO_RECEIVER, &ep);
            uint32_t const answers = answer_ring().head.v[0].load();
            peer_calls(CALL_FILL);
            uint32_t const tail_before = call_ring().tail.v[SERVED.index].load();
            doorbell();
            ASSERT_EQ(answer_ring().head.v[0].load(), answers);

            {
                IrqLock lock;
                ASSERT_EQ(handle_close(r, ep, lock), 0);
            }
            ASSERT_EQ(answer_ring().head.v[0].load(), answers + 1u)
                << "a call outlived every receiver of its port unanswered";
            EXPECT_TRUE(refused_at(answers));
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail_before + 1u);

            peer_calls(CALL_FILL);
            doorbell();
            ASSERT_EQ(answer_ring().head.v[0].load(), answers + 2u);
            EXPECT_TRUE(refused_at(answers + 1u));
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail_before + 2u);
        }

        TEST_F(AmpHold, a_seated_port_refuses_its_held_calls_only_when_wait_and_handout_are_both_gone)
        {
            uint32_t ep = KCAP_INVALID;
            Thread* const r = seat_receiver(1, PRIO_RECEIVER, &ep);
            {
                IrqLock lock;
                CapEntry const* const e = cap_lookup(r, ep);
                ASSERT_NE(e, nullptr);
                Endpoint const* const port = kernel().endpoints.resolve(cap_obj(*e));
                ASSERT_NE(port, nullptr);
                EXPECT_EQ(port->recv_holders, 1u);
                EXPECT_EQ(port->handout_holders, 1u);
            }
            uint32_t const answers = answer_ring().head.v[0].load();
            peer_calls(CALL_FILL);
            uint32_t const tail_before = call_ring().tail.v[SERVED.index].load();
            doorbell();
            ASSERT_EQ(answer_ring().head.v[0].load(), answers);

            {
                IrqLock lock;
                ASSERT_EQ(cap_narrow(r, ep, CAP_SIGNAL | CAP_TRANSFER | CAP_HANDOUT, lock), 0);
            }
            EXPECT_EQ(answer_ring().head.v[0].load(), answers) << "the call was refused while HANDOUT remained";
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail_before);

            {
                IrqLock lock;
                ASSERT_EQ(cap_narrow(r, ep, CAP_SIGNAL | CAP_TRANSFER, lock), 0);
            }
            ASSERT_EQ(answer_ring().head.v[0].load(), answers + 1u) << "the call outlived the last holder";
            EXPECT_TRUE(refused_at(answers));
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail_before + 1u);
        }

        namespace
        {
            // The peer withdrawing the call it published last, whose caller has left.
            void peer_withdraws_last()
            {
                amp::Ring& r = call_ring();
                uint32_t const at = r.head.v[SERVED.index].load() - 1u;
                r.slot[SERVED.base + at % SERVED.slots].withdrawn.store(1u);
            }
        }

        // As a local caller that leaves withdraws its request: the call goes back unanswered at
        // the peer's doorbell, and no receiver ever sees it.
        TEST_F(AmpHold, a_held_far_call_its_caller_withdraws_goes_back_unanswered)
        {
            uint32_t ep = KCAP_INVALID;
            seat_receiver(1, PRIO_RECEIVER, &ep);
            uint32_t const answers = answer_ring().head.v[0].load();
            peer_calls(CALL_FILL);
            uint32_t const tail_before = call_ring().tail.v[SERVED.index].load();
            doorbell();
            ASSERT_EQ(call_ring().tail.v[SERVED.index].load(), tail_before);

            peer_withdraws_last();
            doorbell();

            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail_before + 1u)
                << "the withdrawn call kept its slot";
            EXPECT_EQ(answer_ring().head.v[0].load(), answers) << "a withdrawn call was answered";
            g_receiver_parked = false;
            wake_next_park(refuse_the_park);
            kos_reply_recv_opts opts{};
            EXPECT_EQ(receive(ep, &opts, 0), -KOS_ETIMEDOUT);
            EXPECT_TRUE(g_receiver_parked) << "a receiver was handed a withdrawn call";
        }

        // A receive meeting a withdrawn call before the doorbell's sweep passes over it too.
        TEST_F(AmpHold, a_receive_passes_over_a_held_call_its_caller_withdrew)
        {
            uint32_t ep = KCAP_INVALID;
            seat_receiver(1, PRIO_RECEIVER, &ep);
            uint32_t const answers = answer_ring().head.v[0].load();
            peer_calls(CALL_FILL);
            uint32_t const tail_before = call_ring().tail.v[SERVED.index].load();
            doorbell();
            peer_withdraws_last();

            g_receiver_parked = false;
            wake_next_park(refuse_the_park);
            kos_reply_recv_opts opts{};
            EXPECT_EQ(receive(ep, &opts, 0), -KOS_ETIMEDOUT);
            EXPECT_TRUE(g_receiver_parked) << "a receiver was handed a withdrawn call";
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail_before + 1u);
            EXPECT_EQ(answer_ring().head.v[0].load(), answers);
        }

        TEST_F(AmpHold, a_far_call_withdrawn_before_its_take_goes_back_unanswered)
        {
            uint32_t ep = KCAP_INVALID;
            seat_receiver(1, PRIO_RECEIVER, &ep);
            uint32_t const answers = answer_ring().head.v[0].load();
            peer_calls(CALL_FILL);
            uint32_t const tail_before = call_ring().tail.v[SERVED.index].load();
            peer_withdraws_last();

            doorbell();

            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail_before + 1u);
            EXPECT_EQ(answer_ring().head.v[0].load(), answers);
            g_receiver_parked = false;
            wake_next_park(refuse_the_park);
            kos_reply_recv_opts opts{};
            EXPECT_EQ(receive(ep, &opts, 0), -KOS_ETIMEDOUT);
            EXPECT_TRUE(g_receiver_parked);
        }

        namespace
        {
            void withdrawn_after_the_delivery()
            {
                peer_withdraws_last();
                doorbell();
            }
        }

        // A call already handed to its receiver stays taken, as a local one does: the
        // withdrawal releases nothing, and the reply is published once.
        TEST_F(AmpHold, a_far_call_withdrawn_after_its_receiver_took_it_stays_taken)
        {
            uint32_t ep = KCAP_INVALID;
            seat_receiver(1, PRIO_RECEIVER, &ep);
            uint32_t const answers = answer_ring().head.v[0].load();
            g_after_service = withdrawn_after_the_delivery;
            wake_next_park(call_arrives);

            kos_reply_recv_opts opts{};
            ASSERT_EQ(receive(ep, &opts, 0), static_cast<int32_t>(CALL_LEN));
            EXPECT_TRUE(rbuf_holds_the_call(g_rbuf));
            ASSERT_NE(opts.info.reply_to, KOS_REPLY_NONE);
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), g_tail_before)
                << "the withdrawal released a slot its receiver holds";
            uint8_t const answer[1] = {0x33u};
            ASSERT_EQ(endpoint_reply(opts.info.reply_to, reinterpret_cast<uintptr_t>(answer),
                                     sizeof(answer)),
                      0);
            EXPECT_EQ(answer_ring().head.v[0].load(), answers + 1u);
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), g_tail_before + 1u);
        }

        TEST_F(AmpHold, a_far_call_to_a_port_bound_to_nothing_is_refused_and_released)
        {
            uint32_t const answers = answer_ring().head.v[0].load();
            peer_calls(CALL_FILL);
            uint32_t const tail_before = call_ring().tail.v[SERVED.index].load();

            doorbell();

            ASSERT_EQ(answer_ring().head.v[0].load(), answers + 1u)
                << "the far caller of a port nobody serves is never answered";
            EXPECT_TRUE(refused_at(answers));
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail_before + 1u)
                << "the refused call kept its slot";
        }

        TEST_F(AmpHold, a_receive_whose_info_write_is_refused_answers_the_far_caller_the_fault)
        {
            uint32_t ep = KCAP_INVALID;
            Thread* const r = seat_receiver(1, PRIO_RECEIVER, &ep);
            wake_next_park(call_arrives);
            uint32_t const answers = answer_ring().head.v[0].load();
            uint32_t const faults = amp::counts(ME).of[KOS_AMP_COUNT_DELIVER_FAULT].load();
            kos_reply_recv_opts refused{};
            g_ipc_seam_refuse_write = reinterpret_cast<uintptr_t>(&refused.info);

            int32_t const rc = receive(ep, &refused, 0);
            g_ipc_seam_refuse_write = 0;

            ASSERT_EQ(rc, -KOS_EFAULT);
            EXPECT_EQ(refused.info.reply_to, KOS_REPLY_NONE);
            {
                IrqLock lock;
                EXPECT_EQ(amp::inbound_owed_by(reply_who(r->call_id)), amp::FAR_RECORD_NONE)
                    << "the receiver owes a call it was never told of";
            }
            EXPECT_EQ(amp::counts(ME).of[KOS_AMP_COUNT_DELIVER_FAULT].load(), faults + 1u);
            ASSERT_EQ(answer_ring().head.v[0].load(), answers + 1u)
                << "the far caller is unanswered";
            EXPECT_TRUE(faulted_at(answers, PEER_TAG));
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), g_tail_before + 1u)
                << "the slot was never released";

            wake_next_park(call_arrives);
            kos_reply_recv_opts opts{};
            ASSERT_EQ(receive(ep, &opts, 0), static_cast<int32_t>(CALL_LEN));
            EXPECT_NE(opts.info.reply_to, KOS_REPLY_NONE) << "the control is handed no address";
            // A far record outlives amp_reset; left live, a later case's resynchronisation
            // answers it.
            EXPECT_EQ(endpoint_reply(opts.info.reply_to, reinterpret_cast<uintptr_t>(g_rbuf), 0u),
                      0);
        }

        namespace
        {
            // A receive park as endpoint_recv_locked leaves it, on a thread not running.
            void park_receiver(Thread* r, uint32_t ep_cap, kos_reply_recv_opts* opts)
            {
                IrqLock lock;
                int err = 0;
                Endpoint* const e = static_cast<Endpoint*>(
                    cap_resolve_e(r, ep_cap, CapType::CAP_ENDPOINT, CAP_WAIT, &err));
                ASSERT_NE(e, nullptr);
                testfix::seat_blocked(r);
                policy_on_remove(r);
                r->ipc.buf = reinterpret_cast<uintptr_t>(g_rbuf);
                r->ipc.len = RECV_CAP;
                r->ipc.badge_out = reinterpret_cast<uintptr_t>(&opts->info);
                r->wait_queue = &e->recv_waiters;
                r->wait_kind = WAIT_EP_RECV;
                r->wait_obj = e;
                r->wait_result = WAIT_RESULT_POISON;
                e->recv_waiters.push_back(&r->link);
            }

            void slay_exit()
            {
                kickos_thread_slay_exit(nullptr);
            }
        }

        // Slain between the delivery and its landing, the receiver never returns into the receive
        // that would have landed the call: its exit answers the record.
        TEST_F(AmpHold, a_receiver_slain_before_it_lands_answers_its_caller_and_releases_the_slot)
        {
            Thread* const above = seat_pool(0, PRIO_ABOVE);
            uint32_t ep = KCAP_INVALID;
            Thread* const r = seat_receiver(1, PRIO_RECEIVER, &ep);
            ASSERT_EQ(sched::current(), above);
            kos_reply_recv_opts opts{};
            kos_reply_recv_opts_init(&opts, ep, 0, KOS_NEVER);
            ASSERT_NO_FATAL_FAILURE(park_receiver(r, ep, &opts));

            peer_calls(CALL_FILL);
            uint32_t const tail_before = call_ring().tail.v[SERVED.index].load();
            uint32_t const answers = answer_ring().head.v[0].load();
            doorbell();
            ASSERT_EQ(r->state, ThreadState::READY);
            ASSERT_NE(r->far_hold, 0u);
            ASSERT_EQ(call_ring().tail.v[SERVED.index].load(), tail_before);

            {
                IrqLock lock;
                thread_cancel_kind(r, CANCEL_SLAY, lock);
                sched::set_prio(above, PRIO_BELOW, lock);
                sched::reschedule(nullptr, lock);
            }
            ASSERT_EQ(sched::current(), r);
            ASSERT_EQ(g_redirect_target, r) << "the slay claim did not take the resume";
            run_noreturn(slay_exit);

            EXPECT_TRUE(rbuf_untouched(g_rbuf)) << "a landing ran for a thread that was slain";
            EXPECT_EQ(r->far_hold, 0u);
            ASSERT_EQ(answer_ring().head.v[0].load(), answers + 1u)
                << "the far caller of a slain receiver is never answered";
            EXPECT_TRUE(answered_empty_at(answers));
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail_before + 1u);
        }

        namespace
        {
            // A depth no lane can hold, standing for the whole strike bound, which resynchronises
            // the lane under the record the receiver has not landed yet. A whole multiple of the
            // lane's width, so the adopted tail masks back onto the held slot.
            void resync_under_the_hold()
            {
                amp::Ring& r = call_ring();
                uint32_t const tail = r.tail.v[SERVED.index].load();
                r.head.v[SERVED.index].store(tail + 2u * amp::RING_SLOTS);
                for (uint32_t i = 0; i < amp::DEPTH_STRIKES; i++)
                {
                    amp::node_service(kickos::IrqLock());
                }
            }

            void resync_and_reuse_call_slot()
            {
                resync_under_the_hold();
                // The reset gave this same masked slot back to the producer.
                peer_calls(0x90u);
            }

            void reset_call_after_snapshot()
            {
                IrqLock lock;
                resync_and_reuse_call_slot();
            }
        }

        // The record dies before the landing: the resynchronisation answered its caller, so the
        // receiver reports the lost message and discloses no address.
        TEST_F(AmpHold, a_record_a_resynchronisation_freed_before_the_landing_is_neither_disclosed_nor_released)
        {
            uint32_t ep = KCAP_INVALID;
            seat_receiver(1, PRIO_RECEIVER, &ep);
            uint32_t const answers = answer_ring().head.v[0].load();
            g_after_service = resync_under_the_hold;
            wake_next_park(call_arrives);

            kos_reply_recv_opts opts{};
            int32_t const rc = receive(ep, &opts, 0);

            uint32_t const resynced = call_ring().head.v[SERVED.index].load();
            ASSERT_EQ(call_ring().tail.v[SERVED.index].load(), resynced)
                << "the resynchronisation never ran";
            EXPECT_EQ(rc, -KOS_EPIPE);
            EXPECT_TRUE(rbuf_untouched(g_rbuf));
            EXPECT_EQ(opts.info.reply_to, KOS_REPLY_NONE);
            EXPECT_EQ(answer_ring().head.v[0].load(), answers + 1u)
                << "the caller was answered by the landing as well as by the resynchronisation";
            EXPECT_TRUE(answered_empty_at(answers));
        }

        // A server keeps a call's address across a resynchronisation, which answered that caller
        // and gave its slot to a later call: the address reaches nobody.
        TEST_F(AmpHold, an_address_kept_across_a_resynchronisation_reaches_no_later_call)
        {
            uint32_t ep = KCAP_INVALID;
            seat_receiver(1, PRIO_RECEIVER, &ep);
            kos_reply_t kept = KOS_REPLY_NONE;
            ASSERT_NO_FATAL_FAILURE(take_and_keep(ep, &kept));
            {
                IrqLock lock;
                resync_under_the_hold();
            }
            answer_ring().tail.v[0].store(answer_ring().head.v[0].load());
            EXPECT_EQ(answer_one(kept), -KOS_ESRCH) << "the record is dead";

            kos_reply_t later = KOS_REPLY_NONE;
            ASSERT_NO_FATAL_FAILURE(take_and_keep(ep, &later));
            ASSERT_EQ(static_cast<uint16_t>(kept), static_cast<uint16_t>(later))
                << "fixture: the later call took another record";
            uint32_t const answers = answer_ring().head.v[0].load();
            EXPECT_EQ(answer_one(kept), -KOS_ESRCH);
            EXPECT_EQ(answer_ring().head.v[0].load(), answers) << "the later caller was answered";
            EXPECT_EQ(answer_one(later), 0);
            EXPECT_EQ(answer_ring().head.v[0].load(), answers + 1u);
        }

        TEST_F(AmpHold, a_reset_and_reuse_cannot_land_a_later_calls_payload)
        {
            uint32_t ep = KCAP_INVALID;
            seat_receiver(1, PRIO_RECEIVER, &ep);
            g_after_service = resync_and_reuse_call_slot;
            wake_next_park(call_arrives);

            kos_reply_recv_opts opts{};
            int32_t const rc = receive(ep, &opts, 0);

            EXPECT_EQ(rc, -KOS_EPIPE);
            EXPECT_TRUE(rbuf_untouched(g_rbuf));
            EXPECT_EQ(opts.info.reply_to, KOS_REPLY_NONE);
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load() + 1u,
                      call_ring().head.v[SERVED.index].load())
                << "the old receiver released the later call's slot";
        }

        namespace
        {
            bool g_old_hold_live = true;
            Thread* g_second = nullptr;
            uint32_t g_second_ep = KCAP_INVALID;
            kos_reply_recv_opts g_second_opts{};

            void reset_reuse_and_probe_old_hold()
            {
                resync_under_the_hold();
                ASSERT_NO_FATAL_FAILURE(park_receiver(g_second, g_second_ep, &g_second_opts));
                g_second->far_hold = 0u;
                peer_calls(0x90u);
                amp::node_service(kickos::IrqLock());
                ASSERT_NE(g_second->far_hold, 0u) << "the reused slot was never seated";
                g_old_hold_live = amp::hold_live(g_hold_at_service - 1u);
            }
        }

        TEST_F(AmpHold, a_hold_a_reset_freed_is_not_live_once_its_slot_is_seated_again)
        {
            uint32_t ep = KCAP_INVALID;
            g_second = seat_receiver(1, PRIO_RECEIVER, &ep);
            g_second_ep = ep;
            kos_reply_recv_opts_init(&g_second_opts, ep, 0, KOS_NEVER);
            g_old_hold_live = true;
            g_after_service = reset_reuse_and_probe_old_hold;
            wake_next_park(call_arrives);

            kos_reply_recv_opts opts{};
            receive(ep, &opts, 0);

            ASSERT_NE(g_hold_at_service, 0u);
            EXPECT_FALSE(g_old_hold_live);
        }

        TEST_F(AmpHold, a_reset_after_call_snapshot_is_refused_before_user_copy)
        {
            uint32_t ep = KCAP_INVALID;
            seat_receiver(1, PRIO_RECEIVER, &ep);
            amphold::g_after_snapshot = reset_call_after_snapshot;
            wake_next_park(call_arrives);

            kos_reply_recv_opts opts{};
            int32_t const rc = receive(ep, &opts, 0);

            EXPECT_EQ(amphold::g_snapshot_hooks, 1u);
            EXPECT_EQ(rc, -KOS_EPIPE);
            EXPECT_TRUE(rbuf_untouched(g_rbuf));
            EXPECT_EQ(opts.info.reply_to, KOS_REPLY_NONE);
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load() + 1u,
                      call_ring().head.v[SERVED.index].load())
                << "the old receiver released the later call's slot";
        }

        // --- the reply side ------------------------------------------------------------
        namespace
        {
            constexpr uint32_t PORT_FAR = 3; // the partition's entry on the peer
            constexpr amp::Lane OUTBOUND = amp::lane_of(amp::Class::CALL, PEER, PORT_FAR);
            // The peer's other port.
            constexpr uint32_t PORT_SECOND = 5;
            constexpr amp::Lane OUTBOUND_SECOND = amp::lane_of(amp::Class::CALL, PEER, PORT_SECOND);
            // The lane of the outbound ring the call a reply answers went out on.
            amp::Lane g_call_lane = OUTBOUND;
            constexpr uint8_t REQUEST_FILL = 0x70u;
            constexpr uint8_t REPLY_FILL = 0x90u;
            constexpr uint32_t REPLY_LEN = 6;

            amp::Ring& reply_ring()
            {
                return amp::ring_for(amp::Class::REPLY, ME, PEER);
            }

            // The ring this node's calls go out on, the peer being its consumer.
            amp::Ring& outbound_ring()
            {
                return amp::ring_for(amp::Class::CALL, PEER, ME);
            }

            void peer_answers(amp::ReplyTag const& tag, uint32_t len, uint32_t word)
            {
                amp::Ring& r = reply_ring();
                uint32_t const head = r.head.v[0].load();
                amp::Slot& s = r.slot[head % amp::RING_SLOTS];
                s.port.store(amp::PORT_REPLY);
                s.tag = tag;
                s.badge.store(word);
                s.len.store(len);
                for (uint32_t i = 0; i < len; i++)
                {
                    s.payload[i] = static_cast<uint8_t>(REPLY_FILL + i);
                }
                r.head.v[0].store(head + 1u);
            }

            void peer_replies_len(amp::ReplyTag const& tag, uint32_t len)
            {
                peer_answers(tag, len, KOS_BADGE_NONE);
            }

            void peer_replies(amp::ReplyTag const& tag)
            {
                peer_replies_len(tag, REPLY_LEN);
            }

            // The route the caller's last publication carried, as the peer would hand it back.
            amp::ReplyTag published_tag()
            {
                amp::Ring const& r = outbound_ring();
                uint32_t const at = r.head.v[g_call_lane.index].load() - 1u;
                return r.slot[g_call_lane.base + at % g_call_lane.slots].tag;
            }

            uint8_t g_cbuf[RECV_CAP];
            uint8_t g_cbuf_at_service[RECV_CAP];
            uint32_t g_reply_tail_before = 0;
            uint32_t g_reply_tail_at_service = 0;
            uint32_t g_credit_at_service = 0;

            constexpr uint32_t PEER_CORE_BIT = 1u << 1; // KICKOS_AMP_NODE_CORE_LIST={0,1}

            void poison_cbuf()
            {
                for (uint32_t i = 0; i < RECV_CAP; i++)
                {
                    g_cbuf[i] = POISON;
                }
                for (uint32_t i = 0; i < CALL_LEN; i++)
                {
                    g_cbuf[i] = static_cast<uint8_t>(REQUEST_FILL + i);
                }
            }

            bool cbuf_holds(uint8_t const* buf, uint8_t fill, uint32_t len)
            {
                for (uint32_t i = 0; i < len; i++)
                {
                    if (buf[i] != static_cast<uint8_t>(fill + i))
                    {
                        return false;
                    }
                }
                return true;
            }

            void reply_arrives(Thread* parked)
            {
                peer_replies(published_tag());
                g_reply_tail_before = reply_ring().tail.v[0].load();
                amphold::g_raise_mask = 0;
                amp::node_service(kickos::IrqLock());
                memcpy(g_cbuf_at_service, g_cbuf, sizeof(g_cbuf));
                g_hold_at_service = parked->far_hold;
                g_reply_tail_at_service = reply_ring().tail.v[0].load();
                g_credit_at_service = amphold::g_raise_mask & PEER_CORE_BIT;
                if (g_after_service != nullptr)
                {
                    g_after_service();
                }
            }

            Thread* g_caller = nullptr;

            void kill_after_the_hold()
            {
                thread_cancel_kind(g_caller, CANCEL_KILL, kickos::IrqLock());
            }

            // The deadline fires while the caller waits, and the reply lands after it.
            void timed_out_then_reply_arrives(Thread* parked)
            {
                amp::ReplyTag const tag = published_tag();
                thread_abort_park(parked, -KOS_ETIMEDOUT, kickos::IrqLock());
                peer_replies(tag);
                g_reply_tail_before = reply_ring().tail.v[0].load();
                amphold::g_raise_mask = 0;
                amp::node_service(kickos::IrqLock());
                g_hold_at_service = parked->far_hold;
                g_reply_tail_at_service = reply_ring().tail.v[0].load();
                g_credit_at_service = amphold::g_raise_mask & PEER_CORE_BIT;
            }

            // A pool thread running, holding a far endpoint on the peer's port.
            Thread* seat_caller(int slot, uint8_t prio, uint32_t* out_far)
            {
                Thread* const c = seat_pool(slot, prio);
                attach_caps(c, KICKOS_SEAM_CAP_WIDTH);
                IrqLock lock;
                sched::reschedule(nullptr, lock);
                EXPECT_EQ(amp_endpoint_mint(c, PEER, PORT_FAR, CAP_SIGNAL, out_far), 0);
                return c;
            }

            int32_t call(uint32_t far)
            {
                return endpoint_call(far, reinterpret_cast<uintptr_t>(g_cbuf), CALL_LEN, RECV_CAP,
                                     KOS_LIMIT_NONE);
            }

            class AmpReplyHold : public AmpHold
            {
              protected:
                void SetUp() override
                {
                    AmpHold::SetUp();
                    poison_cbuf();
                    g_caller = nullptr;
                    g_call_lane = OUTBOUND;
                }
            };
        }

        // The whole reply side: the service copies nothing and releases nothing, the caller lands
        // the bytes in its own call, and the release that frees the slot returns the credit.
        TEST_F(AmpReplyHold, a_far_reply_is_landed_by_its_caller_and_not_by_the_service)
        {
            uint32_t far = KCAP_INVALID;
            Thread* const c = seat_caller(1, PRIO_RECEIVER, &far);
            ASSERT_EQ(sched::current(), c);
            wake_next_park(reply_arrives);

            int32_t const rc = call(far);

            EXPECT_TRUE(cbuf_holds(g_cbuf_at_service, REQUEST_FILL, CALL_LEN))
                << "the masked service copied the reply into the caller's buffer";
            EXPECT_NE(g_hold_at_service, 0u) << "the service woke the caller holding nothing";
            EXPECT_EQ(g_reply_tail_at_service, g_reply_tail_before)
                << "the service released a slot its caller holds";
            EXPECT_EQ(g_credit_at_service, 0u) << "credit returned before the landing";
            ASSERT_EQ(rc, static_cast<int32_t>(REPLY_LEN));
            EXPECT_TRUE(cbuf_holds(g_cbuf, REPLY_FILL, REPLY_LEN));
            EXPECT_EQ(c->far_hold, 0u);
            EXPECT_EQ(reply_ring().tail.v[0].load(), g_reply_tail_before + 1u)
                << "the landing never released the slot";
            EXPECT_EQ(amphold::g_raise_mask & PEER_CORE_BIT, PEER_CORE_BIT)
                << "the release that freed the slot returned no credit";
        }

        TEST_F(AmpReplyHold, a_far_reply_is_cut_to_its_caller_s_buffer)
        {
            uint32_t far = KCAP_INVALID;
            Thread* const c = seat_caller(1, PRIO_RECEIVER, &far);
            ASSERT_EQ(sched::current(), c);
            wake_next_park(reply_arrives);
            uint8_t const after = g_cbuf[REPLY_LEN - 1u];
            EXPECT_EQ(endpoint_call(far, reinterpret_cast<uintptr_t>(g_cbuf), 1u, REPLY_LEN - 1u,
                                    KOS_LIMIT_NONE),
                      static_cast<int32_t>(REPLY_LEN - 1u));
            EXPECT_EQ(g_cbuf[REPLY_LEN - 1u], after) << "the landing ran past the buffer";
        }

        namespace
        {
            void empty_reply_arrives(Thread*)
            {
                peer_replies_len(published_tag(), 0u);
                g_reply_tail_before = reply_ring().tail.v[0].load();
                amphold::g_raise_mask = 0;
                amp::node_service(kickos::IrqLock());
            }
        }

        namespace
        {
            void refusal_arrives(Thread*)
            {
                peer_answers(published_tag(), 0u, amp::REPLY_REFUSED);
                g_reply_tail_before = reply_ring().tail.v[0].load();
                amphold::g_raise_mask = 0;
                amp::node_service(kickos::IrqLock());
            }
        }

        namespace
        {
            amp::Slot const& published_slot()
            {
                amp::Ring const& r = outbound_ring();
                uint32_t const at = r.head.v[g_call_lane.index].load() - 1u;
                return r.slot[g_call_lane.base + at % g_call_lane.slots];
            }

            void caller_leaves(Thread* parked)
            {
                amphold::g_raise_mask = 0;
                thread_abort_park(parked, -KOS_ETIMEDOUT, kickos::IrqLock());
            }

            void slot_back_then_caller_leaves(Thread* parked)
            {
                amp::Ring& r = outbound_ring();
                r.tail.v[g_call_lane.index].store(r.head.v[g_call_lane.index].load());
                caller_leaves(parked);
            }
        }

        // A caller that leaves its far call withdraws the request and rings the serving node.
        TEST_F(AmpReplyHold, a_far_caller_that_leaves_withdraws_its_call)
        {
            uint32_t far = KCAP_INVALID;
            seat_caller(1, PRIO_RECEIVER, &far);
            wake_next_park(caller_leaves);

            EXPECT_EQ(call(far), -KOS_ETIMEDOUT);
            EXPECT_EQ(published_slot().withdrawn.load(), 1u) << "the call was left to be served";
            EXPECT_EQ(amphold::g_raise_mask & PEER_CORE_BIT, PEER_CORE_BIT);
        }

        // The control: a slot the serving node already gave back is not touched.
        TEST_F(AmpReplyHold, a_far_caller_leaving_after_its_slot_came_back_withdraws_nothing)
        {
            uint32_t far = KCAP_INVALID;
            seat_caller(1, PRIO_RECEIVER, &far);
            wake_next_park(slot_back_then_caller_leaves);

            EXPECT_EQ(call(far), -KOS_ETIMEDOUT);
            EXPECT_EQ(published_slot().withdrawn.load(), 0u);
        }

        // The serving node's refusal reaches the caller as a local call's does.
        TEST_F(AmpReplyHold, a_refused_far_call_answers_econnrefused_and_releases_the_slot)
        {
            uint32_t far = KCAP_INVALID;
            Thread* const c = seat_caller(1, PRIO_RECEIVER, &far);
            wake_next_park(refusal_arrives);
            uint32_t const drops = amp::counts(ME).of[KOS_AMP_COUNT_REPLY_DROP].load();

            int32_t const rc = call(far);

            EXPECT_EQ(rc, -KOS_ECONNREFUSED);
            EXPECT_TRUE(cbuf_holds(g_cbuf, REQUEST_FILL, CALL_LEN));
            EXPECT_EQ(c->far_hold, 0u);
            EXPECT_EQ(amp::counts(ME).of[KOS_AMP_COUNT_REPLY_DROP].load(), drops);
            EXPECT_EQ(reply_ring().tail.v[0].load(), g_reply_tail_before + 1u)
                << "the refusal's slot was never released";
            EXPECT_EQ(amphold::g_raise_mask & PEER_CORE_BIT, PEER_CORE_BIT);
        }

        namespace
        {
            uint32_t g_refusal_word = 0;

            void answer_with_the_word(Thread*)
            {
                peer_answers(published_tag(), 0u, g_refusal_word);
                amp::node_service(kickos::IrqLock());
            }
        }

        // A receiver there that can answer no call: the errno a local caller reads for it.
        TEST_F(AmpReplyHold, a_far_call_its_receiver_cannot_answer_reads_the_local_calls_errno)
        {
            uint32_t far = KCAP_INVALID;
            Thread* const c = seat_caller(1, PRIO_RECEIVER, &far);
            uint32_t const reply_tail = reply_ring().tail.v[0].load();

            g_refusal_word = amp::REPLY_NO_CALLS;
            wake_next_park(answer_with_the_word);
            EXPECT_EQ(call(far), -KOS_ENOTSUP);

            EXPECT_EQ(c->far_hold, 0u);
            EXPECT_EQ(reply_ring().tail.v[0].load(), reply_tail + 1u);
        }

        TEST_F(AmpReplyHold, a_zero_length_far_reply_completes_the_call_with_zero)
        {
            uint32_t far = KCAP_INVALID;
            Thread* const c = seat_caller(1, PRIO_RECEIVER, &far);
            wake_next_park(empty_reply_arrives);
            uint32_t const drops = amp::counts(ME).of[KOS_AMP_COUNT_REPLY_DROP].load();

            int32_t const rc = call(far);

            EXPECT_EQ(rc, 0);
            EXPECT_TRUE(cbuf_holds(g_cbuf, REQUEST_FILL, CALL_LEN));
            EXPECT_EQ(c->far_hold, 0u);
            EXPECT_EQ(amp::counts(ME).of[KOS_AMP_COUNT_REPLY_DROP].load(), drops);
            EXPECT_EQ(reply_ring().tail.v[0].load(), g_reply_tail_before + 1u)
                << "the empty reply's slot was never released";
            EXPECT_EQ(amphold::g_raise_mask & PEER_CORE_BIT, PEER_CORE_BIT);
        }

        namespace
        {
            void resync_and_reuse_reply_slot()
            {
                amp::Ring& r = reply_ring();
                r.head.v[0].store(r.tail.v[0].load() + 2u * amp::RING_SLOTS);
                for (uint32_t i = 0; i < amp::DEPTH_STRIKES; i++)
                {
                    amp::node_service(kickos::IrqLock());
                }
                peer_replies(published_tag());
            }

            void reset_reply_after_snapshot()
            {
                IrqLock lock;
                resync_and_reuse_reply_slot();
            }
        }

        TEST_F(AmpReplyHold, a_reset_and_reuse_cannot_land_a_later_reply_payload)
        {
            uint32_t far = KCAP_INVALID;
            Thread* const c = seat_caller(1, PRIO_RECEIVER, &far);
            g_after_service = resync_and_reuse_reply_slot;
            wake_next_park(reply_arrives);

            int32_t const rc = call(far);

            EXPECT_EQ(rc, -KOS_EPIPE);
            EXPECT_TRUE(cbuf_holds(g_cbuf, REQUEST_FILL, CALL_LEN));
            EXPECT_EQ(c->far_hold, 0u);
            EXPECT_EQ(reply_ring().tail.v[0].load() + 1u, reply_ring().head.v[0].load())
                << "the old caller released the later reply's slot";
        }

        TEST_F(AmpReplyHold, a_reset_after_reply_snapshot_is_refused_before_user_copy)
        {
            uint32_t far = KCAP_INVALID;
            Thread* const c = seat_caller(1, PRIO_RECEIVER, &far);
            amphold::g_after_snapshot = reset_reply_after_snapshot;
            wake_next_park(reply_arrives);

            int32_t const rc = call(far);

            EXPECT_EQ(amphold::g_snapshot_hooks, 1u);
            EXPECT_EQ(rc, -KOS_EPIPE);
            EXPECT_TRUE(cbuf_holds(g_cbuf, REQUEST_FILL, CALL_LEN));
            EXPECT_EQ(c->far_hold, 0u);
            EXPECT_EQ(reply_ring().tail.v[0].load() + 1u, reply_ring().head.v[0].load())
                << "the old caller released the later reply's slot";
        }

        TEST_F(AmpReplyHold, a_reply_landing_the_callers_buffer_refuses_is_efault_and_still_releases)
        {
            uint32_t far = KCAP_INVALID;
            seat_caller(1, PRIO_RECEIVER, &far);
            wake_next_park(reply_arrives);
            uint32_t const faults = amp::counts(ME).of[KOS_AMP_COUNT_DELIVER_FAULT].load();
            g_ipc_seam_refuse_write = reinterpret_cast<uintptr_t>(g_cbuf);

            int32_t const rc = call(far);
            g_ipc_seam_refuse_write = 0;

            EXPECT_EQ(rc, -KOS_EFAULT);
            EXPECT_EQ(amp::counts(ME).of[KOS_AMP_COUNT_DELIVER_FAULT].load(), faults + 1u);
            EXPECT_EQ(reply_ring().tail.v[0].load(), g_reply_tail_before + 1u);
        }

        // A caller whose deadline fired first is no longer the one the tag names, so the reply
        // reaches nobody and the service itself gives the slot back.
        TEST_F(AmpReplyHold, a_reply_arriving_after_its_callers_timeout_is_released_by_the_service)
        {
            uint32_t far = KCAP_INVALID;
            Thread* const c = seat_caller(1, PRIO_RECEIVER, &far);
            wake_next_park(timed_out_then_reply_arrives);
            uint32_t const drops = amp::counts(ME).of[KOS_AMP_COUNT_REPLY_DROP].load();

            int32_t const rc = call(far);

            EXPECT_EQ(rc, -KOS_ETIMEDOUT);
            EXPECT_EQ(g_hold_at_service, 0u) << "a caller no longer waiting was handed the slot";
            EXPECT_EQ(amp::counts(ME).of[KOS_AMP_COUNT_REPLY_DROP].load(), drops + 1u);
            EXPECT_EQ(g_reply_tail_at_service, g_reply_tail_before + 1u)
                << "a reply nobody lands was left holding the ring";
            EXPECT_EQ(g_credit_at_service, PEER_CORE_BIT);
            EXPECT_EQ(c->far_hold, 0u);
            EXPECT_TRUE(cbuf_holds(g_cbuf, REQUEST_FILL, CALL_LEN));
        }

        // A kill after the reply is held takes nothing from the call: the caller still returns
        // through its landing, and dies at its next entry.
        TEST_F(AmpReplyHold, a_caller_killed_after_its_reply_is_held_still_lands_and_releases_it)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_caller(1, PRIO_RECEIVER, &far);
            g_after_service = kill_after_the_hold;
            wake_next_park(reply_arrives);

            int32_t const rc = call(far);

            ASSERT_NE(g_hold_at_service, 0u);
            EXPECT_EQ(rc, static_cast<int32_t>(REPLY_LEN));
            EXPECT_TRUE(cbuf_holds(g_cbuf, REPLY_FILL, REPLY_LEN));
            EXPECT_EQ(reply_ring().tail.v[0].load(), g_reply_tail_before + 1u);
            EXPECT_EQ(g_caller->cancel_kind, CANCEL_KILL);
        }

        namespace
        {
            // A far call park as endpoint_call's far arm leaves it, on a thread not running: the
            // call id committed, the reply capacity recorded, parked queue-less on the endpoint's node.
            amp::ReplyTag park_far_caller(Thread* c, uint32_t far)
            {
                IrqLock lock;
                int err = 0;
                Endpoint* const e = static_cast<Endpoint*>(
                    cap_resolve_e(c, far, CapType::CAP_ENDPOINT, CAP_SIGNAL, &err));
                EXPECT_NE(e, nullptr);
                c->call_id += REPLY_CALL_STEP;
                amp::ReplyTag const tag = amp::reply_tag(c->call_id);
                c->ipc.buf = reinterpret_cast<uintptr_t>(g_cbuf);
                c->ipc.far_node = endpoint_far_node(e);
                c->ipc.badge_out = 0;
                c->call_rx_cap = RECV_CAP;
                c->call_state = CALL_REPLY_WAIT;
                testfix::seat_blocked(c);
                policy_on_remove(c);
                c->wait_queue = nullptr;
                c->wait_kind = WAIT_EP_FAR_REPLY;
                c->wait_obj = nullptr;
                c->wait_result = WAIT_RESULT_POISON;
                return tag;
            }

            // A far caller parked on its call, behind a running thread parked on nothing.
            Thread* parked_behind(Thread** out_above, amp::ReplyTag* out_tag)
            {
                *out_above = seat_pool(0, PRIO_ABOVE);
                uint32_t far = KCAP_INVALID;
                Thread* const c = seat_caller(1, PRIO_RECEIVER, &far);
                EXPECT_EQ(sched::current(), *out_above);
                *out_tag = park_far_caller(c, far);
                return c;
            }

            // A caller holding its reply, READY behind a thread that outranks it.
            Thread* held_behind(Thread** out_above)
            {
                amp::ReplyTag tag = {};
                Thread* const c = parked_behind(out_above, &tag);
                peer_replies(tag);
                g_reply_tail_before = reply_ring().tail.v[0].load();
                doorbell();
                EXPECT_EQ(c->state, ThreadState::READY);
                EXPECT_NE(c->far_hold, 0u);
                EXPECT_EQ(reply_ring().tail.v[0].load(), g_reply_tail_before);
                amphold::g_raise_mask = 0;
                return c;
            }

            void exit_now()
            {
                sched::exit_current(0, sched::EXIT_RETURN);
            }
        }

        // Slain between the delivery and its landing, the caller never returns into the call that
        // would have landed the reply: its exit releases the slot.
        TEST_F(AmpReplyHold, a_caller_slain_before_it_lands_releases_the_reply_slot)
        {
            Thread* above = nullptr;
            Thread* const c = held_behind(&above);
            ASSERT_FALSE(HasFailure());
            {
                IrqLock lock;
                thread_cancel_kind(c, CANCEL_SLAY, lock);
                sched::set_prio(above, PRIO_BELOW, lock);
                sched::reschedule(nullptr, lock);
            }
            ASSERT_EQ(sched::current(), c);
            ASSERT_EQ(g_redirect_target, c) << "the slay claim did not take the resume";
            run_noreturn(slay_exit);

            EXPECT_TRUE(cbuf_holds(g_cbuf, REQUEST_FILL, CALL_LEN))
                << "a landing ran for a thread that was slain";
            EXPECT_EQ(c->far_hold, 0u);
            EXPECT_EQ(reply_ring().tail.v[0].load(), g_reply_tail_before + 1u)
                << "a slain caller's reply slot is never given back";
            EXPECT_EQ(amphold::g_raise_mask & PEER_CORE_BIT, PEER_CORE_BIT);
        }

        TEST_F(AmpReplyHold, a_caller_exiting_before_it_lands_releases_the_reply_slot)
        {
            Thread* above = nullptr;
            Thread* const c = held_behind(&above);
            ASSERT_FALSE(HasFailure());
            {
                IrqLock lock;
                sched::set_prio(above, PRIO_BELOW, lock);
                sched::reschedule(nullptr, lock);
            }
            ASSERT_EQ(sched::current(), c);
            run_noreturn(exit_now);

            EXPECT_EQ(c->far_hold, 0u);
            EXPECT_EQ(reply_ring().tail.v[0].load(), g_reply_tail_before + 1u)
                << "an exiting caller's reply slot is never given back";
            EXPECT_EQ(amphold::g_raise_mask & PEER_CORE_BIT, PEER_CORE_BIT);
        }

        // --- a full call ring toward the peer ----------------------------------------------
        // A blocking far send or call that meets every slot of the ring outstanding waits for
        // one, as a blocking local send waits for a receiver; KOS_POLL is refused, as it is for any
        // far rendezvous.
        namespace
        {
            constexpr uint64_t DEADLINE_POLL = 0u;
            constexpr uint64_t NOW = 1000u;
            // A third node, and the port the partition names on it.
            constexpr uint32_t OTHER = 2;
            constexpr uint32_t PORT_OTHER = 4;
            constexpr amp::Lane OTHER_LANE = amp::lane_of(amp::Class::CALL, OTHER, PORT_OTHER);

            int32_t send_far(uint32_t far, uint64_t deadline)
            {
                return endpoint_send(far, reinterpret_cast<uintptr_t>(g_cbuf), CALL_LEN,
                                     deadline);
            }

            int32_t call_far(uint32_t far, uint64_t deadline)
            {
                return endpoint_call(far, reinterpret_cast<uintptr_t>(g_cbuf), CALL_LEN, RECV_CAP,
                                     deadline);
            }

            uint32_t outbound_used()
            {
                amp::Ring const& r = outbound_ring();
                return r.head.v[OUTBOUND.index].load() - r.tail.v[OUTBOUND.index].load();
            }

            amp::Ring& other_ring()
            {
                return amp::ring_for(amp::Class::CALL, OTHER, ME);
            }

            // A route no thread of this node answers to.
            constexpr amp::ReplyTag STRAY_TAG = {KOS_THREAD_NONE, 0u};

            // The peer takes nothing, so every slot of the port's lane toward it stays outstanding.
            void fill_outbound(uint32_t)
            {
                IrqLock lock;
                for (uint32_t i = 0; i < OUTBOUND.slots; i++)
                {
                    ASSERT_EQ(amp::send(PEER, PORT_FAR, STRAY_TAG, KCAP_BADGE_NONE, g_cbuf, CALL_LEN),
                              amp::Sent::OK)
                        << "publication " << i;
                }
                ASSERT_EQ(outbound_used(), OUTBOUND.slots);
            }

            void fill_other()
            {
                amp::Ring& r = other_ring();
                r.head.v[OTHER_LANE.index].store(r.tail.v[OTHER_LANE.index].load()
                                                 + OTHER_LANE.slots);
            }

            // The peer gives the oldest slot back and its doorbell lands here.
            void peer_frees_a_slot(Thread*)
            {
                amp::Ring& r = outbound_ring();
                r.tail.v[OUTBOUND.index].store(r.tail.v[OUTBOUND.index].load() + 1u);
                kickos_amp_node_service();
            }

            void other_frees_a_slot()
            {
                amp::Ring& r = other_ring();
                r.tail.v[OTHER_LANE.index].store(r.tail.v[OTHER_LANE.index].load() + 1u);
                kickos_amp_node_service();
            }

            void peer_frees_a_slot_then_replies(Thread* parked)
            {
                peer_frees_a_slot(parked);
                wake_next_park(reply_arrives);
            }

            // The peer's receiver took `g_ack_len` of the send published last.
            uint32_t g_ack_len = CALL_LEN;
            amp::ReplyTag g_acked_tag = {};
            void ack_arrives(Thread* parked)
            {
                EXPECT_EQ(parked->wait_kind, WAIT_EP_FAR_REPLY)
                    << "the sender was not waiting for its receiver";
                g_acked_tag = published_tag();
                peer_answers(g_acked_tag, g_ack_len, KOS_BADGE_NONE);
                amp::node_service(kickos::IrqLock());
            }

            // The peer's receiver took the whole of the send published last.
            void whole_ack_arrives(Thread* parked)
            {
                amp::Ring const& r = outbound_ring();
                uint32_t const at = r.head.v[g_call_lane.index].load() - 1u;
                g_ack_len = r.slot[g_call_lane.base + at % g_call_lane.slots].len.load();
                ack_arrives(parked);
                g_ack_len = CALL_LEN;
            }

            void send_refused_arrives(Thread*)
            {
                peer_answers(published_tag(), 0u, amp::REPLY_REFUSED);
                amp::node_service(kickos::IrqLock());
            }

            void fault_arrives(Thread*)
            {
                peer_answers(published_tag(), 0u, amp::REPLY_FAULTED);
                amp::node_service(kickos::IrqLock());
            }


            void unrelated_doorbell_then_peer_frees_a_slot(Thread* parked)
            {
                kickos_amp_node_service();
                EXPECT_EQ(parked->state, ThreadState::BLOCKED)
                    << "a doorbell that freed no slot woke the sender";
                peer_frees_a_slot(parked);
            }

            void unrelated_doorbell_then_peer_frees_a_slot_then_acks(Thread* parked)
            {
                unrelated_doorbell_then_peer_frees_a_slot(parked);
                wake_next_park(ack_arrives);
            }

            void deadline_passes(Thread* parked)
            {
                thread_abort_park(parked, -KOS_ETIMEDOUT, kickos::IrqLock());
            }

            void killed_while_waiting(Thread* parked)
            {
                thread_cancel_kind(parked, CANCEL_KILL, kickos::IrqLock());
            }

            bool published_at(uint32_t index, amp::ReplyTag const& tag)
            {
                amp::Slot const& s = outbound_ring().slot[OUTBOUND.base + index % OUTBOUND.slots];
                return s.port.load() == PORT_FAR and s.len.load() == CALL_LEN
                       and s.tag.thread == tag.thread and s.tag.seq == tag.seq
                       and cbuf_holds(s.payload, REQUEST_FILL, CALL_LEN);
            }
        }

        // A far send always waits for the serving node's answer, so KOS_POLL is refused with the
        // ring empty as well as full, and nothing is published.
        TEST_F(AmpReplyHold, a_far_send_under_poll_is_refused_with_eagain_whatever_the_ring_holds)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_caller(1, PRIO_RECEIVER, &far);
            uint32_t const sent = amp::counts(ME).of[KOS_AMP_COUNT_SENT].load();
            kos_reply_t const last = g_caller->call_id;

            EXPECT_EQ(send_far(far, DEADLINE_POLL), -KOS_EAGAIN) << "an empty ring";
            EXPECT_EQ(outbound_used(), 0u);
            fill_outbound(far);
            ASSERT_FALSE(HasFailure());
            uint32_t const head = outbound_ring().head.v[OUTBOUND.index].load();
            uint32_t const refused = amp::counts(ME).of[KOS_AMP_COUNT_SEND_REFUSED].load();
            EXPECT_EQ(send_far(far, DEADLINE_POLL), -KOS_EAGAIN) << "a full ring";
            EXPECT_EQ(outbound_ring().head.v[OUTBOUND.index].load(), head);
            EXPECT_EQ(amp::counts(ME).of[KOS_AMP_COUNT_SEND_REFUSED].load(), refused);
            EXPECT_EQ(amp::counts(ME).of[KOS_AMP_COUNT_SENT].load(), sent + OUTBOUND.slots);
            EXPECT_EQ(g_caller->call_id, last);
            EXPECT_EQ(g_caller->wait_kind, WAIT_NONE);
        }

        // The request's form decides the answer: a deadline that has passed is not KOS_POLL.
        TEST_F(AmpReplyHold, a_far_send_whose_deadline_has_passed_publishes_nothing_with_etimedout)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_caller(1, PRIO_RECEIVER, &far);
            g_now_ns = NOW;

            EXPECT_EQ(send_far(far, NOW), -KOS_ETIMEDOUT);
            EXPECT_EQ(outbound_used(), 0u);
            EXPECT_EQ(g_caller->wait_kind, WAIT_NONE);
        }

        // A far send is a rendezvous: published, its sender stays parked until the serving node
        // answers that a receiver took it, and returns the count that receiver took. Its buffer is
        // never written and the answer's slot goes back.
        TEST_F(AmpReplyHold, a_far_send_waits_until_its_receiver_takes_it)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_caller(1, PRIO_RECEIVER, &far);
            poison_cbuf();
            kos_reply_t const last = g_caller->call_id;
            uint32_t const reply_tail = reply_ring().tail.v[0].load();
            g_ack_len = CALL_LEN;
            g_acked_tag = {};
            wake_next_park(ack_arrives);

            int32_t const rc = send_far(far, KOS_LIMIT_NONE);

            EXPECT_EQ(rc, static_cast<int32_t>(CALL_LEN));
            EXPECT_EQ(g_acked_tag.seq, amp::reply_tag(last + REPLY_CALL_STEP).seq | amp::REPLY_SEND)
                << "the publication did not carry a send's route";
            EXPECT_TRUE(published_at(0u, g_acked_tag));
            EXPECT_TRUE(cbuf_holds(g_cbuf, REQUEST_FILL, CALL_LEN)) << "the answer wrote the buffer";
            EXPECT_EQ(g_caller->far_hold, 0u);
            EXPECT_EQ(reply_ring().tail.v[0].load(), reply_tail + 1u) << "the answer kept its slot";
            EXPECT_EQ(g_caller->call_id, last + REPLY_CALL_STEP);
            EXPECT_EQ(g_caller->wait_kind, WAIT_NONE);
        }

        // The count is the receiver's: one taking less than the send answers less, and a peer
        // claiming more than was sent is not believed.
        TEST_F(AmpReplyHold, a_far_send_returns_its_receivers_count_and_never_more_than_it_sent)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_caller(1, PRIO_RECEIVER, &far);
            g_ack_len = 3u;
            wake_next_park(ack_arrives);
            EXPECT_EQ(send_far(far, KOS_LIMIT_NONE), 3);
            g_ack_len = CALL_LEN + 1u;
            wake_next_park(ack_arrives);
            EXPECT_EQ(send_far(far, KOS_LIMIT_NONE), static_cast<int32_t>(CALL_LEN));
            g_ack_len = CALL_LEN;
        }

        TEST_F(AmpReplyHold, a_far_send_the_serving_node_refuses_answers_econnrefused)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_caller(1, PRIO_RECEIVER, &far);
            uint32_t const reply_tail = reply_ring().tail.v[0].load();
            wake_next_park(send_refused_arrives);

            EXPECT_EQ(send_far(far, KOS_LIMIT_NONE), -KOS_ECONNREFUSED);
            EXPECT_EQ(g_caller->far_hold, 0u);
            EXPECT_EQ(reply_ring().tail.v[0].load(), reply_tail + 1u);
        }

        // The serving node's fault reaches the caller and the sender as -KOS_EFAULT, the slot
        // going back and no byte landing.
        TEST_F(AmpReplyHold, a_far_call_or_send_the_serving_node_faulted_answers_efault)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_caller(1, PRIO_RECEIVER, &far);
            poison_cbuf();
            uint32_t const reply_tail = reply_ring().tail.v[0].load();
            wake_next_park(fault_arrives);
            EXPECT_EQ(call(far), -KOS_EFAULT);
            EXPECT_TRUE(cbuf_holds(g_cbuf, REQUEST_FILL, CALL_LEN));
            wake_next_park(fault_arrives);
            EXPECT_EQ(send_far(far, KOS_LIMIT_NONE), -KOS_EFAULT);
            EXPECT_EQ(g_caller->far_hold, 0u);
            EXPECT_EQ(reply_ring().tail.v[0].load(), reply_tail + 2u);
        }

        namespace
        {
            bool published_withdrawn(uint32_t index)
            {
                amp::Slot const& s = outbound_ring().slot[OUTBOUND.base + index % OUTBOUND.slots];
                return s.withdrawn.load() != 0u;
            }
        }

        // A sender that gives up before a receiver took its send withdraws it, as a caller does,
        // and an answer arriving after that is released without reaching it.
        TEST_F(AmpReplyHold, a_far_send_whose_deadline_passes_before_it_is_taken_is_withdrawn)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_caller(1, PRIO_RECEIVER, &far);
            kos_reply_t const last = g_caller->call_id;
            amphold::g_raise_mask = 0;
            wake_next_park(timed_out_then_reply_arrives);

            int32_t const rc = send_far(far, KOS_LIMIT_NONE);

            EXPECT_EQ(rc, -KOS_ETIMEDOUT);
            EXPECT_TRUE(published_withdrawn(0u)) << "the abandoned send was not withdrawn";
            EXPECT_EQ(g_caller->call_id, last + REPLY_CALL_STEP);
            EXPECT_EQ(g_hold_at_service, 0u) << "the late answer reached the sender";
            EXPECT_EQ(g_reply_tail_at_service, g_reply_tail_before + 1u)
                << "the late answer's slot was never released";
            EXPECT_EQ(g_caller->far_hold, 0u);
            EXPECT_EQ(g_caller->wait_kind, WAIT_NONE);
        }

        // A call always waits for its reply, so a passed deadline answers as a local call does:
        // KOS_POLL is refused, any other times out.
        TEST_F(AmpReplyHold, a_far_call_whose_deadline_has_passed_publishes_nothing)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_caller(1, PRIO_RECEIVER, &far);
            fill_outbound(far);
            ASSERT_FALSE(HasFailure());
            g_now_ns = NOW;
            poison_cbuf();
            uint32_t const head = outbound_ring().head.v[OUTBOUND.index].load();
            kos_reply_t const last = g_caller->call_id;
            uint32_t const refused = amp::counts(ME).of[KOS_AMP_COUNT_SEND_REFUSED].load();

            EXPECT_EQ(call_far(far, NOW), -KOS_ETIMEDOUT);
            EXPECT_EQ(call_far(far, DEADLINE_POLL), -KOS_EAGAIN);
            EXPECT_EQ(outbound_ring().head.v[OUTBOUND.index].load(), head);
            EXPECT_EQ(g_caller->call_id, last);
            EXPECT_EQ(amp::counts(ME).of[KOS_AMP_COUNT_SEND_REFUSED].load(), refused);
            EXPECT_EQ(g_caller->wait_kind, WAIT_NONE);
            EXPECT_TRUE(cbuf_holds(g_cbuf, REQUEST_FILL, CALL_LEN));
        }

        // The local rule is the far one: KOS_POLL with no receiver parked is refused, any other
        // passed deadline times out.
        TEST_F(AmpReplyHold, a_polled_local_send_or_call_with_no_receiver_parked_answers_eagain)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_caller(1, PRIO_RECEIVER, &far);
            uint32_t local = KCAP_INVALID;
            ASSERT_EQ(endpoint_create(&local), 0);
            g_now_ns = NOW;

            EXPECT_EQ(send_far(local, DEADLINE_POLL), -KOS_EAGAIN);
            EXPECT_EQ(send_far(local, NOW), -KOS_ETIMEDOUT);
            EXPECT_EQ(call_far(local, DEADLINE_POLL), -KOS_EAGAIN);
            EXPECT_EQ(call_far(local, NOW), -KOS_ETIMEDOUT);
            EXPECT_EQ(g_caller->wait_kind, WAIT_NONE);
        }

        // A receive finding no sender answers as a send finding no receiver.
        TEST_F(AmpReplyHold, a_receive_under_poll_with_no_sender_is_refused_with_eagain)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_caller(1, PRIO_RECEIVER, &far);
            uint32_t local = KCAP_INVALID;
            ASSERT_EQ(endpoint_create(&local), 0);
            g_now_ns = NOW;

            for (uint64_t const until : {DEADLINE_POLL, NOW})
            {
                kos_reply_recv_opts opts{};
                kos_reply_recv_opts_init(&opts, local, KOS_RECV_NO_INFO,
                                         kos_monotonic_t{static_cast<int64_t>(until)});
                int32_t const rc = endpoint_reply_recv(
                    KOS_REPLY_NONE, reinterpret_cast<uintptr_t>(g_rbuf),
                    kos_call_lens_pack(0, RECV_CAP), reinterpret_cast<uintptr_t>(&opts));
                if (until == DEADLINE_POLL)
                {
                    EXPECT_EQ(rc, -KOS_EAGAIN);
                }
                else
                {
                    EXPECT_EQ(rc, -KOS_ETIMEDOUT);
                }
            }
            EXPECT_EQ(g_caller->wait_kind, WAIT_NONE);
        }

        // An endpoint whose last receiver left while a HANDOUT holder remains can still be
        // served: a send or a call waits for a receiver under its own deadline, as for a busy one.
        TEST_F(AmpReplyHold, a_send_or_call_only_a_handout_holder_keeps_waits_for_a_receiver)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_caller(1, PRIO_RECEIVER, &far);
            uint32_t local = KCAP_INVALID;
            ASSERT_EQ(endpoint_create(&local), 0);
            {
                IrqLock lock;
                ASSERT_EQ(cap_narrow(g_caller, local, CAP_SIGNAL | CAP_HANDOUT, lock), 0);
            }
            g_now_ns = NOW;

            EXPECT_EQ(send_far(local, DEADLINE_POLL), -KOS_EAGAIN);
            EXPECT_EQ(send_far(local, NOW), -KOS_ETIMEDOUT);
            EXPECT_EQ(call_far(local, DEADLINE_POLL), -KOS_EAGAIN);
            EXPECT_EQ(call_far(local, NOW), -KOS_ETIMEDOUT);
            wake_next_park(deadline_passes);
            EXPECT_EQ(send_far(local, KOS_LIMIT_NONE), -KOS_ETIMEDOUT) << "the send never parked";
            wake_next_park(deadline_passes);
            EXPECT_EQ(call_far(local, KOS_LIMIT_NONE), -KOS_ETIMEDOUT) << "the call never parked";
            EXPECT_EQ(g_caller->wait_kind, WAIT_NONE);
        }

        // An endpoint with no receiver and nobody left to hand one out is dead for good: a send or
        // a call is refused at once, whatever its deadline.
        TEST_F(AmpReplyHold, a_send_or_call_to_an_endpoint_dead_for_good_is_refused_with_econnrefused)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_caller(1, PRIO_RECEIVER, &far);
            uint32_t local = KCAP_INVALID;
            ASSERT_EQ(endpoint_create(&local), 0);
            {
                IrqLock lock;
                ASSERT_EQ(cap_narrow(g_caller, local, CAP_SIGNAL, lock), 0);
            }
            g_now_ns = NOW;

            EXPECT_EQ(send_far(local, KOS_LIMIT_NONE), -KOS_ECONNREFUSED);
            EXPECT_EQ(send_far(local, DEADLINE_POLL), -KOS_ECONNREFUSED);
            EXPECT_EQ(send_far(local, NOW), -KOS_ECONNREFUSED);
            EXPECT_EQ(call_far(local, KOS_LIMIT_NONE), -KOS_ECONNREFUSED);
            EXPECT_EQ(call_far(local, DEADLINE_POLL), -KOS_ECONNREFUSED);
            EXPECT_EQ(g_caller->wait_kind, WAIT_NONE);
        }

        namespace
        {
            uint32_t g_seated_ep = KCAP_INVALID;
            int32_t g_seated_rc = 0;
            uint32_t g_handout = KCAP_INVALID;

            // The handout holder seats a receiver, which takes the parked send.
            void handout_seats_a_receiver(Thread*)
            {
                Thread* const r = seat_pool(2, PRIO_ABOVE);
                attach_caps(r, KICKOS_SEAM_CAP_WIDTH);
                g_seated_ep = give_wait(g_caller, g_handout, r);
                {
                    IrqLock lock;
                    sched::reschedule(nullptr, lock);
                }
                EXPECT_EQ(sched::current(), r);
                kos_reply_recv_opts opts{};
                g_seated_rc = receive(g_seated_ep, &opts, KOS_RECV_NO_INFO);
            }

            void last_handout_closes(Thread*)
            {
                IrqLock lock;
                EXPECT_EQ(handle_close(g_caller, g_handout, lock), 0);
            }
        }

        // The wait ends where a receiver arrives: a send parked on an endpoint nobody receives on
        // is taken by the receiver its handout holder seats.
        TEST_F(AmpReplyHold, a_send_waiting_on_a_handout_endpoint_is_taken_by_the_receiver_it_seats)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_caller(1, PRIO_RECEIVER, &far);
            ASSERT_EQ(endpoint_create(&g_handout), 0);
            {
                IrqLock lock;
                ASSERT_EQ(cap_narrow(g_caller, g_handout, CAP_SIGNAL | CAP_HANDOUT, lock), 0);
            }
            g_seated_rc = 0;
            memset(g_rbuf, POISON, sizeof(g_rbuf));
            wake_next_park(handout_seats_a_receiver);

            EXPECT_EQ(send_far(g_handout, KOS_LIMIT_NONE), static_cast<int32_t>(CALL_LEN));
            EXPECT_EQ(g_seated_rc, static_cast<int32_t>(CALL_LEN));
            EXPECT_TRUE(cbuf_holds(g_rbuf, REQUEST_FILL, CALL_LEN));
        }

        // And it ends refused where the last holder able to hand one out goes.
        TEST_F(AmpReplyHold, a_send_waiting_on_a_handout_endpoint_is_refused_when_the_last_holder_goes)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_caller(1, PRIO_RECEIVER, &far);
            ASSERT_EQ(endpoint_create(&g_handout), 0);
            {
                IrqLock lock;
                ASSERT_EQ(cap_narrow(g_caller, g_handout, CAP_SIGNAL | CAP_HANDOUT, lock), 0);
            }
            uint32_t sender_copy = KCAP_INVALID;
            {
                IrqLock lock;
                CapEntry const* const e = cap_lookup(g_caller, g_handout);
                ASSERT_NE(e, nullptr);
                ASSERT_TRUE(obj_ref_inc(CapType::CAP_ENDPOINT, e->obj, CAP_SIGNAL));
                CapEntry const* const ne = cap_install_at(&g_caller->task->caps, KICKOS_CAP_FIRST_DYNAMIC + 4,
                                                          e->obj, CapType::CAP_ENDPOINT,
                                                          CAP_SIGNAL, KCAP_BADGE_NONE);
                ASSERT_NE(ne, nullptr);
                sender_copy = (static_cast<uint32_t>(ne->gen) << KCAP_INDEX_BITS)
                              | (KICKOS_CAP_FIRST_DYNAMIC + 4);
            }
            wake_next_park(last_handout_closes);

            EXPECT_EQ(send_far(sender_copy, KOS_LIMIT_NONE), -KOS_ECONNREFUSED);
            EXPECT_EQ(call_far(sender_copy, KOS_LIMIT_NONE), -KOS_ECONNREFUSED)
                << "a send after the endpoint died waited";
            EXPECT_EQ(g_caller->wait_kind, WAIT_NONE);
        }

        namespace
        {
            uint32_t g_live_ep = KCAP_INVALID;
            int32_t g_live_rc = 0;

            void live_receiver_takes_and_answers(Thread*)
            {
                kos_reply_recv_opts opts{};
                g_live_rc = receive(g_live_ep, &opts, 0u);
                if (opts.info.reply_to != KOS_REPLY_NONE)
                {
                    EXPECT_EQ(endpoint_reply(opts.info.reply_to,
                                             reinterpret_cast<uintptr_t>(g_rbuf), 1u),
                              0);
                }
            }

            // A receiver parked on the endpoint `local` names in g_caller's table, and dying.
            Thread* park_dying_receiver(uint32_t local, uint32_t* out_ep = nullptr)
            {
                Thread* const dying = seat_pool(2, PRIO_BELOW);
                attach_caps(dying, KICKOS_SEAM_CAP_WIDTH);
                uint32_t const ep = give_wait(g_caller, local, dying);
                if (out_ep != nullptr)
                {
                    *out_ep = ep;
                }
                static kos_reply_recv_opts opts;
                opts = {};
                park_receiver(dying, ep, &opts);
                dying->dying = true;
                return dying;
            }
        }

        // A dying receiver at the head of the queue refuses no call another receiver of the
        // endpoint can take: the call waits, and the live one serves it.
        TEST_F(AmpReplyHold, a_call_meeting_a_dying_receiver_is_served_by_a_live_one)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_caller(1, PRIO_RECEIVER, &far);
            uint32_t local = KCAP_INVALID;
            ASSERT_EQ(endpoint_create(&local), 0);
            ASSERT_NO_FATAL_FAILURE(park_dying_receiver(local));
            Thread* const live = seat_pool(3, PRIO_BELOW);
            attach_caps(live, KICKOS_SEAM_CAP_WIDTH);
            g_live_ep = give_wait(g_caller, local, live);
            g_live_rc = 0;
            wake_next_park(live_receiver_takes_and_answers);

            EXPECT_EQ(call_far(local, KOS_LIMIT_NONE), 1);
            EXPECT_EQ(g_live_rc, static_cast<int32_t>(CALL_LEN)) << "the live one took nothing";
        }

        namespace
        {
            Thread* g_dying = nullptr;
            uint32_t g_dying_ep = KCAP_INVALID;

            // What the dying receiver's exit does: its park unwinds, and its WAIT goes.
            void dying_receiver_leaves(Thread*)
            {
                IrqLock lock;
                (void)thread_abort_park_no_resched(g_dying, -KOS_ECANCELED, lock);
                EXPECT_EQ(handle_close(g_dying, g_dying_ep, lock), 0);
            }
        }

        // The control: with the dying receiver the endpoint's last holder, the call waits for its
        // fate and is refused when that receiver's WAIT goes.
        TEST_F(AmpReplyHold, a_call_meeting_its_endpoints_only_receiver_dying_is_refused_when_it_goes)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_caller(1, PRIO_RECEIVER, &far);
            uint32_t local = KCAP_INVALID;
            ASSERT_EQ(endpoint_create(&local), 0);
            ASSERT_NO_FATAL_FAILURE(g_dying = park_dying_receiver(local, &g_dying_ep));
            {
                IrqLock lock;
                ASSERT_EQ(cap_narrow(g_caller, local, CAP_SIGNAL, lock), 0);
            }
            wake_next_park(dying_receiver_leaves);

            EXPECT_EQ(call_far(local, KOS_LIMIT_NONE), -KOS_ECONNREFUSED);
            EXPECT_EQ(g_caller->wait_kind, WAIT_NONE);
        }

        TEST_F(AmpReplyHold, a_blocking_far_send_to_a_full_ring_waits_for_a_slot_and_publishes)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_caller(1, PRIO_RECEIVER, &far);
            fill_outbound(far);
            ASSERT_FALSE(HasFailure());
            uint32_t const head = outbound_ring().head.v[OUTBOUND.index].load();
            uint32_t const refused = amp::counts(ME).of[KOS_AMP_COUNT_SEND_REFUSED].load();
            wake_next_park(unrelated_doorbell_then_peer_frees_a_slot_then_acks);

            int32_t const rc = send_far(far, KOS_LIMIT_NONE);

            EXPECT_EQ(rc, static_cast<int32_t>(CALL_LEN));
            EXPECT_EQ(outbound_ring().head.v[OUTBOUND.index].load(), head + 1u);
            EXPECT_TRUE(published_at(head, g_acked_tag));
            EXPECT_EQ(g_caller->wait_kind, WAIT_NONE);
            EXPECT_EQ(amp::counts(ME).of[KOS_AMP_COUNT_SEND_REFUSED].load(), refused)
                << "a wait for a slot was counted as a refusal";
        }

        TEST_F(AmpReplyHold, a_blocking_far_call_to_a_full_ring_waits_for_a_slot_then_its_reply)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_caller(1, PRIO_RECEIVER, &far);
            fill_outbound(far);
            ASSERT_FALSE(HasFailure());
            poison_cbuf();
            uint32_t const head = outbound_ring().head.v[OUTBOUND.index].load();
            kos_reply_t const last = g_caller->call_id;
            uint32_t const refused = amp::counts(ME).of[KOS_AMP_COUNT_SEND_REFUSED].load();
            wake_next_park(peer_frees_a_slot_then_replies);

            int32_t const rc = call(far);

            EXPECT_EQ(rc, static_cast<int32_t>(REPLY_LEN));
            EXPECT_TRUE(cbuf_holds(g_cbuf, REPLY_FILL, REPLY_LEN));
            EXPECT_EQ(outbound_ring().head.v[OUTBOUND.index].load(), head + 1u);
            EXPECT_EQ(g_caller->call_id, last + REPLY_CALL_STEP)
                << "the wait for a slot spent a sequence";
            EXPECT_EQ(g_caller->far_hold, 0u);
            EXPECT_EQ(amp::counts(ME).of[KOS_AMP_COUNT_SEND_REFUSED].load(), refused)
                << "a wait for a slot was counted as a refusal";
        }

        TEST_F(AmpReplyHold, a_far_call_whose_deadline_passes_waiting_for_a_slot_publishes_nothing)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_caller(1, PRIO_RECEIVER, &far);
            fill_outbound(far);
            ASSERT_FALSE(HasFailure());
            poison_cbuf();
            uint32_t const head = outbound_ring().head.v[OUTBOUND.index].load();
            kos_reply_t const last = g_caller->call_id;
            uint32_t const sent = amp::counts(ME).of[KOS_AMP_COUNT_SENT].load();
            wake_next_park(deadline_passes);

            int32_t const rc = call(far);

            EXPECT_EQ(rc, -KOS_ETIMEDOUT);
            EXPECT_EQ(outbound_ring().head.v[OUTBOUND.index].load(), head);
            EXPECT_EQ(amp::counts(ME).of[KOS_AMP_COUNT_SENT].load(), sent);
            EXPECT_EQ(g_caller->call_id, last);
            EXPECT_EQ(g_caller->far_hold, 0u);
            EXPECT_TRUE(cbuf_holds(g_cbuf, REQUEST_FILL, CALL_LEN));
        }

        // A port the peer never takes a send on fills its own share of the call ring and no more:
        // a call to another of the peer's ports is still published, and its reply lands.
        TEST_F(AmpReplyHold, a_port_the_peer_takes_nothing_on_leaves_its_other_ports_their_slots)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_caller(1, PRIO_RECEIVER, &far);
            uint32_t second = KCAP_INVALID;
            {
                IrqLock lock;
                ASSERT_EQ(amp_endpoint_mint(g_caller, PEER, PORT_SECOND, CAP_SIGNAL, &second), 0);
            }
            fill_outbound(far);
            ASSERT_FALSE(HasFailure());
            wake_next_park(deadline_passes);
            EXPECT_EQ(send_far(far, KOS_LIMIT_NONE), -KOS_ETIMEDOUT)
                << "the port's share has no end";
            EXPECT_EQ(outbound_used(), OUTBOUND.slots);

            poison_cbuf();
            g_call_lane = OUTBOUND_SECOND;
            wake_next_park(reply_arrives);
            EXPECT_EQ(call(second), static_cast<int32_t>(REPLY_LEN))
                << "a call to another port met the full share";
            EXPECT_TRUE(cbuf_holds(g_cbuf, REPLY_FILL, REPLY_LEN));
            EXPECT_EQ(g_caller->far_hold, 0u);
        }

        // Killed while it waits, the sender leaves the ring as it found it, and the slot the peer
        // frees afterwards takes the next publication.
        TEST_F(AmpReplyHold, a_far_sender_killed_while_waiting_for_a_slot_leaves_the_ring_intact)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_caller(1, PRIO_RECEIVER, &far);
            fill_outbound(far);
            ASSERT_FALSE(HasFailure());
            uint32_t const head = outbound_ring().head.v[OUTBOUND.index].load();
            uint32_t const sent = amp::counts(ME).of[KOS_AMP_COUNT_SENT].load();
            wake_next_park(killed_while_waiting);

            int32_t const rc = send_far(far, KOS_LIMIT_NONE);

            EXPECT_EQ(rc, -KOS_ECANCELED);
            EXPECT_EQ(g_caller->wait_kind, WAIT_NONE);
            EXPECT_EQ(outbound_ring().head.v[OUTBOUND.index].load(), head);
            EXPECT_EQ(amp::counts(ME).of[KOS_AMP_COUNT_SENT].load(), sent);

            peer_frees_a_slot(g_caller);
            EXPECT_EQ(g_caller->state, ThreadState::RUNNING);
            EXPECT_EQ(outbound_used(), OUTBOUND.slots - 1u);
            IrqLock lock;
            EXPECT_EQ(amp::send(PEER, PORT_FAR, STRAY_TAG, KCAP_BADGE_NONE, g_cbuf, CALL_LEN),
                      amp::Sent::OK);
            EXPECT_EQ(outbound_used(), OUTBOUND.slots);
        }

        // --- the endpoint a waiting sender named goes away ---------------------------------
        // Nothing pins the far endpoint while its sender waits: its capability is closed and
        // its slot reused for a far endpoint toward another node, whose ring is full.
        namespace
        {
            uint32_t g_far_closed = KCAP_INVALID;
            Thread* g_other_holder = nullptr;
            Endpoint* g_far_before = nullptr;
            Endpoint* g_far_reused = nullptr;

            Endpoint* resolve(Thread* t, uint32_t cap)
            {
                IrqLock lock;
                int err = 0;
                return static_cast<Endpoint*>(
                    cap_resolve_e(t, cap, CapType::CAP_ENDPOINT, CAP_SIGNAL, &err));
            }

            void close_and_reuse_the_endpoint(Thread* parked)
            {
                {
                    IrqLock lock;
                    Endpoint* filler = nullptr;
                    while (endpoint_slot_claim(nullptr, &filler) >= 0)
                    {
                    }
                    EXPECT_EQ(handle_close(parked, g_far_closed, lock), 0);
                    uint32_t reused = KCAP_INVALID;
                    EXPECT_EQ(amp_endpoint_mint(g_other_holder, OTHER, PORT_OTHER, CAP_SIGNAL,
                                                &reused),
                              0);
                    int err = 0;
                    g_far_reused = static_cast<Endpoint*>(cap_resolve_e(
                        g_other_holder, reused, CapType::CAP_ENDPOINT, CAP_SIGNAL, &err));
                }
                fill_other();
            }

            void reused_then_peer_frees_a_slot(Thread* parked)
            {
                close_and_reuse_the_endpoint(parked);
                peer_frees_a_slot(parked);
            }

            void reused_then_other_frees_a_slot(Thread* parked)
            {
                close_and_reuse_the_endpoint(parked);
                other_frees_a_slot();
                EXPECT_EQ(parked->state, ThreadState::BLOCKED)
                    << "a slot of the reused endpoint's ring woke the sender";
                peer_frees_a_slot(parked);
            }

            Thread* seat_sender_and_holder(uint32_t* out_far)
            {
                g_other_holder = seat_pool(2, PRIO_BELOW);
                attach_caps(g_other_holder, KICKOS_SEAM_CAP_WIDTH);
                Thread* const c = seat_caller(1, PRIO_RECEIVER, out_far);
                g_far_closed = *out_far;
                g_far_before = resolve(c, *out_far);
                g_far_reused = nullptr;
                return c;
            }
        }

        TEST_F(AmpReplyHold, a_waiting_sender_whose_endpoint_was_reused_wakes_on_its_own_node)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_sender_and_holder(&far);
            fill_outbound(far);
            ASSERT_FALSE(HasFailure());
            uint32_t const head = outbound_ring().head.v[OUTBOUND.index].load();
            wake_next_park(reused_then_peer_frees_a_slot);

            int32_t const rc = send_far(far, KOS_LIMIT_NONE);

            ASSERT_EQ(g_far_reused, g_far_before) << "the mint took another slot";
            EXPECT_EQ(rc, -KOS_EBADF) << "the sender stayed parked on the reused slot's ring";
            EXPECT_EQ(g_caller->wait_kind, WAIT_NONE);
            EXPECT_EQ(outbound_ring().head.v[OUTBOUND.index].load(), head);
            EXPECT_EQ(other_ring().head.v[OTHER_LANE.index].load()
                          - other_ring().tail.v[OTHER_LANE.index].load(),
                      OTHER_LANE.slots);
        }

        TEST_F(AmpReplyHold, a_waiting_sender_whose_endpoint_was_reused_ignores_the_new_node)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_sender_and_holder(&far);
            fill_outbound(far);
            ASSERT_FALSE(HasFailure());
            wake_next_park(reused_then_other_frees_a_slot);

            int32_t const rc = send_far(far, KOS_LIMIT_NONE);

            ASSERT_EQ(g_far_reused, g_far_before) << "the mint took another slot";
            EXPECT_EQ(rc, -KOS_EBADF);
            EXPECT_EQ(g_caller->wait_kind, WAIT_NONE);
        }

        // --- many senders waiting ----------------------------------------------------------
        namespace
        {
            constexpr uint8_t PRIO_RUNNING = 30;

            // A sender parked for a slot of the full lane `lane` of the ring toward `node`, as
            // far_send_or_park leaves it, on a thread that is not running.
            Thread* far_waiter(int slot, uint8_t prio, uint32_t node, amp::Lane const& lane)
            {
                Thread* const t = seat_pool(slot, prio);
                IrqLock lock;
                uint32_t tail = 0;
                EXPECT_EQ(amp::call_ring_room(node, lane.index, &tail), 0u) << "node " << node;
                testfix::seat_blocked(t);
                policy_on_remove(t);
                t->wait_queue = nullptr;
                t->wait_kind = WAIT_EP_FAR_SEND;
                t->wait_obj = nullptr;
                t->wait_result = WAIT_RESULT_POISON;
                endpoint_far_send_seat(t, node, lane.index, tail);
                return t;
            }

            Thread* run_above_the_waiters()
            {
                Thread* const t = seat_pool(0, PRIO_RUNNING);
                IrqLock lock;
                sched::reschedule(nullptr, lock);
                return t;
            }

            void fill_raw(amp::Ring& r, amp::Lane const& lane)
            {
                r.head.v[lane.index].store(r.tail.v[lane.index].load() + lane.slots);
            }

            void give_back(amp::Ring& r, amp::Lane const& lane, uint32_t n)
            {
                r.tail.v[lane.index].store(r.tail.v[lane.index].load() + n);
            }

            bool slot_woken(Thread const* t)
            {
                return t->state == ThreadState::READY and t->wait_kind == WAIT_NONE
                       and t->wait_result == 0;
            }

            bool still_waiting(Thread const* t)
            {
                return t->state == ThreadState::BLOCKED and t->wait_kind == WAIT_EP_FAR_SEND;
            }
        }

        TEST_F(AmpHold, a_doorbell_wakes_as_many_senders_as_slots_came_back_by_priority_then_park)
        {
            run_above_the_waiters();
            fill_raw(outbound_ring(), OUTBOUND);
            Thread* const first = far_waiter(1, PRIO_BELOW, PEER, OUTBOUND);
            Thread* const high = far_waiter(2, PRIO_RECEIVER, PEER, OUTBOUND);
            Thread* const second = far_waiter(3, PRIO_BELOW, PEER, OUTBOUND);
            ASSERT_EQ(endpoint_far_send_waiting(PEER, OUTBOUND.index), 3u);

            give_back(outbound_ring(), OUTBOUND, 2u);
            doorbell();

            EXPECT_TRUE(slot_woken(high));
            EXPECT_TRUE(slot_woken(first));
            EXPECT_TRUE(still_waiting(second)) << "more senders woke than slots came back";
            EXPECT_EQ(endpoint_far_send_waiting(PEER, OUTBOUND.index), 1u);

            doorbell();
            EXPECT_TRUE(still_waiting(second)) << "a doorbell that gave nothing back woke one";
            EXPECT_EQ(endpoint_far_send_waiting(PEER, OUTBOUND.index), 1u);
        }

        // A tail the peer moved out of range refuses the ring, and every waiter of its lane
        // wakes at once, the other node's left waiting.
        TEST_F(AmpHold, a_refused_ring_wakes_every_waiter_of_its_lane)
        {
            run_above_the_waiters();
            fill_raw(outbound_ring(), OUTBOUND);
            fill_raw(other_ring(), OTHER_LANE);
            Thread* const low = far_waiter(1, PRIO_BELOW, PEER, OUTBOUND);
            Thread* const high = far_waiter(2, PRIO_RECEIVER, PEER, OUTBOUND);
            Thread* const other = far_waiter(3, PRIO_BELOW, OTHER, OTHER_LANE);
            Thread* const last = far_waiter(4, PRIO_BELOW, PEER, OUTBOUND);

            give_back(outbound_ring(), OUTBOUND, UINT32_MAX);
            doorbell();

            EXPECT_TRUE(slot_woken(low));
            EXPECT_TRUE(slot_woken(high));
            EXPECT_TRUE(slot_woken(last));
            EXPECT_TRUE(still_waiting(other)) << "a refused ring woke another node's sender";
            EXPECT_EQ(endpoint_far_send_waiting(PEER, OUTBOUND.index), 0u);
            EXPECT_EQ(endpoint_far_send_waiting(OTHER, OTHER_LANE.index), 1u);
        }

        TEST_F(AmpHold, a_partial_wake_keeps_each_nodes_waiters_apart)
        {
            run_above_the_waiters();
            fill_raw(outbound_ring(), OUTBOUND);
            fill_raw(other_ring(), OTHER_LANE);
            Thread* const peer_first = far_waiter(1, PRIO_BELOW, PEER, OUTBOUND);
            Thread* const other = far_waiter(2, PRIO_BELOW, OTHER, OTHER_LANE);
            Thread* const peer_second = far_waiter(3, PRIO_BELOW, PEER, OUTBOUND);

            give_back(outbound_ring(), OUTBOUND, 1u);
            doorbell();
            EXPECT_TRUE(slot_woken(peer_first));
            EXPECT_TRUE(still_waiting(other));
            EXPECT_TRUE(still_waiting(peer_second));
            EXPECT_EQ(endpoint_far_send_waiting(PEER, OUTBOUND.index), 1u);
            EXPECT_EQ(endpoint_far_send_waiting(OTHER, OTHER_LANE.index), 1u);

            give_back(other_ring(), OTHER_LANE, 1u);
            doorbell();
            EXPECT_TRUE(slot_woken(other));
            EXPECT_TRUE(still_waiting(peer_second));
            EXPECT_EQ(endpoint_far_send_waiting(PEER, OUTBOUND.index), 1u);
            EXPECT_EQ(endpoint_far_send_waiting(OTHER, OTHER_LANE.index), 0u);

            give_back(outbound_ring(), OUTBOUND, 1u);
            doorbell();
            EXPECT_TRUE(slot_woken(peer_second));
            EXPECT_EQ(endpoint_far_send_waiting(PEER, OUTBOUND.index), 0u);
            EXPECT_EQ(endpoint_far_send_waiting(OTHER, OTHER_LANE.index), 0u);
        }

        // A slot one port's lane gives back wakes that lane's waiters and no other's, the two
        // ports leading to the same node.
        TEST_F(AmpHold, a_partial_wake_keeps_each_lanes_waiters_apart)
        {
            run_above_the_waiters();
            fill_raw(outbound_ring(), OUTBOUND);
            fill_raw(outbound_ring(), OUTBOUND_SECOND);
            Thread* const port = far_waiter(1, PRIO_BELOW, PEER, OUTBOUND);
            Thread* const second = far_waiter(2, PRIO_RECEIVER, PEER, OUTBOUND_SECOND);

            give_back(outbound_ring(), OUTBOUND, 1u);
            doorbell();

            EXPECT_TRUE(slot_woken(port));
            EXPECT_TRUE(still_waiting(second)) << "a slot of another port's lane woke the sender";
            EXPECT_EQ(endpoint_far_send_waiting(PEER, OUTBOUND.index), 0u);
            EXPECT_EQ(endpoint_far_send_waiting(PEER, OUTBOUND_SECOND.index), 1u);

            give_back(outbound_ring(), OUTBOUND_SECOND, 1u);
            doorbell();
            EXPECT_TRUE(slot_woken(second));
            EXPECT_EQ(endpoint_far_send_waiting(PEER, OUTBOUND_SECOND.index), 0u);
        }

        TEST_F(AmpHold, a_cancel_or_a_timeout_leaves_no_far_slot_wait_behind)
        {
            Thread* const running = run_above_the_waiters();
            fill_raw(outbound_ring(), OUTBOUND);
            Thread* const timed = far_waiter(1, PRIO_BELOW, PEER, OUTBOUND);
            Thread* const killed = far_waiter(2, PRIO_BELOW, PEER, OUTBOUND);
            ASSERT_EQ(endpoint_far_send_waiting(PEER, OUTBOUND.index), 2u);

            thread_abort_park(timed, -KOS_ETIMEDOUT, kickos::IrqLock());
            thread_cancel_kind(killed, CANCEL_KILL, kickos::IrqLock());
            EXPECT_EQ(endpoint_far_send_waiting(PEER, OUTBOUND.index), 0u);
            EXPECT_EQ(timed->wait_kind, WAIT_NONE);
            EXPECT_EQ(timed->wait_result, -KOS_ETIMEDOUT);
            EXPECT_EQ(killed->wait_kind, WAIT_NONE);
            EXPECT_EQ(killed->wait_result, -KOS_ECANCELED);

            give_back(outbound_ring(), OUTBOUND, 1u);
            doorbell();
            EXPECT_EQ(timed->wait_result, -KOS_ETIMEDOUT) << "the wake reached a sender gone";
            EXPECT_EQ(killed->wait_result, -KOS_ECANCELED) << "the wake reached a sender gone";
            EXPECT_EQ(sched::current(), running);
        }

        // A woken sender that dies before it publishes hands its slot to the next waiter.
        TEST_F(AmpHold, a_woken_sender_slain_before_it_publishes_hands_its_slot_on)
        {
            Thread* const running = run_above_the_waiters();
            fill_raw(outbound_ring(), OUTBOUND);
            Thread* const woken = far_waiter(1, PRIO_RECEIVER, PEER, OUTBOUND);
            Thread* const next = far_waiter(2, PRIO_BELOW, PEER, OUTBOUND);
            give_back(outbound_ring(), OUTBOUND, 1u);
            doorbell();
            ASSERT_TRUE(slot_woken(woken));
            ASSERT_TRUE(still_waiting(next));
            {
                IrqLock lock;
                thread_cancel_kind(woken, CANCEL_SLAY, lock);
                sched::set_prio(running, PRIO_BELOW, lock);
                sched::reschedule(nullptr, lock);
            }
            ASSERT_EQ(sched::current(), woken);
            run_noreturn(slay_exit);

            EXPECT_TRUE(slot_woken(next)) << "the slot the slain sender was woken for is lost";
            EXPECT_EQ(endpoint_far_send_waiting(PEER, OUTBOUND.index), 0u);
        }

        // One whose endpoint is gone by the time it wakes publishes nothing either.
        TEST_F(AmpReplyHold, a_woken_sender_that_can_no_longer_send_hands_its_slot_on)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_sender_and_holder(&far);
            fill_outbound(far);
            ASSERT_FALSE(HasFailure());
            Thread* const next = far_waiter(3, PRIO_BELOW, PEER, OUTBOUND);
            wake_next_park(reused_then_peer_frees_a_slot);

            EXPECT_EQ(send_far(far, KOS_LIMIT_NONE), -KOS_EBADF);
            EXPECT_TRUE(slot_woken(next)) << "the slot the refused sender was woken for is lost";
            EXPECT_EQ(endpoint_far_send_waiting(PEER, OUTBOUND.index), 0u);
        }

        namespace
        {
            void parked_again_until_a_slot_comes_back(Thread* parked)
            {
                EXPECT_EQ(parked->wait_kind, WAIT_EP_FAR_SEND) << "the sender lost its slot";
                EXPECT_EQ(endpoint_far_send_waiting(PEER, OUTBOUND.index), 1u);
                kickos_amp_node_service();
                EXPECT_EQ(parked->state, ThreadState::BLOCKED)
                    << "a doorbell that gave nothing back woke the sender again";
                peer_frees_a_slot(parked);
                wake_next_park(ack_arrives);
            }

            void slot_taken_before_the_woken_sender_runs(Thread* parked)
            {
                peer_frees_a_slot(parked);
                EXPECT_EQ(parked->wait_kind, WAIT_NONE);
                IrqLock lock;
                EXPECT_EQ(amp::send(PEER, PORT_FAR, STRAY_TAG, KCAP_BADGE_NONE, g_cbuf,
                                    CALL_LEN),
                          amp::Sent::OK);
                wake_next_park(parked_again_until_a_slot_comes_back);
            }
        }

        // A woken sender whose slot a fresh publication took parks again, and only a slot given
        // back wakes it.
        TEST_F(AmpReplyHold, a_woken_sender_that_lost_its_slot_parks_again_until_the_next)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_caller(1, PRIO_RECEIVER, &far);
            fill_outbound(far);
            ASSERT_FALSE(HasFailure());
            uint32_t const head = outbound_ring().head.v[OUTBOUND.index].load();
            wake_next_park(slot_taken_before_the_woken_sender_runs);

            int32_t const rc = send_far(far, KOS_LIMIT_NONE);

            EXPECT_EQ(rc, static_cast<int32_t>(CALL_LEN));
            EXPECT_EQ(outbound_ring().head.v[OUTBOUND.index].load(), head + 2u);
            EXPECT_EQ(endpoint_far_send_waiting(PEER, OUTBOUND.index), 0u);
        }

        TEST_F(AmpReplyHold, a_far_sender_that_left_its_wait_is_no_longer_counted)
        {
            uint32_t far = KCAP_INVALID;
            g_caller = seat_caller(1, PRIO_RECEIVER, &far);
            fill_outbound(far);
            ASSERT_FALSE(HasFailure());
            wake_next_park(deadline_passes);
            EXPECT_EQ(send_far(far, KOS_LIMIT_NONE), -KOS_ETIMEDOUT);
            EXPECT_EQ(endpoint_far_send_waiting(PEER, OUTBOUND.index), 0u);
            wake_next_park(killed_while_waiting);
            EXPECT_EQ(call(far), -KOS_ECANCELED);
            EXPECT_EQ(endpoint_far_send_waiting(PEER, OUTBOUND.index), 0u);
        }

        // --- the reply guard ---------------------------------------------------------------
        // Each case ends on the caller's own tag over the same staging, the control.
        namespace
        {
            void expect_still_parked(Thread const* c)
            {
                EXPECT_EQ(c->state, ThreadState::BLOCKED) << "a hostile reply woke the caller";
                EXPECT_EQ(c->far_hold, 0u) << "a hostile reply was handed to the caller";
                EXPECT_EQ(c->call_state, CALL_REPLY_WAIT);
                EXPECT_EQ(c->wait_kind, WAIT_EP_FAR_REPLY);
            }

            void hostile_reply_is_dropped(Thread const* c, amp::ReplyTag const& tag)
            {
                uint32_t const drops = amp::counts(ME).of[KOS_AMP_COUNT_REPLY_DROP].load();
                peer_replies(tag);
                uint32_t const tail_before = reply_ring().tail.v[0].load();
                doorbell();
                EXPECT_EQ(amp::counts(ME).of[KOS_AMP_COUNT_REPLY_DROP].load(), drops + 1u)
                    << "the refusal was not counted";
                EXPECT_EQ(reply_ring().tail.v[0].load(), tail_before + 1u)
                    << "a reply nobody lands was left holding the ring";
                expect_still_parked(c);
            }

            void own_reply_completes(Thread const* c, amp::ReplyTag const& tag)
            {
                uint32_t const drops = amp::counts(ME).of[KOS_AMP_COUNT_REPLY_DROP].load();
                peer_replies(tag);
                uint32_t const tail_before = reply_ring().tail.v[0].load();
                doorbell();
                EXPECT_EQ(c->state, ThreadState::READY) << "the control did not complete";
                EXPECT_NE(c->far_hold, 0u);
                EXPECT_EQ(c->wait_result, static_cast<intptr_t>(REPLY_LEN));
                EXPECT_EQ(amp::counts(ME).of[KOS_AMP_COUNT_REPLY_DROP].load(), drops);
                EXPECT_EQ(reply_ring().tail.v[0].load(), tail_before);
            }
        }

        TEST_F(AmpReplyHold, a_reply_naming_a_thread_not_parked_in_a_call_is_dropped)
        {
            Thread* above = nullptr;
            amp::ReplyTag tag = {};
            Thread* const c = parked_behind(&above, &tag);
            ASSERT_FALSE(HasFailure());
            amp::ReplyTag const running = amp::reply_tag(above->call_id);

            hostile_reply_is_dropped(c, running);
            EXPECT_EQ(above->state, ThreadState::RUNNING);
            EXPECT_EQ(above->far_hold, 0u);

            own_reply_completes(c, tag);
        }

        TEST_F(AmpReplyHold, a_reply_from_a_node_the_caller_did_not_call_is_refused)
        {
            Thread* above = nullptr;
            amp::ReplyTag tag = {};
            Thread* const c = parked_behind(&above, &tag);
            ASSERT_FALSE(HasFailure());
            constexpr uint32_t HOLD = 3u;
            uint32_t const strangers[] = {ME, PEER + 1u};
            for (uint32_t from : strangers)
            {
                IrqLock lock;
                EXPECT_FALSE(endpoint_far_reply_deliver(from, tag, HOLD, REPLY_LEN, false, lock))
                    << "node " << from;
            }
            expect_still_parked(c);

            {
                IrqLock lock;
                EXPECT_TRUE(endpoint_far_reply_deliver(PEER, tag, HOLD, REPLY_LEN, false, lock))
                    << "the control does not complete";
            }
            EXPECT_EQ(c->state, ThreadState::READY);
            EXPECT_EQ(c->far_hold, HOLD + 1u);
        }

        TEST_F(AmpReplyHold, a_reply_one_call_ahead_is_dropped)
        {
            Thread* above = nullptr;
            amp::ReplyTag tag = {};
            Thread* const c = parked_behind(&above, &tag);
            ASSERT_FALSE(HasFailure());

            hostile_reply_is_dropped(c, {tag.thread + 0x100u, tag.seq});

            own_reply_completes(c, tag);
        }

        // The low word left standing: a guard validating that word alone takes it.
        TEST_F(AmpReplyHold, a_reply_whose_count_differs_in_the_high_word_is_dropped)
        {
            Thread* above = nullptr;
            amp::ReplyTag tag = {};
            Thread* const c = parked_behind(&above, &tag);
            ASSERT_FALSE(HasFailure());

            hostile_reply_is_dropped(c, {tag.thread, tag.seq + 1u});

            own_reply_completes(c, tag);
        }

        // --- the far mint ----------------------------------------------------------------
        TEST_F(AmpHold, the_far_mint_refuses_the_reply_port_and_mints_a_service)
        {
            Thread* const c = seat_pool(1, PRIO_RECEIVER);
            attach_caps(c, KICKOS_SEAM_CAP_WIDTH);
            IrqLock lock;
            uint32_t cap = 0u;
            EXPECT_EQ(amp_endpoint_mint(c, PEER, amp::PORT_REPLY, CAP_SIGNAL, &cap), -KOS_EINVAL);
            EXPECT_EQ(cap, KCAP_INVALID);
            EXPECT_EQ(amp_endpoint_mint(c, ME, PORT_SERVED, CAP_SIGNAL, &cap), -KOS_EINVAL)
                << "a far endpoint was minted on this node itself";
            EXPECT_EQ(amp_endpoint_mint(c, PEER, PORT_UNMINTED, CAP_SIGNAL, &cap), -KOS_EINVAL);
            EXPECT_EQ(amp_endpoint_mint(c, PEER, 0u, CAP_SIGNAL, &cap), -KOS_EINVAL)
                << "port 0 was minted where the partition names it for nobody";

            EXPECT_EQ(amp_endpoint_mint(c, PEER, PORT_SECOND, CAP_SIGNAL, &cap), 0);
            EXPECT_NE(cap, KCAP_INVALID);
            EXPECT_EQ(amp_endpoint_mint(c, PEER, PORT_FAR, CAP_SIGNAL, &cap), 0);
            EXPECT_NE(cap, KCAP_INVALID);
            Endpoint const* const far = kernel().endpoints.resolve(cap_lookup(c, cap)->obj);
            ASSERT_NE(far, nullptr);
            EXPECT_EQ(far->recv_holders, 0u) << "a far endpoint has no receiver on this node";
        }

        TEST_F(AmpHold, a_fresh_endpoint_receives_through_its_creator)
        {
            Thread* const c = seat_pool(1, PRIO_RECEIVER);
            attach_caps(c, KICKOS_SEAM_CAP_WIDTH);
            {
                IrqLock lock;
                sched::reschedule(nullptr, lock);
            }
            ASSERT_EQ(sched::current(), c);
            uint32_t cap = KCAP_INVALID;
            ASSERT_EQ(endpoint_create(&cap), 0);
            IrqLock lock;
            CapEntry const* const e = cap_lookup(c, cap);
            ASSERT_NE(e, nullptr);
            EXPECT_EQ(e->rights, static_cast<uint32_t>(CAP_RIGHTS_ALL));
            Endpoint const* const ep = kernel().endpoints.resolve(e->obj);
            ASSERT_NE(ep, nullptr);
            EXPECT_EQ(ep->recv_holders, 1u) << "the creator is a receiver";
            EXPECT_EQ(ep->handout_holders, 1u) << "and a handout holder";
            EXPECT_EQ(kernel().endpoints.refs()[kernel().endpoints.index_of(ep)], 1u);
            EXPECT_TRUE(endpoint_servable(ep)) << "so a caller parks for it";
        }

        // The pool full but for the far endpoint's slot, so the create after its close lands
        // there: it must not carry the far route.
        TEST_F(AmpHold, a_far_endpoint_slot_freed_and_created_again_is_local)
        {
            uint32_t far = KCAP_INVALID;
            Thread* const c = seat_caller(1, PRIO_RECEIVER, &far);
            ASSERT_EQ(sched::current(), c);
            Endpoint* far_ep = nullptr;
            {
                IrqLock lock;
                int err = 0;
                far_ep = static_cast<Endpoint*>(
                    cap_resolve_e(c, far, CapType::CAP_ENDPOINT, CAP_SIGNAL, &err));
                ASSERT_NE(far_ep, nullptr);
                ASSERT_TRUE(endpoint_is_far(far_ep));
                Endpoint* filler = nullptr;
                while (endpoint_slot_claim(nullptr, &filler) >= 0)
                {
                }
                ASSERT_EQ(handle_close(c, far, lock), 0);
            }
            uint32_t local = KCAP_INVALID;
            ASSERT_EQ(endpoint_create(&local), 0);
            Endpoint* reused = nullptr;
            {
                IrqLock lock;
                int err = 0;
                reused = static_cast<Endpoint*>(
                    cap_resolve_e(c, local, CapType::CAP_ENDPOINT, CAP_SIGNAL, &err));
            }
            ASSERT_EQ(reused, far_ep) << "the create took another slot, so nothing was reused";
            EXPECT_FALSE(endpoint_is_far(reused)) << "the reused slot still carries the far route";

            uint32_t const out_head = outbound_ring().head.v[OUTBOUND.index].load();
            uint32_t const sent = amp::counts(ME).of[KOS_AMP_COUNT_SENT].load();
            EXPECT_EQ(endpoint_send(local, reinterpret_cast<uintptr_t>(g_cbuf), CALL_LEN, 0u),
                      -KOS_EAGAIN);
            EXPECT_EQ(outbound_ring().head.v[OUTBOUND.index].load(), out_head)
                << "the send crossed to the peer";
            EXPECT_EQ(amp::counts(ME).of[KOS_AMP_COUNT_SENT].load(), sent);
        }

        // --- the register fastpath at a node's posture -----------------------------------
        // A far endpoint falls through the fastpath to endpoint_call, whose far arm parks the
        // caller WITH a continuation; the fastpath's own park has none, and parks only a local
        // caller. Both are what lets a reply hold be landed at all.
        namespace
        {
            struct FastStage
            {
                Thread* c;
                Thread* w;
                Endpoint* ep;
                uint32_t cap;
                uint32_t args[KOS_CALL_REG_WORDS + 3];
                uint32_t recv_buf[KOS_CALL_REG_WORDS];
                kos_recv_info info;
            };
            FastStage g_fs;

            // A caller on a local endpoint whose one receiver is parked: the staging the fastpath
            // completes on.
            void stage_fast()
            {
                memset(&g_fs, 0, sizeof(g_fs));
                g_fs.c = seat_pool(1, PRIO_RECEIVER);
                attach_caps(g_fs.c, KICKOS_SEAM_CAP_WIDTH);
                g_fs.ep = endpoint();
                g_fs.ep->recv_holders = 1;
                int const obj =
                    kernel().endpoints.handle_for(kernel().endpoints.index_of(g_fs.ep));
                ASSERT_EQ(cap_install(g_fs.c, obj, CapType::CAP_ENDPOINT, CAP_SIGNAL, &g_fs.cap),
                          0);
                g_fs.w = spawn(0, PRIO_RECEIVER);
                attach_caps(g_fs.w, KICKOS_SEAM_CAP_WIDTH);
                {
                    IrqLock lock;
                    testfix::seat_blocked(g_fs.w);
                    policy_on_remove(g_fs.w);
                    g_fs.w->wait_queue = &g_fs.ep->recv_waiters;
                    g_fs.w->wait_kind = WAIT_EP_RECV;
                    g_fs.w->wait_obj = g_fs.ep;
                    g_fs.w->ipc.buf = reinterpret_cast<uintptr_t>(g_fs.recv_buf);
                    g_fs.w->ipc.len = sizeof(g_fs.recv_buf);
                    g_fs.w->ipc.badge_out = reinterpret_cast<uintptr_t>(&g_fs.info);
                    g_fs.ep->recv_waiters.push_back(&g_fs.w->link);
                    sched::reschedule(nullptr, lock);
                }
                ASSERT_EQ(sched::current(), g_fs.c);
                g_fs.args[0] = KOS_SYS_CALL_REG;
                g_fs.args[1] = g_fs.cap;
                g_fs.args[2] = static_cast<uint32_t>(kos_call_lens_pack(4, KOS_CALL_REG_BYTES));
            }
        }

        // THE CONTROL AND THE CLAIM ON ONE STAGING: the local call completes, and the same
        // endpoint named far refuses with nothing touched. A far endpoint holds no local receiver
        // in any state the kernel presents, so the receiver here is what isolates the far clause
        // from the dead-endpoint one behind it.
        TEST_F(AmpReplyHold, a_far_endpoint_falls_through_the_fastpath_and_a_local_one_parks)
        {
            ASSERT_NO_FATAL_FAILURE(stage_fast());
            g_fs.ep->far_node = static_cast<uint8_t>(PEER + 1u);
            uint32_t const out_head = outbound_ring().head.v[OUTBOUND.index].load();
            kos_reply_t const last = g_fs.c->call_id;

            EXPECT_EQ(kickos_ipc_fastpath(g_fs.args), nullptr);
            EXPECT_EQ(g_fs.c->call_id, last);
            EXPECT_EQ(g_fs.c->state, ThreadState::RUNNING);
            EXPECT_EQ(g_fs.c->call_frame_parked, 0u);
            EXPECT_EQ(g_fs.w->state, ThreadState::BLOCKED);
            EXPECT_EQ(outbound_ring().head.v[OUTBOUND.index].load(), out_head);

            g_fs.ep->far_node = 0u;
            EXPECT_NE(kickos_ipc_fastpath(g_fs.args), nullptr) << "the control does not complete";
            EXPECT_EQ(g_fs.c->call_frame_parked, 1u);
            EXPECT_EQ(g_fs.c->wait_kind, WAIT_EP_REPLY);
        }

        // A reply whose tag names a caller the fastpath parked is refused: that caller resumes
        // through its saved frame with no call to land a hold in, so it must never be handed one.
        TEST_F(AmpReplyHold, a_far_reply_naming_a_fastpath_caller_is_dropped_and_released)
        {
            ASSERT_NO_FATAL_FAILURE(stage_fast());
            ASSERT_NE(kickos_ipc_fastpath(g_fs.args), nullptr);
            ASSERT_EQ(g_fs.c->call_frame_parked, 1u);
            Thread* const c = g_fs.c;
            amp::ReplyTag const tag = amp::reply_tag(c->call_id);
            uint32_t const drops = amp::counts(ME).of[KOS_AMP_COUNT_REPLY_DROP].load();
            peer_replies(tag);
            uint32_t const tail_before = reply_ring().tail.v[0].load();
            doorbell();

            EXPECT_EQ(c->far_hold, 0u) << "a caller with no continuation was handed a hold";
            EXPECT_EQ(c->state, ThreadState::BLOCKED);
            EXPECT_EQ(c->call_state, CALL_REPLY_WAIT);
            EXPECT_EQ(amp::counts(ME).of[KOS_AMP_COUNT_REPLY_DROP].load(), drops + 1u);
            EXPECT_EQ(reply_ring().tail.v[0].load(), tail_before + 1u);
        }

        // `stdout: /amp/3`: root's slot 0, and a child's, name the far endpoint of the peer's port,
        // and a send there is published on the peer's ring.
        TEST_F(AmpHold, a_far_stdout_is_seated_on_root_and_on_every_child)
        {
            Thread* const root = seat_pool(0, PRIO_RECEIVER);
            attach_caps(root, KICKOS_SEAM_CAP_WIDTH);
            amp_ports_seat(root);
            CapEntry const* const out = cap_lookup(root, KOS_CAP_STDOUT);
            ASSERT_NE(out, nullptr);
            ASSERT_EQ(out->type, static_cast<uint8_t>(CapType::CAP_ENDPOINT));
            Endpoint const* const far = kernel().endpoints.resolve(cap_obj(*out));
            ASSERT_TRUE(endpoint_is_far(far));
            EXPECT_EQ(endpoint_far_node(far), PEER);
            EXPECT_EQ(far->far_port, 3u);
            EXPECT_EQ(out->rights, CAP_SIGNAL);

            Thread* const child = seat_pool(1, PRIO_BELOW);
            attach_caps(child, KICKOS_SEAM_CAP_WIDTH);
            CapEntry const* const seated = cap_lookup(child, KOS_CAP_STDOUT);
            ASSERT_NE(seated, nullptr);
            EXPECT_EQ(cap_obj(*seated), cap_obj(*out));

            {
                IrqLock lock;
                sched::reschedule(nullptr, lock);
            }
            ASSERT_EQ(sched::current(), root);
            amp::Ring& peer_ring = amp::ring_for(amp::Class::CALL, PEER, ME);
            uint32_t const head = peer_ring.head.v[OUTBOUND.index].load();
            uint8_t const line[5] = {'l', 'i', 'n', 'e', '\n'};
            g_call_lane = OUTBOUND;
            wake_next_park(whole_ack_arrives);
            EXPECT_EQ(endpoint_send(KOS_CAP_STDOUT, reinterpret_cast<uintptr_t>(line), sizeof(line),
                                    KOS_LIMIT_NONE),
                      static_cast<int32_t>(sizeof(line)));
            EXPECT_EQ(peer_ring.head.v[OUTBOUND.index].load(), head + 1u);
        }

        // A far stdout send carries the whole message, as any send does.
        TEST_F(AmpHold, a_far_stdout_send_takes_the_whole_message)
        {
            Thread* const root = seat_pool(0, PRIO_RECEIVER);
            attach_caps(root, KICKOS_SEAM_CAP_WIDTH);
            amp_ports_seat(root);
            {
                IrqLock lock;
                sched::reschedule(nullptr, lock);
            }
            ASSERT_EQ(sched::current(), root);
            amp::Ring& peer_ring = amp::ring_for(amp::Class::CALL, PEER, ME);
            uint32_t const head = peer_ring.head.v[OUTBOUND.index].load();
            uint8_t line[200];
            memset(line, 'x', sizeof(line));
            g_call_lane = OUTBOUND;
            wake_next_park(whole_ack_arrives);
            static_assert(sizeof(line) > KICKOS_KCONSOLE_CHUNK, "the message must pass one chunk");
            ASSERT_EQ(endpoint_send(KOS_CAP_STDOUT, reinterpret_cast<uintptr_t>(line), sizeof(line),
                                    KOS_LIMIT_NONE),
                      static_cast<int32_t>(sizeof(line)));
            EXPECT_EQ(peer_ring.slot[OUTBOUND.base + head % OUTBOUND.slots].len.load(), sizeof(line));
            EXPECT_EQ(peer_ring.head.v[OUTBOUND.index].load(), head + 1u);
        }

        // Every thread's standard output moves at a publish, and with it goes the last reference on
        // the far endpoint a writer still waits for an answer from.
        namespace
        {
            int g_far_slot = -1;

            // Root holds port 2, served here, and then port 3, the standard output.
            void console_published_then_ack(Thread* parked)
            {
                {
                    IrqLock lock;
                    int const local = cap_lookup(parked, KICKOS_CAP_FIRST_DYNAMIC)->obj;
                    ASSERT_TRUE(cap_console_publish(local, lock));
                    EXPECT_EQ(cap_console_taken(lock), nullptr);
                    ASSERT_EQ(handle_close(parked, KICKOS_CAP_FIRST_DYNAMIC + 1, lock), 0);
                    ASSERT_EQ(kernel().endpoints.refs()[g_far_slot], 0u)
                        << "the publish kept the far endpoint";
                    ASSERT_EQ(kernel().endpoints.index_of(endpoint()), g_far_slot)
                        << "fixture: the slot was not used again";
                }
                whole_ack_arrives(parked);
            }
        }

        TEST_F(AmpHold, a_far_write_ends_though_a_publish_freed_its_endpoint_meanwhile)
        {
            Thread* const root = seat_pool(0, PRIO_RECEIVER);
            attach_caps(root, KICKOS_SEAM_CAP_WIDTH);
            amp_ports_seat(root);
            {
                IrqLock lock;
                sched::reschedule(nullptr, lock);
                g_far_slot = kernel().endpoints.live_index(cap_lookup(root, KOS_CAP_STDOUT)->obj);
            }
            ASSERT_EQ(sched::current(), root);
            uint8_t const line[5] = {'l', 'i', 'n', 'e', '\n'};
            g_call_lane = OUTBOUND;
            wake_next_park(console_published_then_ack);
            EXPECT_EQ(endpoint_send(KOS_CAP_STDOUT, reinterpret_cast<uintptr_t>(line), sizeof(line),
                                    KOS_LIMIT_NONE),
                      static_cast<int32_t>(sizeof(line)))
                << "the answer found nobody to give it to";
            EXPECT_EQ(root->far_hold, 0u);
            IrqLock lock;
            EXPECT_EQ(cap_lookup(root, KOS_CAP_STDOUT)->obj,
                      cap_lookup(root, KICKOS_CAP_FIRST_DYNAMIC)->obj)
                << "the next write goes elsewhere than the console";
        }

        // A hand-over undone gives a node its far standard output back.
        TEST_F(AmpHold, an_undone_hand_over_names_the_far_standard_output_again)
        {
            Thread* const root = seat_pool(0, PRIO_RECEIVER);
            attach_caps(root, KICKOS_SEAM_CAP_WIDTH);
            amp_ports_seat(root);
            IrqLock lock;
            int const far = cap_lookup(root, KOS_CAP_STDOUT)->obj;
            int const local = cap_lookup(root, KICKOS_CAP_FIRST_DYNAMIC)->obj;
            uint8_t const refs = kernel().endpoints.refs()[kernel().endpoints.live_index(far)];
            ASSERT_TRUE(cap_console_publish(local, lock));
            ASSERT_EQ(cap_lookup(root, KOS_CAP_STDOUT)->obj, local);
            Thread* const w = seat_pool(1, PRIO_BELOW);
            park_plain_sender(w, kernel().endpoints.resolve(local));
            w->sent_to_stdout = 1;
            EXPECT_EQ(cap_stdout_restore(false, lock), w) << "the writer that waited sleeps on";
            EXPECT_EQ(w->wait_result, 0);
            EXPECT_EQ(cap_lookup(root, KOS_CAP_STDOUT)->obj, far);
            EXPECT_EQ(kernel().endpoints.refs()[kernel().endpoints.live_index(far)], refs);
        }

        // A writer waiting for a slot of the peer's ring when its standard output moves to a local
        // console waits there next, and must not keep the slot it is woken for.
        namespace
        {
            Thread* g_behind = nullptr;

            void parked_on_the_console(Thread* parked)
            {
                EXPECT_EQ(parked->wait_kind, WAIT_EP_SEND);
                EXPECT_EQ(g_behind->wait_kind, WAIT_NONE) << "the writer took the slot away with it";
                IrqLock lock;
                thread_abort_park(parked, -KOS_ETIMEDOUT, lock);
            }

            void console_published_then_peer_frees_a_slot(Thread* parked)
            {
                EXPECT_EQ(parked->wait_kind, WAIT_EP_FAR_SEND);
                {
                    IrqLock lock;
                    int const local = cap_lookup(parked, KICKOS_CAP_FIRST_DYNAMIC)->obj;
                    ASSERT_TRUE(cap_console_publish(local, lock));
                }
                wake_next_park(parked_on_the_console);
                peer_frees_a_slot(parked);
            }
        }

        TEST_F(AmpHold, a_writer_a_publish_moves_off_a_full_far_ring_hands_its_slot_on)
        {
            Thread* const root = seat_pool(0, PRIO_RECEIVER);
            attach_caps(root, KICKOS_SEAM_CAP_WIDTH);
            amp_ports_seat(root);
            {
                IrqLock lock;
                sched::reschedule(nullptr, lock);
            }
            ASSERT_EQ(sched::current(), root);
            fill_raw(outbound_ring(), OUTBOUND);
            g_behind = far_waiter(1, PRIO_BELOW, PEER, OUTBOUND);
            uint32_t const head = outbound_ring().head.v[OUTBOUND.index].load();
            wake_next_park(console_published_then_peer_frees_a_slot);
            uint8_t const line[5] = {'l', 'i', 'n', 'e', '\n'};
            EXPECT_EQ(endpoint_send(KOS_CAP_STDOUT, reinterpret_cast<uintptr_t>(line), sizeof(line),
                                    KOS_LIMIT_NONE),
                      -KOS_ETIMEDOUT);
            EXPECT_EQ(outbound_ring().head.v[OUTBOUND.index].load(), head)
                << "the line went to the peer";
            EXPECT_EQ(endpoint_far_send_waiting(PEER, OUTBOUND.index), 0u);
        }

        // A local port's binding names its endpoint by slot index, so closing the capability
        // leaves the slot live and bound, and no later claim is handed it.
        TEST_F(AmpHold, closing_a_local_port_capability_keeps_its_slot_from_every_later_claim)
        {
            uint32_t ep = KCAP_INVALID;
            Thread* const r = seat_receiver(0, PRIO_RECEIVER, &ep);
            uint16_t const bound = amp::port_endpoint(PORT_SERVED);
            ASSERT_NE(bound, amp::EP_BOUND_NONE);
            IrqLock lock;
            ASSERT_EQ(handle_close(r, ep, lock), 0);
            EXPECT_EQ(kernel().endpoints.refs()[bound], 1u);
            EXPECT_EQ(amp::port_endpoint(PORT_SERVED), bound);
            int claimed = 0;
            Endpoint* filler = nullptr;
            int at = endpoint_slot_claim(nullptr, &filler);
            while (kernel().endpoints.at(at) != nullptr)
            {
                EXPECT_NE(at, static_cast<int>(bound));
                claimed++;
                at = endpoint_slot_claim(nullptr, &filler);
            }
            EXPECT_GT(claimed, 0);
        }

        // --- a node that says it has stopped ----------------------------------------------
        namespace
        {
            void peer_dies(Thread*)
            {
                notice_of(PEER).store(amp::NODE_STOPPED);
                doorbell();
            }

            void peer_dies_behind_its_reply(Thread*)
            {
                peer_replies(published_tag());
                notice_of(PEER).store(amp::NODE_STOPPED);
                doorbell();
            }

            void peer_dies_under_a_killed_caller(Thread* parked)
            {
                thread_cancel_kind(parked, CANCEL_KILL, kickos::IrqLock());
                peer_dies(parked);
            }

            void peer_dies_then_its_caller_is_killed(Thread* parked)
            {
                peer_dies(parked);
                thread_cancel_kind(parked, CANCEL_KILL, kickos::IrqLock());
            }

            void both_peers_die(Thread*)
            {
                notice_of(PEER).store(amp::NODE_STOPPED);
                notice_of(OTHER).store(amp::NODE_STOPPED);
                doorbell();
            }
        }

        TEST_F(AmpReplyHold, a_peers_notice_ends_the_call_parked_on_it_and_refuses_the_next)
        {
            uint32_t far = KCAP_INVALID;
            Thread* const c = seat_caller(1, PRIO_RECEIVER, &far);
            g_caller = c;
            wake_next_park(peer_dies);
            EXPECT_EQ(call(far), -KOS_EPIPE);
            EXPECT_EQ(c->wait_kind, WAIT_NONE);

            uint32_t const sent = amp::counts(ME).of[KOS_AMP_COUNT_SENT].load();
            EXPECT_EQ(call(far), -KOS_EPIPE);
            EXPECT_EQ(send_far(far, DEADLINE_POLL), -KOS_EPIPE);
            EXPECT_EQ(amp::counts(ME).of[KOS_AMP_COUNT_SENT].load(), sent);
        }

        TEST_F(AmpReplyHold, a_reply_published_ahead_of_its_nodes_notice_is_delivered)
        {
            uint32_t far = KCAP_INVALID;
            seat_caller(1, PRIO_RECEIVER, &far);
            wake_next_park(peer_dies_behind_its_reply);
            ASSERT_EQ(call(far), static_cast<int32_t>(REPLY_LEN));
            EXPECT_TRUE(cbuf_holds(g_cbuf, REPLY_FILL, REPLY_LEN));
            EXPECT_EQ(call(far), -KOS_EPIPE);
        }

        TEST_F(AmpReplyHold, a_notice_older_than_this_nodes_boot_refuses_its_first_call)
        {
            uint32_t far = KCAP_INVALID;
            Thread* const c = seat_caller(1, PRIO_RECEIVER, &far);
            notice_of(PEER).store(amp::NODE_STOPPED);
            amp::window_init();
            amp::calls_open();
            EXPECT_EQ(call(far), -KOS_EPIPE);
            EXPECT_EQ(c->wait_kind, WAIT_NONE);
        }

        // The kill came first and keeps its own result; the notice finds nothing to end.
        TEST_F(AmpReplyHold, a_caller_killed_as_its_peer_dies_keeps_the_result_of_the_first)
        {
            uint32_t far = KCAP_INVALID;
            Thread* const c = seat_caller(1, PRIO_RECEIVER, &far);
            wake_next_park(peer_dies_under_a_killed_caller);
            EXPECT_EQ(call(far), -KOS_ECANCELED);
            EXPECT_EQ(c->wait_kind, WAIT_NONE);
        }

        TEST_F(AmpReplyHold, a_caller_killed_behind_its_peers_notice_leaves_nothing_parked)
        {
            uint32_t far = KCAP_INVALID;
            Thread* const c = seat_caller(1, PRIO_RECEIVER, &far);
            wake_next_park(peer_dies_then_its_caller_is_killed);
            EXPECT_EQ(call(far), -KOS_EPIPE);
            EXPECT_EQ(c->wait_kind, WAIT_NONE);
            EXPECT_EQ(c->cancel_kind, CANCEL_KILL);
        }

        TEST_F(AmpHold, two_peers_that_die_at_once_each_end_their_own_waiters)
        {
            run_above_the_waiters();
            fill_raw(outbound_ring(), OUTBOUND);
            fill_raw(other_ring(), OTHER_LANE);
            Thread* const peer = far_waiter(1, PRIO_BELOW, PEER, OUTBOUND);
            Thread* const other = far_waiter(2, PRIO_BELOW, OTHER, OTHER_LANE);
            both_peers_die(nullptr);
            EXPECT_EQ(peer->wait_result, -KOS_EPIPE);
            EXPECT_EQ(other->wait_result, -KOS_EPIPE);
            EXPECT_EQ(endpoint_far_send_waiting(PEER, OUTBOUND.index), 0u);
            EXPECT_EQ(endpoint_far_send_waiting(OTHER, OTHER_LANE.index), 0u);
        }

        // A stopped node's call is withdrawn where no receiver has taken it, and one a receiver did
        // take is still that receiver's to answer.
        TEST_F(AmpHold, a_stopped_nodes_held_call_reaches_no_receiver)
        {
            uint32_t ep = KCAP_INVALID;
            seat_receiver(1, PRIO_RECEIVER, &ep);
            peer_calls(CALL_FILL);
            uint32_t const tail = call_ring().tail.v[SERVED.index].load();
            uint32_t const answers = answer_ring().head.v[0].load();
            doorbell();
            ASSERT_EQ(call_ring().tail.v[SERVED.index].load(), tail) << "the call is not held";
            peer_dies(nullptr);

            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail + 1u);
            EXPECT_EQ(answer_ring().head.v[0].load(), answers);
            kos_reply_recv_opts opts{};
            kos_reply_recv_opts_init(&opts, ep, 0, KOS_POLL);
            EXPECT_EQ(endpoint_reply_recv(KOS_REPLY_NONE, reinterpret_cast<uintptr_t>(g_rbuf),
                                          kos_call_lens_pack(0, RECV_CAP),
                                          reinterpret_cast<uintptr_t>(&opts)),
                      -KOS_EAGAIN);
            EXPECT_TRUE(rbuf_untouched(g_rbuf));
        }

        TEST_F(AmpHold, a_request_taken_before_its_node_stopped_is_still_answered)
        {
            uint32_t ep = KCAP_INVALID;
            seat_receiver(1, PRIO_RECEIVER, &ep);
            kos_reply_t reply_to = KOS_REPLY_NONE;
            take_and_keep(ep, &reply_to);
            ASSERT_FALSE(HasFailure());
            uint32_t const tail = call_ring().tail.v[SERVED.index].load();
            peer_dies(nullptr);
            EXPECT_EQ(endpoint_reply(reply_to, reinterpret_cast<uintptr_t>(g_rbuf), 0u), 0);
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail + 1u);
        }

        namespace
        {
            int32_t receive_now(uint32_t ep, kos_reply_recv_opts* opts)
            {
                poison_rbuf();
                kos_reply_recv_opts_init(opts, ep, 0, KOS_POLL);
                return endpoint_reply_recv(KOS_REPLY_NONE, reinterpret_cast<uintptr_t>(g_rbuf),
                                           kos_call_lens_pack(0, RECV_CAP),
                                           reinterpret_cast<uintptr_t>(opts));
            }

            void takes_the_send(uint32_t ep, uint8_t fill)
            {
                uint32_t const tail = call_ring().tail.v[SERVED.index].load();
                kos_reply_recv_opts opts{};
                ASSERT_EQ(receive_now(ep, &opts), static_cast<int32_t>(CALL_LEN)) << "the send was lost";
                EXPECT_TRUE(rbuf_holds(fill));
                EXPECT_EQ(opts.info.reply_to, KOS_REPLY_NONE);
                EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail + 1u) << "the send kept its slot";
            }

            // The dead node read none of the answers it was given.
            void fill_answer_ring()
            {
                amp::Ring& r = answer_ring();
                r.head.v[0].store(r.tail.v[0].load() + amp::RING_SLOTS);
            }
        }

        TEST_F(AmpHold, a_stopped_nodes_held_send_is_taken_by_a_later_receive)
        {
            uint32_t ep = KCAP_INVALID;
            seat_receiver(1, PRIO_RECEIVER, &ep);
            peer_sends(CALL_FILL);
            doorbell();
            peer_dies(nullptr);
            ASSERT_NO_FATAL_FAILURE(takes_the_send(ep, CALL_FILL));
            kos_reply_recv_opts opts{};
            EXPECT_EQ(receive_now(ep, &opts), -KOS_EAGAIN) << "the send was taken twice";
        }

        // The notice is read before the call ring, and a dead node rings no second time: one pass
        // takes in every send, with no slot of the reply ring to reserve for any.
        TEST_F(AmpHold, a_stopped_nodes_unread_sends_are_all_taken_with_its_reply_ring_full)
        {
            uint32_t ep = KCAP_INVALID;
            seat_receiver(1, PRIO_RECEIVER, &ep);
            fill_answer_ring();
            uint32_t const answers = answer_ring().head.v[0].load();
            peer_calls(0xF0u);
            for (uint32_t i = 1; i < SERVED.slots; i++)
            {
                peer_sends(static_cast<uint8_t>(0x10u * i));
            }
            peer_dies(nullptr);
            for (uint32_t i = 1; i < SERVED.slots; i++)
            {
                ASSERT_NO_FATAL_FAILURE(takes_the_send(ep, static_cast<uint8_t>(0x10u * i))) << i;
            }
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), call_ring().head.v[SERVED.index].load());
            EXPECT_EQ(answer_ring().head.v[0].load(), answers) << "an unread answer was overwritten";
        }

        TEST_F(AmpHold, an_answer_a_stopped_node_has_no_room_for_gives_its_call_slot_back)
        {
            uint32_t ep = KCAP_INVALID;
            seat_receiver(1, PRIO_RECEIVER, &ep);
            kos_reply_t reply_to = KOS_REPLY_NONE;
            take_and_keep(ep, &reply_to);
            ASSERT_FALSE(HasFailure());
            uint32_t const tail = call_ring().tail.v[SERVED.index].load();
            uint32_t const unsent = amp::counts(ME).of[KOS_AMP_COUNT_REPLY_UNSENT].load();
            fill_answer_ring();
            peer_dies(nullptr);
            EXPECT_EQ(answer_one(reply_to), 0);
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail + 1u) << "the call slot is lost";
            EXPECT_EQ(amp::counts(ME).of[KOS_AMP_COUNT_REPLY_UNSENT].load(), unsent);
        }

        // An answer the full ring refused while the node still ran.
        TEST_F(AmpHold, an_answer_owed_to_a_node_that_then_stops_gives_its_call_slot_back)
        {
            uint32_t ep = KCAP_INVALID;
            seat_receiver(1, PRIO_RECEIVER, &ep);
            kos_reply_t reply_to = KOS_REPLY_NONE;
            take_and_keep(ep, &reply_to);
            ASSERT_FALSE(HasFailure());
            uint32_t const tail = call_ring().tail.v[SERVED.index].load();
            fill_answer_ring();
            EXPECT_EQ(answer_one(reply_to), 0);
            ASSERT_EQ(call_ring().tail.v[SERVED.index].load(), tail) << "nothing is owed";
            peer_dies(nullptr);
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail + 1u);
        }

        TEST_F(AmpHold, a_stopped_nodes_held_send_goes_back_with_its_endpoint)
        {
            uint32_t ep = KCAP_INVALID;
            Thread* const r = seat_receiver(1, PRIO_RECEIVER, &ep);
            peer_sends(CALL_FILL);
            uint32_t const tail = call_ring().tail.v[SERVED.index].load();
            fill_answer_ring();
            peer_dies(nullptr);
            ASSERT_EQ(call_ring().tail.v[SERVED.index].load(), tail) << "the send is not held";
            {
                IrqLock lock;
                ASSERT_EQ(handle_close(r, ep, lock), 0);
            }
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), tail + 1u);
        }

        TEST_F(AmpHold, a_stopped_nodes_held_send_a_resynchronisation_freed_is_not_delivered)
        {
            uint32_t ep = KCAP_INVALID;
            seat_receiver(1, PRIO_RECEIVER, &ep);
            peer_sends(CALL_FILL);
            peer_dies(nullptr);
            fill_answer_ring();
            resync_under_the_hold();
            kos_reply_recv_opts opts{};
            EXPECT_EQ(receive_now(ep, &opts), -KOS_EAGAIN);
            EXPECT_TRUE(rbuf_untouched(g_rbuf));
        }

        // --- the line that says so ----------------------------------------------------------
        TEST_F(AmpHold, each_stopped_node_is_printed_once)
        {
            run_above_the_waiters();
            doorbell();
            EXPECT_EQ(amphold::g_offers, 0u);
            both_peers_die(nullptr);
            EXPECT_EQ(amphold::g_printed, "KickOS: node 1 stopped\nKickOS: node 2 stopped\n");
            doorbell();
            kickos_amp_node_stopped(PEER);
            doorbell();
            EXPECT_EQ(amphold::g_offers, 2u) << "a line was offered again";
        }

        TEST_F(AmpHold, a_node_that_stopped_before_this_one_booted_is_printed_as_its_calls_open)
        {
            notice_of(PEER).store(amp::NODE_STOPPED);
            amp::window_init();
            amp::calls_open();
            EXPECT_EQ(amphold::g_printed, "KickOS: node 1 stopped\n");
        }

        TEST_F(AmpHold, a_stopped_nodes_line_a_full_console_refused_is_offered_again)
        {
            run_above_the_waiters();
            amphold::g_console_full = true;
            peer_dies(nullptr);
            EXPECT_EQ(amphold::g_offers, 1u);
            EXPECT_EQ(amphold::g_offers_again, 0u);
            EXPECT_EQ(g_room_wanted, strlen("KickOS: node 1 stopped\n")) << "nothing brings the line back";
            amphold::g_console_full = false;
            endpoint_far_stopped_say();
            EXPECT_EQ(amphold::g_printed, "KickOS: node 1 stopped\n");
            EXPECT_EQ(amphold::g_offers_again, 1u) << "a debug probe reads the line twice";
            endpoint_far_stopped_say();
            EXPECT_EQ(amphold::g_offers, 2u);
        }

        TEST(AmpLine, a_node_of_two_digits_fits_its_line)
        {
            char line[diag::kNodeStoppedMax];
            EXPECT_EQ(std::string(line, diag::node_stopped_line(line, 31u)), "KickOS: node 31 stopped\n");
        }

        // --- a node its chip stopped ------------------------------------------------------
        // Once a node is stopped for good, a far call to it fails at once instead of parking; a
        // caller parked on its answer is told, and so is a sender waiting for its ring, by the
        // node service the stopping context runs after the stop, once it delivers what the inbound
        // ring holds; another node's waiter is left alone.
        namespace
        {
            void node_stops(Thread*)
            {
                amphold::g_raise_mask = 0;
                kickos_amp_node_stopped(PEER);
                EXPECT_EQ(amphold::g_raise_mask, 0u) << "the stop rang a doorbell no capture witnesses";
                doorbell();
            }

            void node_stops_behind_its_reply(Thread*)
            {
                peer_replies(published_tag());
                kickos_amp_node_stopped(PEER);
                doorbell();
            }
        }

        TEST_F(AmpReplyHold, a_far_call_to_a_stopped_node_fails_without_parking)
        {
            uint32_t far = KCAP_INVALID;
            Thread* const c = seat_caller(1, PRIO_RECEIVER, &far);
            kickos_amp_node_stopped(PEER);

            EXPECT_EQ(call(far), -KOS_EPIPE);
            EXPECT_EQ(c->wait_kind, WAIT_NONE);
        }

        TEST_F(AmpReplyHold, a_far_caller_parked_on_a_node_that_stops_is_told)
        {
            uint32_t far = KCAP_INVALID;
            Thread* const c = seat_caller(1, PRIO_RECEIVER, &far);
            wake_next_park(node_stops);

            EXPECT_EQ(call(far), -KOS_EPIPE);
            EXPECT_EQ(c->wait_kind, WAIT_NONE);
        }

        TEST_F(AmpReplyHold, a_reply_already_in_the_ring_when_its_node_stops_is_delivered)
        {
            uint32_t far = KCAP_INVALID;
            Thread* const c = seat_caller(1, PRIO_RECEIVER, &far);
            wake_next_park(node_stops_behind_its_reply);

            ASSERT_EQ(call(far), static_cast<int32_t>(REPLY_LEN));
            EXPECT_TRUE(cbuf_holds(g_cbuf, REPLY_FILL, REPLY_LEN));
            EXPECT_EQ(c->wait_kind, WAIT_NONE);
            EXPECT_EQ(call(far), -KOS_EPIPE) << "the next call to the stopped node parked";
        }

        // The stop is a request: the node may run on for a few instructions, and publish.
        TEST_F(AmpHold, what_a_node_publishes_behind_its_chips_stop_is_a_send_or_nothing)
        {
            uint32_t ep = KCAP_INVALID;
            seat_receiver(1, PRIO_RECEIVER, &ep);
            node_stops(nullptr);
            peer_calls(0x10u);
            peer_sends(CALL_FILL);
            doorbell();
            ASSERT_NO_FATAL_FAILURE(takes_the_send(ep, CALL_FILL));
            EXPECT_EQ(call_ring().tail.v[SERVED.index].load(), call_ring().head.v[SERVED.index].load());
        }

        TEST_F(AmpHold, senders_waiting_for_a_stopped_nodes_ring_are_told_and_no_other)
        {
            run_above_the_waiters();
            fill_raw(outbound_ring(), OUTBOUND);
            fill_raw(other_ring(), OTHER_LANE);
            Thread* const peer = far_waiter(1, PRIO_BELOW, PEER, OUTBOUND);
            Thread* const other = far_waiter(2, PRIO_BELOW, OTHER, OTHER_LANE);

            kickos_amp_node_stopped(PEER);
            EXPECT_TRUE(still_waiting(peer)) << "the stop told a waiter before the service ran";
            doorbell();

            EXPECT_EQ(peer->state, ThreadState::READY);
            EXPECT_EQ(peer->wait_result, -KOS_EPIPE);
            EXPECT_EQ(endpoint_far_send_waiting(PEER, OUTBOUND.index), 0u);
            EXPECT_TRUE(still_waiting(other));
            EXPECT_EQ(endpoint_far_send_waiting(OTHER, OTHER_LANE.index), 1u);
        }

        // --- a node that was never loaded -------------------------------------------------
        TEST_F(AmpReplyHold, a_far_call_or_send_to_a_node_never_loaded_is_refused_at_once)
        {
            uint32_t far = KCAP_INVALID;
            Thread* const c = seat_caller(1, PRIO_RECEIVER, &far);
            amphold::g_raise_mask = 0;
            kickos_amp_node_absent(PEER);

            EXPECT_EQ(call(far), -KOS_EPIPE);
            EXPECT_EQ(send_far(far, KOS_LIMIT_NONE), -KOS_EPIPE);
            EXPECT_EQ(send_far(far, DEADLINE_POLL), -KOS_EPIPE);
            EXPECT_EQ(c->wait_kind, WAIT_NONE);
            EXPECT_FALSE(endpoint_far_node_stopped(OTHER));
            EXPECT_EQ(amphold::g_raise_mask, 0u) << "no other node runs yet";
        }

        // Its notice waits for the nodes released after it, and node 0 says it once.
        TEST_F(AmpHold, a_node_never_loaded_is_told_to_the_others_and_never_printed_as_stopped)
        {
            run_above_the_waiters();
            kickos_amp_node_absent(PEER);
            EXPECT_EQ(notice_of(PEER).load(), amp::NODE_ABSENT);
            EXPECT_EQ(amp::ring_for(amp::Class::REPLY, OTHER, PEER).head.stopped.load(), amp::NODE_ABSENT);
            amp::calls_open();
            doorbell();
            kickos_amp_node_stopped(PEER);
            doorbell();
            EXPECT_EQ(amphold::g_offers, 0u) << amphold::g_printed;
            EXPECT_EQ(amphold::g_kprinted, "KickOS: node 1 has no image, its core stays off\n");
        }

        TEST_F(AmpReplyHold, a_node_released_later_hears_that_a_peer_was_never_loaded)
        {
            uint32_t far = KCAP_INVALID;
            seat_caller(1, PRIO_RECEIVER, &far);
            notice_of(PEER).store(amp::NODE_ABSENT);
            amp::window_init();
            amp::calls_open();
            EXPECT_EQ(call(far), -KOS_EPIPE);
            EXPECT_EQ(amphold::g_offers, 0u) << amphold::g_printed;
            EXPECT_EQ(amphold::g_kprinted, "") << "node 0 has said it";
        }

        // --- a watch on a node ------------------------------------------------------------
        namespace
        {
            constexpr uint32_t STOPPED = (static_cast<uint32_t>(KOS_WATCH_NODE) << KOS_WATCH_KIND_SHIFT)
                                         | KOS_NODE_STOPPED;
            constexpr uint32_t DISARM = static_cast<uint32_t>(KOS_WATCH_NODE) << KOS_WATCH_KIND_SHIFT;

            int watch_with(Thread* c, uint32_t spec, uintptr_t node, uint32_t cap)
            {
                uint32_t unused = KCAP_INVALID;
                return watch_call(c, spec, node, cap, &unused);
            }

            // A thread with a notification of its own.
            Thread* seat_watcher(int slot, uint8_t prio, uint32_t* out_note)
            {
                Thread* const t = seat_pool(slot, prio);
                attach_caps(t, KICKOS_SEAM_CAP_WIDTH);
                EXPECT_EQ(notify_create(t, out_note), 0);
                return t;
            }

            uint32_t badged(Thread* c, uint32_t note, uint32_t bit)
            {
                uint32_t copy = KCAP_INVALID;
                EXPECT_EQ(notify_badge(c, note, bit, &copy), 0);
                return copy;
            }

            int64_t taken_now(Thread* t, uint32_t note)
            {
                return notify_wait(t, note, ~0u, DEADLINE_POLL);
            }

            void peer_dies_under_a_watcher(Thread* parked)
            {
                // What notify_wait seats, which the fixture's park overwrote.
                parked->wait_result = 0;
                peer_dies(parked);
                EXPECT_EQ(parked->wait_kind, WAIT_NONE) << "the stop left its watcher parked";
            }
        }

        TEST_F(AmpHold, a_watcher_parked_in_the_common_wait_is_woken_by_its_nodes_stop)
        {
            uint32_t note = KCAP_INVALID;
            Thread* const t = seat_watcher(1, PRIO_RECEIVER, &note);
            {
                IrqLock lock;
                sched::reschedule(nullptr, lock);
            }
            ASSERT_EQ(sched::current(), t);
            uint32_t const copy = badged(t, note, 5u);
            ASSERT_EQ(watch_with(t, STOPPED, PEER, copy), 0);
            {
                IrqLock lock;
                ASSERT_EQ(handle_close(t, copy, lock), 0);
            }
            EXPECT_EQ(taken_now(t, note), -KOS_EAGAIN) << "raised with every node running";
            wake_next_park(peer_dies_under_a_watcher);
            EXPECT_EQ(notify_wait(t, note, 1u << 5, KOS_LIMIT_NONE), notify_wait_bits(1u << 5));

            doorbell();
            kickos_amp_node_stopped(PEER);
            doorbell();
            EXPECT_EQ(taken_now(t, note), -KOS_EAGAIN) << "one stop raised twice";
        }

        TEST_F(AmpHold, a_watch_on_a_node_never_loaded_is_raised_as_it_starts_and_once)
        {
            kickos_amp_node_absent(PEER);
            uint32_t note = KCAP_INVALID;
            Thread* const t = seat_watcher(1, PRIO_RECEIVER, &note);
            EXPECT_EQ(watch_with(t, STOPPED, PEER, badged(t, note, 5u)), 0);
            EXPECT_EQ(watch_with(t, STOPPED, OTHER, badged(t, note, 6u)), 0);
            EXPECT_EQ(testfix::pending_on(t, note), 1u << 5);
            EXPECT_EQ(taken_now(t, note), notify_wait_bits(1u << 5));
            doorbell();
            EXPECT_EQ(testfix::pending_on(t, note), 0u) << "raised twice";
        }

        TEST_F(AmpHold, a_node_its_chip_stopped_raises_the_watch_on_it)
        {
            uint32_t note = KCAP_INVALID;
            Thread* const t = seat_watcher(1, PRIO_RECEIVER, &note);
            run_above_the_waiters();
            ASSERT_EQ(watch_with(t, STOPPED, PEER, note), 0);
            node_stops(nullptr);
            EXPECT_EQ(testfix::pending_on(t, note), 1u);
        }

        TEST_F(AmpHold, a_watch_armed_after_the_stop_is_raised_at_once)
        {
            uint32_t note = KCAP_INVALID;
            Thread* const t = seat_watcher(1, PRIO_RECEIVER, &note);
            run_above_the_waiters();
            peer_dies(nullptr);
            ASSERT_EQ(watch_with(t, STOPPED, OTHER, note), 0);
            EXPECT_EQ(testfix::pending_on(t, note), 0u) << "another node's stop raised it";
            uint32_t const copy = badged(t, note, 3u);
            ASSERT_EQ(watch_with(t, STOPPED, PEER, copy), 0);
            EXPECT_EQ(testfix::pending_on(t, note), 1u << 3);
            EXPECT_EQ(taken_now(t, note), notify_wait_bits(1u << 3));
            // As the next incarnation of a restarted watcher is armed.
            ASSERT_EQ(watch_with(t, STOPPED, PEER, copy), 0);
            EXPECT_EQ(testfix::pending_on(t, note), 1u << 3);
        }

        TEST_F(AmpHold, each_watcher_is_told_of_the_node_it_watches_on_its_own_bit)
        {
            uint32_t note_a = KCAP_INVALID;
            uint32_t note_b = KCAP_INVALID;
            Thread* const a = seat_watcher(1, PRIO_RECEIVER, &note_a);
            Thread* const b = seat_watcher(2, PRIO_BELOW, &note_b);
            run_above_the_waiters();
            ASSERT_EQ(watch_with(a, STOPPED, PEER, badged(a, note_a, 1u)), 0);
            ASSERT_EQ(watch_with(a, STOPPED, OTHER, badged(a, note_a, 2u)), 0);
            ASSERT_EQ(watch_with(b, STOPPED, PEER, badged(b, note_b, 31u)), 0);
            peer_dies(nullptr);
            EXPECT_EQ(testfix::pending_on(a, note_a), 1u << 1);
            EXPECT_EQ(testfix::pending_on(b, note_b), 1u << 31);
            both_peers_die(nullptr);
            EXPECT_EQ(testfix::pending_on(a, note_a), (1u << 1) | (1u << 2));
            EXPECT_EQ(testfix::pending_on(b, note_b), 1u << 31);
        }

        // One stop raises three bits at once: each goes to the highest thread that waits for it,
        // and the one nobody waits for stays.
        TEST_F(AmpHold, a_stop_that_raises_several_bits_hands_each_to_its_own_waiter)
        {
            uint32_t note = KCAP_INVALID;
            Thread* const high = seat_watcher(1, PRIO_RECEIVER, &note);
            Thread* const low = seat_pool(2, PRIO_BELOW);
            run_above_the_waiters();
            for (uint32_t bit = 1u; bit <= 3u; bit++)
            {
                ASSERT_EQ(watch_with(high, STOPPED, PEER, badged(high, note, bit)), 0);
            }
            Notification* const n = kernel().notifies.resolve(cap_lookup(high, note)->obj);
            testfix::park_on_notification(high, n, 1u << 1);
            testfix::park_on_notification(low, n, (1u << 1) | (1u << 2));
            peer_dies(nullptr);
            EXPECT_EQ(testfix::handed_to(high), 1u << 1);
            EXPECT_EQ(testfix::handed_to(low), 1u << 2);
            EXPECT_EQ(high->wait_kind, WAIT_NONE);
            EXPECT_EQ(low->wait_kind, WAIT_NONE);
            EXPECT_EQ(n->pending, 1u << 3) << "a bit nobody waits for was lost, or a taken one kept";
        }

        TEST_F(AmpHold, a_capability_disarms_its_own_bit_and_no_other_holders)
        {
            uint32_t note = KCAP_INVALID;
            Thread* const t = seat_watcher(1, PRIO_RECEIVER, &note);
            run_above_the_waiters();
            uint32_t const mine = badged(t, note, 1u);
            uint32_t const theirs = badged(t, note, 2u);
            ASSERT_EQ(watch_with(t, STOPPED, PEER, mine), 0);
            ASSERT_EQ(watch_with(t, STOPPED, PEER, theirs), 0);
            ASSERT_EQ(watch_with(t, DISARM, PEER, theirs), 0);
            peer_dies(nullptr);
            EXPECT_EQ(testfix::pending_on(t, note), 1u << 1);
        }

        // The slot of a dead watcher's notification keeps its fields, and the next one takes it.
        TEST_F(AmpHold, a_dead_watchers_watch_reaches_no_later_notification)
        {
            uint32_t note = KCAP_INVALID;
            Thread* const t = seat_watcher(1, PRIO_RECEIVER, &note);
            run_above_the_waiters();
            ASSERT_EQ(watch_with(t, STOPPED, PEER, note), 0);
            ASSERT_EQ(watch_with(t, STOPPED, OTHER, note), 0);
            Notification const* freed = nullptr;
            {
                IrqLock lock;
                freed = kernel().notifies.resolve(cap_lookup(t, note)->obj);
                ASSERT_EQ(handle_close(t, note, lock), 0);
            }
            peer_dies(nullptr);
            for (int i = 0; i < kernel().notifies.count(); i++)
            {
                EXPECT_EQ(kernel().notifies.at(i)->pending, 0u) << "a freed slot was raised, " << i;
            }
            // Round the pool, back to the freed slot.
            Notification const* reused = nullptr;
            for (int i = 0; i < kernel().notifies.count() and reused != freed; i++)
            {
                uint32_t next = KCAP_INVALID;
                ASSERT_EQ(notify_create(t, &next), 0);
                IrqLock lock;
                reused = kernel().notifies.resolve(cap_lookup(t, next)->obj);
                if (reused != freed)
                {
                    ASSERT_EQ(handle_close(t, next, lock), 0);
                }
            }
            ASSERT_EQ(reused, freed);
            both_peers_die(nullptr);
            EXPECT_EQ(freed->pending, 0u) << "an earlier watch raised the notification";
        }

        TEST_F(AmpHold, a_watch_refuses_a_node_outside_the_partition_and_this_one)
        {
            uint32_t note = KCAP_INVALID;
            Thread* const t = seat_watcher(1, PRIO_RECEIVER, &note);
            run_above_the_waiters();
            constexpr uint32_t BAD_CAP = 0x7FFFu;
            EXPECT_EQ(watch_with(t, STOPPED | 2u, PEER, note), -KOS_EINVAL) << "an event of no node";
            EXPECT_EQ(watch_with(t, STOPPED, amp::NODE_MAX, BAD_CAP), -KOS_ENOENT);
            EXPECT_EQ(watch_with(t, STOPPED, 32u, note), -KOS_ENOENT);
            EXPECT_EQ(watch_with(t, STOPPED, ME, BAD_CAP), -KOS_EINVAL);
            EXPECT_EQ(watch_with(t, STOPPED, PEER, BAD_CAP), -KOS_EBADF);
            IrqLock lock;
            int const obj = cap_lookup(t, note)->obj;
            uint32_t wait_only = KCAP_INVALID;
            ASSERT_TRUE(obj_ref_inc(CapType::CAP_NOTIFY, obj, CAP_WAIT));
            ASSERT_EQ(cap_install(t, obj, CapType::CAP_NOTIFY, CAP_WAIT, &wait_only), 0);
            EXPECT_EQ(watch_with(t, STOPPED, PEER, wait_only), -KOS_EACCES);
            peer_dies(nullptr);
            EXPECT_EQ(testfix::pending_on(t, note), 0u) << "a refused watch was armed";
        }
    }
}
