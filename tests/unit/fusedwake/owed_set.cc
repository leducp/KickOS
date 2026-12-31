// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Test fused reply-receive with the real IPC code and a two-core scheduler.
// Every woken thread needs a peer notification, while only the highest-priority
// one is kept for the deferred local reschedule. Test both priority orders.
// Observe peer requests through kickos_kernel_core_resched_owed.
// Also check consumed-mask write-back after reply, flags, and buffer errors,
// propagation of write-back failure, and where a notification wait marks its park.

#include <string.h>

#include <kickos/arch/arch.h>
#include <kickos/cap.h>
#include <kickos/endpoint.h>
#include <kickos/instance.h>
#include <kickos/irq.h>
#include <kickos/notify.h>
#include <kickos/irqlock.h>
#include <kickos/klock.h>
#include <kickos/sched.h>
#include <kickos/sync.h>
#include <kickos/task.h>
#include <kickos/thread.h>
#include <kickos/watch.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>

#include "ipc_seam.h"
#include "kseam_test.h"
#include "syscall_internal.h"

using namespace kickos;
using namespace kickos::testfix;

namespace
{
    uint32_t watch_spec(uint32_t kind, uint32_t events)
    {
        return (kind << KOS_WATCH_KIND_SHIFT) | events;
    }

    constexpr uint32_t CORE_ME = 0; // server and fixture core
    constexpr uint32_t CORE_PEER = 1; // peer core

    constexpr uint32_t ON_ME = 1u << CORE_ME;
    constexpr uint32_t ON_PEER = 1u << CORE_PEER;

    constexpr uint8_t PRIO_SERVER = 10;
    constexpr uint8_t PRIO_ABOVE_SERVER = 11; // preempts the server
    constexpr uint8_t PRIO_HIGH = 9;
    constexpr uint8_t PRIO_LOW = 8;
    constexpr uint8_t PRIO_PEER_RUNNING = 1; // lower than the threads being woken

    class FusedWake : public KSeam
    {
    };

    // Read the peer request using that core's fixture identity.
    bool owed_on(uint32_t core)
    {
        uint32_t const was = g_core;
        g_core = core;
        bool const owed = kickos_kernel_core_resched_owed() != 0;
        g_core = was;
        return owed;
    }

    // Clear requests produced by setup.
    void clear_peer_ask()
    {
        uint32_t const was = g_core;
        g_core = CORE_PEER;
        (void)klock_resched_take();
        g_core = was;
    }

    // Server with a caller waiting for its reply and a queued plain sender.
    // Tests choose priorities and affinities to exercise both wake orders.
    struct Fused
    {
        Thread* server;
        Thread* answered; // waits for the reply, readied by the reply half
        Thread* sender;   // queued on the endpoint, readied by the receive half
        Thread* peer_running;
        uint32_t ep_cap;
        kos_reply_t reply_to;
        uint8_t server_buf[8];
        uint8_t sender_buf[4];
    };

    void stage(Fused* f, uint8_t answered_prio, uint32_t answered_affinity, uint8_t sender_prio,
               uint32_t sender_affinity)
    {
        f->server = seat_pool(0, PRIO_SERVER);
        f->answered = seat_pool(1, answered_prio);
        f->sender = seat_pool(2, sender_prio);
        f->peer_running = seat_pool(3, PRIO_PEER_RUNNING);
        f->server->affinity = ON_ME;
        f->answered->affinity = answered_affinity;
        f->sender->affinity = sender_affinity;
        f->peer_running->affinity = ON_PEER;
        memset(f->server_buf, 0, sizeof(f->server_buf));
        for (size_t i = 0; i < sizeof(f->sender_buf); i++)
        {
            f->sender_buf[i] = static_cast<uint8_t>(i + 1);
        }
        attach_caps(f->server, KICKOS_SEAM_CAP_WIDTH);
        // Block the clients before scheduling so a higher-priority client cannot
        // run ahead of the server during setup.
        for (Thread* t : {f->answered, f->sender})
        {
            detach_ready(t);
            testfix::seat_blocked(t);
        }
        {
            IrqLock lock;
            sched::reschedule(nullptr, lock);
        }
        ASSERT_EQ(sched::current(), f->server);
        // Give the peer a running thread so it is eligible for reschedule requests.
        detach_ready(f->peer_running);
        f->peer_running->state.to<ThreadState::RUNNING>();
        kickos::testfix::seat_running_on(f->peer_running, CORE_PEER);

        Endpoint* const ep = endpoint();
        {
            IrqLock lock;
            int const idx = kernel().endpoints.index_of(ep);
            ASSERT_EQ(cap_install(f->server, kernel().endpoints.handle_for(idx),
                                  CapType::CAP_ENDPOINT, CAP_WAIT, &f->ep_cap),
                      0);
            f->answered->call_state = CALL_REPLY_WAIT;
            f->answered->call_id += REPLY_CALL_STEP;
            f->reply_to = f->answered->call_id;
            reply_donor_park(f->server, f->answered);
            // A plain send lets receive return immediately, exercising the guard
            // destructor instead of transferring its wake to a park.
            f->sender->ipc.buf = reinterpret_cast<uintptr_t>(f->sender_buf);
            f->sender->ipc.len = sizeof(f->sender_buf);
            f->sender->call_state = CALL_NONE;
            f->sender->wait_kind = WAIT_EP_SEND;
            f->sender->wait_obj = ep;
            f->sender->wait_queue = &ep->send_waiters;
            ep->send_waiters.push_back(&f->sender->link);
        }
        clear_peer_ask();
    }

    // Server of one IRQ, with no event pending.
    struct Line
    {
        Thread* server;
        uint32_t irq;
        uint32_t note;
        uint32_t bit;
    };

    // Use a real attached line, so the kernel can rearm and consume its bit.
    // l->server is seated, running and pinned to ON_ME.
    void attach_a_line(Line* l)
    {
        l->irq = KCAP_INVALID;
        l->note = KCAP_INVALID;
        l->bit = 1u << 0; // the IRQ watch copies the capability's badge; unbadged is bit 0
        ASSERT_EQ(irq_claim(l->server, 5, 0, &l->irq), 0);
        ASSERT_EQ(notify_create(l->server, &l->note), 0);
        ASSERT_EQ(watch_call(l->server, watch_spec(KOS_WATCH_IRQ, KOS_IRQ_FIRED), l->irq, l->note, 0), 0);
        ASSERT_EQ(pending_on(l->server, l->note), 0u);
    }

    void seat_server_with_a_line(Line* l)
    {
        l->server = seat_pool(0, PRIO_SERVER);
        // Pinned where it runs: a line is claimed and waited on only by a thread that cannot
        // migrate.
        l->server->affinity = ON_ME;
        attach_caps(l->server, KICKOS_SEAM_CAP_WIDTH);
        {
            IrqLock lock;
            sched::reschedule(nullptr, lock);
        }
        ASSERT_NO_FATAL_FAILURE(attach_a_line(l));
    }

    // Combine a valid flag with an unknown bit to test unknown-bit rejection.
    constexpr uint32_t FLAGS_WITH_AN_UNDEFINED_BIT = KOS_RECV_NO_INFO | (KOS_RECV_NO_INFO << 1);

    int32_t serve(Fused* f)
    {
        kos_reply_recv_opts opts{};
        kos_reply_recv_opts_init(&opts, f->ep_cap, 0, KOS_NEVER);
        return endpoint_reply_recv(f->reply_to, reinterpret_cast<uintptr_t>(f->server_buf),
                                   kos_call_lens_pack(0, sizeof(f->server_buf)),
                                   reinterpret_cast<uintptr_t>(&opts));
    }
}

// The replied caller has higher priority. The sender can run only on the
// peer and still needs a reschedule request.
TEST_F(FusedWake, the_sender_behind_the_answered_caller_is_announced)
{
    Fused f{};
    ASSERT_NO_FATAL_FAILURE(stage(&f, PRIO_HIGH, ON_ME, PRIO_LOW, ON_PEER));

    ASSERT_EQ(serve(&f), static_cast<int32_t>(sizeof(f.sender_buf)));
    ASSERT_EQ(f.answered->wait_result, 0);
    ASSERT_EQ(f.sender->state, ThreadState::HANDED) << "fixture: the sender was handed to the peer";
    EXPECT_TRUE(owed_on(CORE_PEER))
      << "the popped sender runs only on the peer, which was never asked";
}

// The sender has higher priority, so the replied caller needs a peer request.
TEST_F(FusedWake, the_answered_caller_the_sender_outranks_is_announced)
{
    Fused f{};
    ASSERT_NO_FATAL_FAILURE(stage(&f, PRIO_LOW, ON_PEER, PRIO_HIGH, ON_ME));

    ASSERT_EQ(serve(&f), static_cast<int32_t>(sizeof(f.sender_buf)));
    ASSERT_EQ(f.answered->state, ThreadState::HANDED)
        << "fixture: the answered caller was handed to the peer";
    ASSERT_EQ(f.sender->state, ThreadState::READY);
    EXPECT_TRUE(owed_on(CORE_PEER))
      << "the answered caller runs only on the peer, which was never asked";
}

// Check both local selection of the highest-priority thread and notification
// of the peer for the other thread.
TEST_F(FusedWake, the_seat_goes_to_the_highest_while_the_peer_hears_about_the_rest)
{
    Fused f{};
    ASSERT_NO_FATAL_FAILURE(stage(&f, PRIO_ABOVE_SERVER, ON_ME, PRIO_LOW, ON_PEER));

    ASSERT_EQ(serve(&f), static_cast<int32_t>(sizeof(f.sender_buf)));
    EXPECT_EQ(sched::current(), f.answered) << "the deferred seat was not fed the highest";
    EXPECT_TRUE(owed_on(CORE_PEER));
}

// A failure must replace the accepted mask with zero consumed bits.
TEST_F(FusedWake, a_refused_receive_reports_no_notification_consumed)
{
    Line l{};
    ASSERT_NO_FATAL_FAILURE(seat_server_with_a_line(&l));

    kos_reply_recv_opts opts{};
    kos_reply_recv_opts_init(&opts, KOS_CAP_NONE, 0, KOS_NEVER);
    opts.notify = l.bit;
    opts.notify_cap = l.note;
    EXPECT_EQ(endpoint_reply_recv(KOS_REPLY_NONE, 0, 0, reinterpret_cast<uintptr_t>(&opts)),
              -KOS_EBADF);
    EXPECT_EQ(opts.notify, 0u) << "the accepted mask was reported back as consumed";
    EXPECT_EQ(l.server->notify_on, nullptr)
        << "the window outlived the receive that opened it";
}

// A server buffer the boundary check refuses still spends the address and answers the caller.
TEST_F(FusedWake, a_refused_server_buffer_spends_the_address_and_faults_the_caller)
{
    Fused f{};
    ASSERT_NO_FATAL_FAILURE(stage(&f, PRIO_LOW, ON_ME, PRIO_LOW, ON_ME));

    g_ipc_seam_refuse_rw = reinterpret_cast<uintptr_t>(f.server_buf);
    int32_t const rc = serve(&f);
    g_ipc_seam_refuse_rw = 0;

    EXPECT_EQ(rc, -KOS_EFAULT);
    EXPECT_EQ(f.answered->state, ThreadState::READY) << "the caller stayed parked on a spent address";
    EXPECT_EQ(f.answered->wait_result, -KOS_EFAULT);
    EXPECT_EQ(f.sender->wait_kind, WAIT_EP_SEND) << "the receive half ran on a refused buffer";
    EXPECT_EQ(endpoint_reply(f.reply_to, reinterpret_cast<uintptr_t>(f.server_buf), 0u),
              -KOS_ESRCH)
        << "the address outlived the refusal";
}

TEST_F(FusedWake, a_reply_alone_from_a_refused_buffer_spends_the_address_and_faults_the_caller)
{
    Fused f{};
    ASSERT_NO_FATAL_FAILURE(stage(&f, PRIO_LOW, ON_ME, PRIO_LOW, ON_ME));

    g_ipc_seam_refuse_rw = reinterpret_cast<uintptr_t>(f.server_buf);
    int const rc =
        endpoint_reply(f.reply_to, reinterpret_cast<uintptr_t>(f.server_buf), sizeof(f.server_buf));
    g_ipc_seam_refuse_rw = 0;

    EXPECT_EQ(rc, -KOS_EFAULT);
    EXPECT_EQ(f.answered->state, ThreadState::READY) << "the caller stayed parked on a spent address";
    EXPECT_EQ(f.answered->wait_result, -KOS_EFAULT);
    EXPECT_EQ(endpoint_reply(f.reply_to, reinterpret_cast<uintptr_t>(f.server_buf), 0u),
              -KOS_ESRCH)
        << "the address outlived the refusal";
}

// Unknown flags must still write back zero after opts validation succeeds.
TEST_F(FusedWake, an_undefined_flag_bit_reports_no_notification_consumed)
{
    Line l{};
    ASSERT_NO_FATAL_FAILURE(seat_server_with_a_line(&l));

    kos_reply_recv_opts opts{};
    kos_reply_recv_opts_init(&opts, KOS_CAP_NONE, FLAGS_WITH_AN_UNDEFINED_BIT, KOS_NEVER);
    opts.notify = l.bit;
    opts.notify_cap = l.note;
    EXPECT_EQ(endpoint_reply_recv(KOS_REPLY_NONE, 0, 0, reinterpret_cast<uintptr_t>(&opts)),
              -KOS_EINVAL);
    EXPECT_EQ(opts.notify, 0u) << "the accepted mask was reported back as consumed";
}

// Reject buf while accepting opts to isolate payload validation.
TEST_F(FusedWake, an_unusable_payload_buffer_reports_no_notification_consumed)
{
    Line l{};
    ASSERT_NO_FATAL_FAILURE(seat_server_with_a_line(&l));

    uint8_t payload[4] = {};
    kos_reply_recv_opts opts{};
    kos_reply_recv_opts_init(&opts, KOS_CAP_NONE, 0, KOS_NEVER);
    opts.notify = l.bit;
    opts.notify_cap = l.note;
    g_ipc_seam_refuse_rw = reinterpret_cast<uintptr_t>(payload);
    int32_t const rc = endpoint_reply_recv(KOS_REPLY_NONE, reinterpret_cast<uintptr_t>(payload),
                                           kos_call_lens_pack(0, sizeof(payload)),
                                           reinterpret_cast<uintptr_t>(&opts));
    g_ipc_seam_refuse_rw = 0;
    EXPECT_EQ(rc, -KOS_EFAULT);
    EXPECT_EQ(opts.notify, 0u) << "the accepted mask was reported back as consumed";
}

// An unwritable mask word answers EFAULT ahead of the flags' error.
TEST_F(FusedWake, a_refused_write_back_of_the_consumed_mask_answers_efault)
{
    Line l{};
    ASSERT_NO_FATAL_FAILURE(seat_server_with_a_line(&l));

    kos_reply_recv_opts opts{};
    kos_reply_recv_opts_init(&opts, KOS_CAP_NONE, FLAGS_WITH_AN_UNDEFINED_BIT, KOS_NEVER);
    opts.notify = l.bit;
    opts.notify_cap = l.note;
    g_ipc_seam_refuse_write = reinterpret_cast<uintptr_t>(&opts.notify);
    int32_t const rc = endpoint_reply_recv(KOS_REPLY_NONE, 0, 0,
                                           reinterpret_cast<uintptr_t>(&opts));
    g_ipc_seam_refuse_write = 0;
    EXPECT_EQ(rc, -KOS_EFAULT) << "the refused write-back was reported as the original error";
}

// A real event must return its bit, ruling out unconditional zero write-back.
TEST_F(FusedWake, a_consumed_notification_is_still_reported)
{
    Line l{};
    ASSERT_NO_FATAL_FAILURE(seat_server_with_a_line(&l));
    ASSERT_EQ(notify_signal(l.server, l.note), 0);
    ASSERT_EQ(pending_on(l.server, l.note) & l.bit, l.bit);

    kos_reply_recv_opts opts{};
    kos_reply_recv_opts_init(&opts, KOS_CAP_NONE, 0, KOS_NEVER);
    opts.notify = l.bit;
    opts.notify_cap = l.note;
    EXPECT_EQ(endpoint_reply_recv(KOS_REPLY_NONE, 0, 0, reinterpret_cast<uintptr_t>(&opts)),
              -KOS_ENOTIFY);
    EXPECT_EQ(opts.notify, l.bit);
}

// The fused wait over a line admits only a server pinned to that line's claim core, and a
// refused one consumes nothing: the pending bit is still there for the admitted retry.
TEST_F(FusedWake, a_fused_wait_over_a_line_refuses_a_server_not_pinned_to_its_claim_core)
{
    Line l{};
    ASSERT_NO_FATAL_FAILURE(seat_server_with_a_line(&l));
    ASSERT_EQ(notify_signal(l.server, l.note), 0);

    l.server->affinity = ON_ME | ON_PEER;
    kos_reply_recv_opts opts{};
    kos_reply_recv_opts_init(&opts, KOS_CAP_NONE, 0, KOS_NEVER);
    opts.notify = l.bit;
    opts.notify_cap = l.note;
    EXPECT_EQ(endpoint_reply_recv(KOS_REPLY_NONE, 0, 0, reinterpret_cast<uintptr_t>(&opts)),
              -KOS_EPERM);
    EXPECT_EQ(opts.notify, 0u);
    EXPECT_EQ(pending_on(l.server, l.note) & l.bit, l.bit) << "the refused wait consumed the bit";

    l.server->affinity = ON_ME;
    opts.notify = l.bit;
    opts.notify_cap = l.note;
    EXPECT_EQ(endpoint_reply_recv(KOS_REPLY_NONE, 0, 0, reinterpret_cast<uintptr_t>(&opts)),
              -KOS_ENOTIFY);
    EXPECT_EQ(opts.notify, l.bit);
}

namespace
{
    uint32_t g_signalled_note = KCAP_INVALID;

    // The fixture poisons the parked result, which a delivery leaves as the wait wrote it.
    void signal_the_parked_server(Thread* parked)
    {
        parked->wait_result = 0;
        ASSERT_EQ(notify_signal(parked, g_signalled_note), 0);
    }

    uintptr_t g_word_refused_at_park = 0;

    void signal_the_parked_server_and_refuse_the_word(Thread* parked)
    {
        signal_the_parked_server(parked);
        g_ipc_seam_refuse_write = g_word_refused_at_park;
    }
}

TEST_F(FusedWake, a_signal_raised_at_the_park_wakes_the_waiter_with_its_bit)
{
    Line l{};
    ASSERT_NO_FATAL_FAILURE(seat_server_with_a_line(&l));
    g_signalled_note = l.note;
    wake_next_park(signal_the_parked_server);

    ASSERT_EQ(notify_wait(l.server, l.note, l.bit, KOS_LIMIT_NONE), notify_wait_bits(l.bit));
}

// A mask word the kernel cannot write takes none of the pending bits.
TEST_F(FusedWake, a_refused_write_back_leaves_the_consumed_notification_pending)
{
    Line l{};
    ASSERT_NO_FATAL_FAILURE(seat_server_with_a_line(&l));
    ASSERT_EQ(notify_signal(l.server, l.note), 0);

    kos_reply_recv_opts opts{};
    kos_reply_recv_opts_init(&opts, KOS_CAP_NONE, 0, KOS_NEVER);
    opts.notify = l.bit;
    opts.notify_cap = l.note;
    g_ipc_seam_refuse_write = reinterpret_cast<uintptr_t>(&opts.notify);
    int32_t const rc = endpoint_reply_recv(KOS_REPLY_NONE, 0, 0, reinterpret_cast<uintptr_t>(&opts));
    g_ipc_seam_refuse_write = 0;
    EXPECT_EQ(rc, -KOS_EFAULT);
    EXPECT_EQ(pending_on(l.server, l.note) & l.bit, l.bit) << "the refused write-back took the bit";

    opts.notify = l.bit;
    opts.notify_cap = l.note;
    EXPECT_EQ(endpoint_reply_recv(KOS_REPLY_NONE, 0, 0, reinterpret_cast<uintptr_t>(&opts)),
              -KOS_ENOTIFY);
    EXPECT_EQ(opts.notify, l.bit);
    EXPECT_EQ(pending_on(l.server, l.note) & l.bit, 0u);
}

// A mask word unwritable from the start refuses the call before its reply or its receive.
TEST_F(FusedWake, an_unwritable_mask_word_refuses_the_call_before_anything_is_done)
{
    Fused f{};
    ASSERT_NO_FATAL_FAILURE(stage(&f, PRIO_HIGH, ON_ME, PRIO_LOW, ON_ME));

    kos_reply_recv_opts opts{};
    kos_reply_recv_opts_init(&opts, f.ep_cap, 0, KOS_NEVER);
    opts.notify = 1u;
    g_ipc_seam_refuse_write = reinterpret_cast<uintptr_t>(&opts.notify);
    int32_t const rc = endpoint_reply_recv(f.reply_to, reinterpret_cast<uintptr_t>(f.server_buf),
                                           kos_call_lens_pack(0, sizeof(f.server_buf)),
                                           reinterpret_cast<uintptr_t>(&opts));
    g_ipc_seam_refuse_write = 0;
    EXPECT_EQ(rc, -KOS_EFAULT);
    EXPECT_EQ(f.answered->call_state, CALL_REPLY_WAIT) << "the refused call replied";
    EXPECT_EQ(f.sender->wait_kind, WAIT_EP_SEND) << "the refused call received";
}

// A message received in the call is answered as received when the write-back is refused, and
// the word reads no bit consumed rather than the accepted mask.
TEST_F(FusedWake, a_refused_write_back_still_answers_the_received_message)
{
    Fused f{};
    ASSERT_NO_FATAL_FAILURE(stage(&f, PRIO_HIGH, ON_ME, PRIO_LOW, ON_ME));
    Line l{};
    l.server = f.server;
    ASSERT_NO_FATAL_FAILURE(attach_a_line(&l));

    kos_reply_recv_opts opts{};
    kos_reply_recv_opts_init(&opts, f.ep_cap, 0, KOS_NEVER);
    opts.notify = l.bit;
    opts.notify_cap = l.note;
    g_ipc_seam_refuse_write_from_copy = reinterpret_cast<uintptr_t>(&opts.notify);
    int32_t const rc = endpoint_reply_recv(f.reply_to, reinterpret_cast<uintptr_t>(f.server_buf),
                                           kos_call_lens_pack(0, sizeof(f.server_buf)),
                                           reinterpret_cast<uintptr_t>(&opts));
    bool const refused_mid_call = g_ipc_seam_refuse_write != 0;
    g_ipc_seam_refuse_write_from_copy = 0;
    g_ipc_seam_refuse_write = 0;
    ASSERT_TRUE(refused_mid_call) << "fixture: no copy armed the refusal";
    EXPECT_EQ(rc, static_cast<int32_t>(sizeof(f.sender_buf))) << "the received message was dropped";
    EXPECT_EQ(memcmp(f.server_buf, f.sender_buf, sizeof(f.sender_buf)), 0);
    EXPECT_EQ(opts.notify, 0u) << "the accepted mask reads as consumed bits";
}

// A receive taking a queued plain send whose info store is refused, the payload landed, answers
// both ends EFAULT.
TEST_F(FusedWake, a_refused_info_store_after_a_queued_send_landed_fails_both_ends)
{
    Fused f{};
    ASSERT_NO_FATAL_FAILURE(stage(&f, PRIO_HIGH, ON_ME, PRIO_LOW, ON_ME));

    kos_reply_recv_opts opts{};
    kos_reply_recv_opts_init(&opts, f.ep_cap, 0, KOS_NEVER);
    g_ipc_seam_refuse_write_from_copy = reinterpret_cast<uintptr_t>(&opts.info);
    int32_t const rc = endpoint_reply_recv(KOS_REPLY_NONE, reinterpret_cast<uintptr_t>(f.server_buf),
                                           kos_call_lens_pack(0, sizeof(f.server_buf)),
                                           reinterpret_cast<uintptr_t>(&opts));
    bool const refused_mid_call = g_ipc_seam_refuse_write != 0;
    g_ipc_seam_refuse_write_from_copy = 0;
    g_ipc_seam_refuse_write = 0;
    ASSERT_TRUE(refused_mid_call) << "fixture: no copy armed the refusal";
    EXPECT_EQ(memcmp(f.server_buf, f.sender_buf, sizeof(f.sender_buf)), 0)
        << "fixture: the payload did not land";
    EXPECT_EQ(rc, -KOS_EFAULT) << "the receiver was answered with stale info";
    EXPECT_EQ(f.sender->wait_result, -KOS_EFAULT) << "the sender was answered as delivered";
}

// The same after a park, the bit raised while the receive waits.
TEST_F(FusedWake, a_parked_receive_whose_write_back_is_refused_leaves_the_bit_pending)
{
    Line l{};
    ASSERT_NO_FATAL_FAILURE(seat_server_with_a_line(&l));
    Endpoint* const ep = endpoint();
    uint32_t ep_cap = KCAP_INVALID;
    {
        IrqLock lock;
        int const idx = kernel().endpoints.index_of(ep);
        ASSERT_EQ(cap_install(l.server, kernel().endpoints.handle_for(idx), CapType::CAP_ENDPOINT,
                              CAP_WAIT, &ep_cap),
                  0);
    }
    g_signalled_note = l.note;
    wake_next_park(signal_the_parked_server_and_refuse_the_word);

    uint8_t buf[4] = {};
    kos_reply_recv_opts opts{};
    kos_reply_recv_opts_init(&opts, ep_cap, 0, KOS_NEVER);
    opts.notify = l.bit;
    opts.notify_cap = l.note;
    g_word_refused_at_park = reinterpret_cast<uintptr_t>(&opts.notify);
    int32_t const rc = endpoint_reply_recv(KOS_REPLY_NONE, reinterpret_cast<uintptr_t>(buf),
                                           kos_call_lens_pack(0, sizeof(buf)),
                                           reinterpret_cast<uintptr_t>(&opts));
    g_ipc_seam_refuse_write = 0;
    g_word_refused_at_park = 0;
    EXPECT_EQ(rc, -KOS_EFAULT);
    EXPECT_EQ(pending_on(l.server, l.note) & l.bit, l.bit)
        << "the refused write-back took the bit the receive woke for";
    EXPECT_EQ(opts.notify, 0u) << "the accepted mask reads as consumed bits";
}

namespace
{
    constexpr uint8_t PRIO_WORKER = 4;
    constexpr uint8_t PRIO_RECEIVER = 5;
    constexpr uint8_t PRIO_CALLER = 9;
    constexpr uint8_t PRIO_SENDER = 11;

    Thread* seat_on_me(int slot, uint8_t prio)
    {
        Thread* const t = seat_pool(slot, prio);
        t->affinity = ON_ME;
        return t;
    }

    // `t` parked on `ep`'s senders with a four-byte message, as a call or a plain send.
    void queue_on(Thread* t, Endpoint* ep, CallState as)
    {
        static uint8_t message[4] = {1, 2, 3, 4};
        park_plain_sender(t, ep);
        t->ipc.buf = reinterpret_cast<uintptr_t>(message);
        t->ipc.len = sizeof(message);
        t->call_rx_cap = sizeof(message);
        t->call_state = as;
    }

    // `receiver` running, its first receive on `ep` taking what is queued there.
    void first_receive(Thread* receiver, Endpoint* ep, kos_reply_recv_opts* opts)
    {
        attach_caps(receiver, KICKOS_SEAM_CAP_WIDTH);
        uint32_t cap = KCAP_INVALID;
        {
            IrqLock lock;
            ASSERT_EQ(cap_install(receiver,
                                  kernel().endpoints.handle_for(kernel().endpoints.index_of(ep)),
                                  CapType::CAP_ENDPOINT, CAP_WAIT, &cap),
                      0);
            sched::reschedule(nullptr, lock);
        }
        ASSERT_EQ(sched::current(), receiver);
        uint8_t buf[4] = {};
        kos_reply_recv_opts_init(opts, cap, 0, KOS_NEVER);
        ASSERT_EQ(endpoint_reply_recv(KOS_REPLY_NONE, reinterpret_cast<uintptr_t>(buf),
                                      kos_call_lens_pack(0, sizeof(buf)),
                                      reinterpret_cast<uintptr_t>(opts)),
                  static_cast<int32_t>(sizeof(buf)));
    }
}

// The server before this receiver is parked on a mutex: what the queued caller lent it, and
// through it the mutex's holder, ends when another thread takes the call.
TEST_F(FusedWake, a_call_taken_by_another_receiver_ends_what_it_lent_the_server_before)
{
    Endpoint* const ep = endpoint();
    Thread* const holder = seat_on_me(0, PRIO_WORKER);
    Thread* const before = seat_on_me(1, PRIO_RECEIVER);
    Thread* const caller = seat_on_me(2, PRIO_CALLER);
    Thread* const receiver = seat_on_me(3, PRIO_SERVER);
    uint32_t word = 0;
    park_mutex_waiter(before, own_mutex(holder, &word));
    queue_on(caller, ep, CALL_SEND_WAIT);
    {
        IrqLock lock;
        endpoint_server_set(ep, before);
        pi_settle(before, lock);
    }
    ASSERT_EQ(before->prio, PRIO_CALLER) << "fixture: the caller lends to the server";
    ASSERT_EQ(holder->prio, PRIO_CALLER) << "fixture: and through it to the holder";

    kos_reply_recv_opts opts{};
    ASSERT_NO_FATAL_FAILURE(first_receive(receiver, ep, &opts));

    ASSERT_NE(opts.info.reply_to, KOS_REPLY_NONE) << "fixture: the call was taken";
    EXPECT_EQ(before->prio, PRIO_RECEIVER) << "a thread that owes nothing keeps the caller's priority";
    EXPECT_EQ(holder->prio, PRIO_RECEIVER) << "and so does the holder of the mutex it waits on";
}

// Callers queued before the server's first receive lend to it from that receive on, also where it
// takes a more urgent plain send first.
TEST_F(FusedWake, a_caller_queued_before_the_first_receive_lends_to_the_server_that_makes_it)
{
    Endpoint* const ep = endpoint();
    Thread* const server = seat_on_me(0, PRIO_RECEIVER);
    Thread* const caller = seat_on_me(1, PRIO_CALLER);
    Thread* const sender = seat_on_me(2, PRIO_SENDER);
    queue_on(caller, ep, CALL_SEND_WAIT);
    queue_on(sender, ep, CALL_NONE);

    kos_reply_recv_opts opts{};
    ASSERT_NO_FATAL_FAILURE(first_receive(server, ep, &opts));

    ASSERT_EQ(opts.info.reply_to, KOS_REPLY_NONE) << "fixture: the plain send was taken first";
    ASSERT_EQ(caller->wait_kind, WAIT_EP_SEND) << "fixture: the caller still waits";
    EXPECT_EQ(server->prio, PRIO_CALLER) << "the waiting caller lends its server nothing";
}

namespace
{
    void expect_nobody_waits_on(Thread* receiver)
    {
        IrqLock lock;
        EXPECT_EQ(receiver->reply_waiters.head, nullptr) << "a caller still waits for its reply";
    }
}

// The metadata's word turns unwritable once the receive is under way, past its boundary check.
TEST_F(FusedWake, a_receive_whose_metadata_is_refused_keeps_no_caller)
{
    Endpoint* const ep = endpoint();
    Thread* const server = seat_on_me(0, PRIO_SERVER);
    Thread* const caller = seat_on_me(1, PRIO_LOW);
    queue_on(caller, ep, CALL_SEND_WAIT);
    attach_caps(server, KICKOS_SEAM_CAP_WIDTH);
    uint32_t cap = KCAP_INVALID;
    {
        IrqLock lock;
        ASSERT_EQ(cap_install(server,
                              kernel().endpoints.handle_for(kernel().endpoints.index_of(ep)),
                              CapType::CAP_ENDPOINT, CAP_WAIT, &cap),
                  0);
        sched::reschedule(nullptr, lock);
    }
    ASSERT_EQ(sched::current(), server);
    uint8_t buf[4] = {};
    kos_reply_recv_opts opts{};
    kos_reply_recv_opts_init(&opts, cap, 0, KOS_NEVER);

    g_ipc_seam_refuse_write = reinterpret_cast<uintptr_t>(&opts.info);
    int32_t const rc = endpoint_reply_recv(KOS_REPLY_NONE, reinterpret_cast<uintptr_t>(buf),
                                           kos_call_lens_pack(0, sizeof(buf)),
                                           reinterpret_cast<uintptr_t>(&opts));
    g_ipc_seam_refuse_write = 0;

    EXPECT_EQ(rc, -KOS_EFAULT);
    EXPECT_EQ(caller->wait_result, -KOS_EFAULT) << "the caller would wait for ever";
    EXPECT_EQ(caller->call_state, CALL_NONE);
    expect_nobody_waits_on(server);
}

// The same refusal met by the caller, which finds the receiver parked.
TEST_F(FusedWake, a_call_to_a_receiver_whose_metadata_is_refused_leaves_it_no_caller)
{
    Endpoint* const ep = endpoint();
    Thread* const caller = seat_on_me(0, PRIO_HIGH);
    Thread* const server = seat_on_me(1, PRIO_LOW);
    attach_caps(caller, KICKOS_SEAM_CAP_WIDTH);
    attach_caps(server, KICKOS_SEAM_CAP_WIDTH);
    static uint8_t rx[4];
    static kos_recv_info info;
    uint32_t cap = KCAP_INVALID;
    {
        IrqLock lock;
        ASSERT_EQ(cap_install(caller,
                              kernel().endpoints.handle_for(kernel().endpoints.index_of(ep)),
                              CapType::CAP_ENDPOINT, CAP_SIGNAL, &cap),
                  0);
        ep->recv_holders = 1;
        detach_ready(server);
        testfix::seat_blocked(server);
        server->ipc.buf = reinterpret_cast<uintptr_t>(rx);
        server->ipc.len = sizeof(rx);
        server->ipc.badge_out = reinterpret_cast<uintptr_t>(&info);
        server->wait_result = WAIT_RESULT_POISON;
        server->wait_kind = WAIT_EP_RECV;
        server->wait_obj = ep;
        server->wait_queue = &ep->recv_waiters;
        ep->recv_waiters.push_back(&server->link);
        sched::reschedule(nullptr, lock);
    }
    ASSERT_EQ(sched::current(), caller);
    uint8_t buf[4] = {1, 2, 3, 4};

    g_ipc_seam_refuse_write = reinterpret_cast<uintptr_t>(&info);
    int32_t const rc = endpoint_call(cap, reinterpret_cast<uintptr_t>(buf), sizeof(buf),
                                     sizeof(buf), KOS_LIMIT_NONE);
    g_ipc_seam_refuse_write = 0;

    EXPECT_EQ(rc, -KOS_EFAULT);
    EXPECT_EQ(server->wait_result, -KOS_EFAULT) << "the receiver has left the queue";
    EXPECT_EQ(server->state, ThreadState::READY);
    EXPECT_EQ(caller->call_state, CALL_NONE);
    expect_nobody_waits_on(server);
}

// A fresh endpoint receives through its creator, who may also seat another receiver.
TEST_F(FusedWake, a_created_endpoint_counts_its_creator_s_rights)
{
    Thread* const creator = seat_on_me(0, PRIO_SERVER);
    attach_caps(creator, KICKOS_SEAM_CAP_WIDTH);
    {
        IrqLock lock;
        sched::reschedule(nullptr, lock);
    }
    ASSERT_EQ(sched::current(), creator);
    uint32_t cap = KCAP_INVALID;
    ASSERT_EQ(endpoint_create(&cap), 0);
    IrqLock lock;
    Endpoint const* const ep = kernel().endpoints.resolve(cap_obj(*cap_lookup(creator, cap)));
    ASSERT_NE(ep, nullptr);
    EXPECT_EQ(ep->recv_holders, 1u);
    EXPECT_EQ(ep->handout_holders, 1u);
}

namespace
{
    constexpr uint32_t READY_BIT_INDEX = 4;
    constexpr uint32_t READY_BIT = 1u << READY_BIT_INDEX;

    // A server whose own first receive raises, through its creator's watch on its readiness, a bit
    // that receive accepts.
    struct Told
    {
        Thread* server;
        Task* task;
        int ep_obj;
        int note_obj;
        kos_reply_recv_opts opts;
    };
    Told g_told;
    // The accepted bits found pending at a park, which nothing would raise again.
    uint32_t g_slept_over = 0;

    void watch_readiness()
    {
        IrqLock lock;
        task_ready_seat(g_told.task, g_told.ep_obj);
        task_watch_arm(g_told.task, g_told.note_obj, READY_BIT_INDEX, KOS_TASK_READY, lock);
    }

    void end_the_park(Thread* parked)
    {
        g_slept_over = kernel().notifies.resolve(g_told.note_obj)->pending & READY_BIT;
        IrqLock lock;
        thread_abort_park(parked, -KOS_ETIMEDOUT, lock);
    }

    void watch_then_receive_again(Thread* parked)
    {
        watch_readiness();
        {
            IrqLock lock;
            thread_abort_park(parked, RECV_AGAIN, lock);
        }
        wake_next_park(end_the_park);
    }

    void seat_told_server()
    {
        g_told = Told{};
        g_slept_over = 0;
        g_told.server = seat_on_me(0, PRIO_SERVER);
        attach_caps(g_told.server, KICKOS_SEAM_CAP_WIDTH);
        g_told.task = g_told.server->task;
        Endpoint* const ep = endpoint();
        g_told.ep_obj = kernel().endpoints.handle_for(kernel().endpoints.index_of(ep));
        uint32_t ep_cap = KCAP_INVALID;
        {
            IrqLock lock;
            ASSERT_EQ(cap_install(g_told.server, g_told.ep_obj, CapType::CAP_ENDPOINT, CAP_WAIT,
                                  &ep_cap),
                      0);
            sched::reschedule(nullptr, lock);
        }
        ASSERT_EQ(sched::current(), g_told.server);
        uint32_t note = KCAP_INVALID;
        ASSERT_EQ(notify_create(g_told.server, &note), 0);
        g_told.note_obj = cap_obj(*cap_lookup(g_told.server, note));
        kos_reply_recv_opts_init(&g_told.opts, ep_cap, 0, KOS_NEVER);
        g_told.opts.notify = READY_BIT;
        g_told.opts.notify_cap = note;
    }

    int32_t told_receive()
    {
        static uint8_t buf[4];
        return endpoint_reply_recv(KOS_REPLY_NONE, reinterpret_cast<uintptr_t>(buf),
                                   kos_call_lens_pack(0, sizeof(buf)),
                                   reinterpret_cast<uintptr_t>(&g_told.opts));
    }
}

TEST_F(FusedWake, a_receive_that_raises_a_bit_it_accepts_answers_it_and_does_not_park)
{
    ASSERT_NO_FATAL_FAILURE(seat_told_server());
    watch_readiness();
    wake_next_park(end_the_park);

    EXPECT_EQ(told_receive(), -KOS_ENOTIFY);
    EXPECT_EQ(g_slept_over, 0u) << "the server sleeps over a bit it waits for";
    EXPECT_EQ(g_told.opts.notify, READY_BIT);
    EXPECT_EQ(kernel().notifies.resolve(g_told.note_obj)->pending, 0u);
}

TEST_F(FusedWake, a_receive_made_again_answers_a_bit_it_raised_and_does_not_park)
{
    ASSERT_NO_FATAL_FAILURE(seat_told_server());
    wake_next_park(watch_then_receive_again);

    EXPECT_EQ(told_receive(), -KOS_ENOTIFY);
    EXPECT_EQ(g_slept_over, 0u) << "the server sleeps over a bit it waits for";
    EXPECT_EQ(g_told.opts.notify, READY_BIT);
    EXPECT_EQ(kernel().notifies.resolve(g_told.note_obj)->pending, 0u);
}

// A notification the thread may not wait on refuses the whole call: the reply half has not run,
// so the caller still waits and its address still answers.
TEST_F(FusedWake, a_refused_notification_leaves_the_call_open)
{
    Fused f{};
    ASSERT_NO_FATAL_FAILURE(stage(&f, PRIO_LOW, ON_ME, PRIO_LOW, ON_ME));
    uint32_t note = KCAP_INVALID;
    ASSERT_EQ(notify_create(f.server, &note), 0);
    uint32_t signal_only = KCAP_INVALID;
    {
        IrqLock lock;
        ASSERT_EQ(cap_install_copy(f.server, cap_obj(*cap_lookup(f.server, note)),
                                   CapType::CAP_NOTIFY, CAP_SIGNAL, 0u, &signal_only),
                  0);
    }
    struct
    {
        uint32_t cap;
        int32_t error;
    } const refused[] = {{KOS_CAP_NONE, -KOS_EBADF},
                         {f.ep_cap, -KOS_EBADF},
                         {signal_only, -KOS_EACCES}};
    for (auto const& r : refused)
    {
        kos_reply_recv_opts opts{};
        kos_reply_recv_opts_init(&opts, f.ep_cap, 0, KOS_NEVER);
        opts.notify = 1u;
        opts.notify_cap = r.cap;
        EXPECT_EQ(endpoint_reply_recv(f.reply_to, reinterpret_cast<uintptr_t>(f.server_buf),
                                      kos_call_lens_pack(0, sizeof(f.server_buf)),
                                      reinterpret_cast<uintptr_t>(&opts)),
                  r.error);
        EXPECT_EQ(opts.notify, 0u);
        EXPECT_EQ(f.answered->call_state, CALL_REPLY_WAIT) << "the refused call replied";
        EXPECT_EQ(f.sender->wait_kind, WAIT_EP_SEND) << "the refused call received";
    }

    EXPECT_EQ(endpoint_reply(f.reply_to, reinterpret_cast<uintptr_t>(f.server_buf), 0u), 0);
    EXPECT_EQ(f.answered->wait_result, 0);
}
