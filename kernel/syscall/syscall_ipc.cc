// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include <kickos/ampwindow.h>
#include <kickos/cap.h>
#include <kickos/console_tx.h>
#include <kickos/diag.h>
#include <kickos/endpoint.h>
#include <kickos/instance.h>
#include <kickos/irq.h>
#include <kickos/notify.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/kruntime.h>
#include <kickos/sched.h>
#include <kickos/stdout_port.h>
#include <kickos/sync.h>
#include <kickos/task.h>
#include <kickos/thread.h>
#include <kickos/time.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/rights.h>

#include "syscall_internal.h"

namespace kickos
{
#ifdef KICKOS_AMP_HOLD_COPY_HOOK
    // The host hold fixture resets a ring after the snapshot and before its second check.
    void amp_hold_after_snapshot();
#endif

    namespace
    {
        // Defers one local reschedule until the fused operation finishes or parks; the
        // other woken threads are placed across cores immediately. The destructor
        // completes nonparking paths, take() transfers completion to the park. Do not
        // call a nonreturning exit while this guard is live: it would skip the
        // destructor. Check park_cancel_pending before constructing it.
        class DeferredWake
        {
        public:
            explicit DeferredWake(Held held) : held_(held)
            {
            }
            DeferredWake(DeferredWake const&) = delete;
            DeferredWake& operator=(DeferredWake const&) = delete;

            // always_inline: the red-zone gate needs a frame size.
            __attribute__((always_inline)) ~DeferredWake()
            {
                Thread* const t = take();
                if (t != nullptr)
                {
                    sched::resched_after_wake(t, held_);
                }
            }

            [[gnu::hot]]
            void offer(Thread* t)
            {
                sched::keep_top(t, &top_, held_);
            }

            // Off its queue already: no reschedule here, the guard's completion makes it.
            [[gnu::hot]]
            void wake(Thread* t)
            {
                if (sched::wake_no_resched(t, held_))
                {
                    offer(t);
                }
            }

            [[nodiscard]] Thread* take()
            {
                Thread* const t = top_;
                top_ = nullptr;
                return t;
            }

            Held held() const
            {
                return held_;
            }

        private:
            Thread* top_ = nullptr;
            [[no_unique_address]] Held const held_;
        };

        // A send or call attempt's answer where it parked: no byte count or -KOS_E* is this.
        constexpr int32_t PARKED = INT32_MIN;
#if KICKOS_AMP_NODE
        // The answer of an attempt a far slot wake readied and whose endpoint is local by now, a
        // publish having moved the standard output: it goes again once that slot is handed on,
        // since a local park would keep it.
        constexpr int32_t NO_LONGER_FAR = INT32_MIN + 1;
#endif

#if KICKOS_AMP_NODE
        // Copy from a held ring slot into private storage while interrupts are open. A reset
        // returns the slot to the producer and then bumps the generation, both inside one masked
        // section; the second check discards a snapshot that raced that reset. Only the private
        // snapshot reaches user memory, so a later occupant's bytes cannot be delivered through
        // the old hold.
        __attribute__((noinline)) int32_t far_hold_copy(Thread* c, uint32_t hold, uintptr_t buf,
                                                        size_t n)
        {
            if (n > KOS_EP_MSG_MAX)
            {
                return -KOS_EPIPE;
            }
            uint8_t snapshot[KOS_EP_MSG_MAX];
            {
                IrqLock lock;
                if (not amp::hold_live(hold))
                {
                    return -KOS_EPIPE;
                }
            }
            void const* const src = amp::hold_payload(hold);
            if (src == nullptr)
            {
                return -KOS_EPIPE;
            }
            if (n != 0)
            {
                kmemcpy(snapshot, src, n);
            }
#ifdef KICKOS_AMP_HOLD_COPY_HOOK
            amp_hold_after_snapshot();
#endif
            {
                IrqLock lock;
                if (not amp::hold_live(hold))
                {
                    return -KOS_EPIPE;
                }
            }
            if (n != 0 and not kaccess_to_user(user_space_of(c), buf, snapshot, n))
            {
                return -KOS_EFAULT;
            }
            return 0;
        }

        // `tag` is the route the answer comes back on. Caller holds IrqLock. Returns bytes sent
        // or the mapped window error; the stage uses KOS_EP_MSG_MAX bytes of syscall stack.
        int32_t far_publish(Thread* c, Endpoint const* e, uintptr_t buf, size_t len,
                            amp::ReplyTag const& tag, uint32_t badge)
        {
            uint8_t stage[KOS_EP_MSG_MAX];
            if (not kaccess_from_user(stage, user_space_of(c), buf, len))
            {
                return -KOS_EFAULT;
            }
            amp::Sent const rc = amp::send(endpoint_far_node(e), e->far_port, tag, badge, stage,
                                           static_cast<uint32_t>(len));
            if (rc == amp::Sent::OK)
            {
                return static_cast<int32_t>(len);
            }
            // FULL past the room check is a far tail that moved back since that check read it.
            if (rc == amp::Sent::FULL or rc == amp::Sent::DEPTH)
            {
                return -KOS_EPIPE;
            }
            return -KOS_EINVAL;
        }

        // A far send or call its port's receiver has not taken yet. Its record holds the call
        // slot, and `ep1` is the bound endpoint's slot index plus one, 0 for a free entry.
        struct FarHeld
        {
            uint32_t record;
            uint32_t len;
            uint32_t seq;
            uint16_t ep1;
        };
        constexpr uint32_t FAR_HELD_MAX = amp::NODE_MAX * amp::RING_SLOTS;
        FarHeld g_far_held[amp::NODE_MAX][FAR_HELD_MAX];
        uint32_t g_far_held_seq[amp::NODE_MAX];
        // The entries of g_far_held with `ep1` set, dead records included.
        uint32_t g_far_held_count[amp::NODE_MAX];

        void far_held_clear(FarHeld& h)
        {
            h.ep1 = 0u;
            g_far_held_count[amp::self()]--;
        }

        // The oldest send or call held for endpoint slot `ep`, or nullptr. Caller holds IrqLock.
        FarHeld* far_held_oldest(int ep)
        {
            FarHeld* oldest = nullptr;
            for (FarHeld& h : g_far_held[amp::self()])
            {
                if (h.ep1 == 0u or static_cast<int>(h.ep1) - 1 != ep)
                {
                    continue;
                }
                if (oldest == nullptr or static_cast<int32_t>(h.seq - oldest->seq) < 0)
                {
                    oldest = &h;
                }
            }
            return oldest;
        }

        // Hands `c` the oldest send or call held for `e`, as a delivery would: the length it lands,
        // with Thread::far_hold naming the record. -1 where none is held. Caller holds IrqLock.
        int32_t far_held_take(Thread* c, Endpoint const* e, size_t cap_len)
        {
            if (g_far_held_count[amp::self()] == 0u)
            {
                return -1;
            }
            int const ep = kernel().endpoints.index_of(e);
            while (true)
            {
                FarHeld* const h = far_held_oldest(ep);
                if (h == nullptr)
                {
                    return -1;
                }
                uint32_t const record = h->record;
                uint32_t const len = h->len;
                far_held_clear(*h);
                // A resynchronisation answered the record and took its slot back.
                if (not amp::hold_live(record))
                {
                    continue;
                }
                if (amp::call_withdrawn(record))
                {
                    amp::inbound_withdraw(record);
                    continue;
                }
                c->far_hold = record + 1u;
                return static_cast<int32_t>(ipc_len_min(len, cap_len));
            }
        }

        static_assert(amp::LANE_MAX == KOS_AMP_RING_SLOTS,
                      "FarSendWaits holds one row per lane a call ring can have");

        // The waiter for a slot of lane `lane` of the ring toward `node` that goes first: the
        // highest priority, the earliest park among equals.
        Thread* far_slot_first(uint32_t node, uint32_t lane)
        {
            Kernel& k = kernel();
            Thread* first = nullptr;
            for (int s = 0; s < k.threads.next; s++)
            {
                Thread* const t = &k.threads.slots()[s];
                if (t->wait_kind != WAIT_EP_FAR_SEND or t->ipc.far_node != node
                    or t->ipc.far_lane != lane)
                {
                    continue;
                }
                if (first == nullptr or t->prio > first->prio)
                {
                    first = t;
                    continue;
                }
                uint32_t const ahead =
                    static_cast<uint32_t>(t->ipc.far_ticket - first->ipc.far_ticket);
                if (t->prio == first->prio and static_cast<int32_t>(ahead) < 0)
                {
                    first = t;
                }
            }
            return first;
        }

        // A refused ring takes no send, so every waiter of the lane is woken in one pass.
        void far_slot_wake_all(uint32_t node, uint32_t lane, Held held)
        {
            Kernel& k = kernel();
            for (int s = 0; s < k.threads.next; s++)
            {
                Thread* const t = &k.threads.slots()[s];
                if (t->wait_kind != WAIT_EP_FAR_SEND or t->ipc.far_node != node
                    or t->ipc.far_lane != lane)
                {
                    continue;
                }
                endpoint_far_send_leave(t);
                t->clear_wait_edge();
                t->wait_result = 0;
                sched::wake(t, held);
            }
        }

        void far_slot_wake(uint32_t least, Held held)
        {
            FarSendWaits& w = kernel().far_send;
            for (uint32_t to = 0; to < amp::NODE_MAX; to++)
            {
                for (uint32_t lane = 0; lane < amp::LANE_MAX; lane++)
                {
                    if (w.waiting[to][lane] == 0u)
                    {
                        continue;
                    }
                    uint32_t tail = 0;
                    uint32_t const room = amp::call_ring_room(to, lane, &tail);
                    uint32_t n = tail - w.seen[to][lane];
                    w.seen[to][lane] = tail;
                    if (n < least)
                    {
                        n = least;
                    }
                    if (room == amp::ROOM_REFUSED)
                    {
                        far_slot_wake_all(to, lane, held);
                        continue;
                    }
                    if (n > room)
                    {
                        n = room;
                    }
                    while (n != 0u and w.waiting[to][lane] != 0u)
                    {
                        Thread* const t = far_slot_first(to, lane);
                        KICKOS_ASSERT(t != nullptr);
                        endpoint_far_send_leave(t);
                        t->clear_wait_edge();
                        t->wait_result = 0;
                        sched::wake(t, held);
                        n--;
                    }
                }
            }
        }

        // Armed for an attempt a far slot wake readied: one that neither publishes nor parks
        // again hands the slot it was woken for to the next waiter.
        class FarSlotRelay
        {
        public:
            FarSlotRelay(bool armed, Held held) : armed_(armed), held_(held)
            {
            }
            FarSlotRelay(FarSlotRelay const&) = delete;
            FarSlotRelay& operator=(FarSlotRelay const&) = delete;

            ~FarSlotRelay()
            {
                if (armed_)
                {
                    far_slot_wake(1u, held_);
                }
            }

            void settled()
            {
                armed_ = false;
            }

        private:
            bool armed_;
            [[no_unique_address]] Held const held_;
        };

        // Publish to the far endpoint `e`, or where its port's lane of the peer's call ring is full
        // park `c` for a slot of that lane and answer PARKED, the epoch in `*out_epoch`.
        int32_t far_send_or_park(Thread* c, Endpoint const* e, uintptr_t buf, size_t len,
                                 amp::ReplyTag const& tag, uint32_t badge, WaitLimit const& limit,
                                 ParkToken const& ask, uint32_t* out_epoch, Held held)
        {
            uint32_t const node = endpoint_far_node(e);
            amp::Lane const ln = amp::lane_for(amp::Class::CALL, node, e->far_port);
            // The mint refuses a port the peer carries no lane for.
            KICKOS_ASSERT(ln.slots != 0u);
            uint32_t const lane = ln.index;
            uint32_t tail = 0;
            if (amp::call_ring_room(node, lane, &tail) != 0u)
            {
                return far_publish(c, e, buf, len, tag, badge);
            }
            *out_epoch = park_queueless(ask)(c, WAIT_EP_FAR_SEND, nullptr, held);
            endpoint_far_send_seat(c, node, lane, tail);
            ktime_limit_arm(c, limit, held);
            // No wake schedules this park; request a switch explicitly.
            sched::reschedule(nullptr, held);
            return PARKED;
        }

        // The far half of a send or a call: publish to `e` and park `c` until the serving node
        // answers, a receiver taking a send or replying to a call, or park it for a slot of a full
        // lane. Always PARKED unless the publication is refused. A send's answer is the count its
        // receiver took, at most `len`, so it seats `len` as the most its answer may claim. The
        // call id is committed only once the publication is taken.
        int32_t far_rendezvous(Thread* c, Endpoint* e, uintptr_t buf, size_t len,
                               size_t recv_cap, bool send, uint32_t badge, WaitLimit const& limit,
                               ParkToken const& ask, uint32_t* out_epoch, bool* out_far_slot,
                               FarSlotRelay* relay, Held held)
        {
            kos_reply_t const call_id = c->call_id + REPLY_CALL_STEP;
            amp::ReplyTag tag = amp::reply_tag(call_id);
            if (send)
            {
                tag.seq = tag.seq | amp::REPLY_SEND;
                recv_cap = len;
            }
            int32_t const sent =
                far_send_or_park(c, e, buf, len, tag, badge, limit, ask, out_epoch, held);
            if (sent == PARKED)
            {
                relay->settled();
                *out_far_slot = true;
                return PARKED;
            }
            if (sent < 0)
            {
                return sent;
            }
            relay->settled();
            c->call_id = call_id;
            reply_wait_seat(c, buf, recv_cap);
            uint32_t const node = endpoint_far_node(e);
            uint32_t const lane = amp::lane_for(amp::Class::CALL, node, e->far_port).index;
            // After reply_wait_seat, whose fields these share: the far reply reads none.
            c->ipc.far_node = node;
            c->ipc.far_lane = lane;
            c->ipc.far_at = amp::call_head(node, lane) - 1u;
            // Priority does not cross to the peer's scheduler.
            *out_epoch = park_queueless(ask)(c, WAIT_EP_FAR_REPLY, nullptr, held);
            ktime_limit_arm(c, limit, held);
            // No wake schedules this park; request a switch explicitly.
            sched::reschedule(nullptr, held);
            return PARKED;
        }

        // The receiver's half of a far call: `n` bytes out of the slot its record holds, with
        // interrupts open, and then the record settled under the lock. Every refusal answers
        // the record, whose reply releases the slot. 0 with the OUT half written at `out`,
        // -KOS_EFAULT for the receiver's own buffer or struct, or RECV_AGAIN where a
        // resynchronisation freed the record mid-landing: it answered the caller and gave the slot
        // to another.
        __attribute__((noinline)) int32_t far_call_land(Thread* c, uintptr_t buf, uintptr_t out,
                                                        int32_t n)
        {
            uint32_t const record = c->far_hold - 1u;
            int32_t copy = n;
            if (n >= 0)
            {
                copy = far_hold_copy(c, record, buf, static_cast<size_t>(n));
            }
            IrqLock lock;
            c->far_hold = 0u;
            if (n < 0)
            {
                amp::inbound_reply(record, nullptr, 0u);
                return n;
            }
            if (copy == -KOS_EPIPE or not amp::hold_live(record))
            {
                amp::inbound_reply(record, nullptr, 0u);
                return RECV_AGAIN;
            }
            bool const copied = copy == 0;
            amp::Inbound const* const in = amp::inbound_at(record);
            uint32_t badge = KCAP_BADGE_NONE;
            bool send = false;
            if (in != nullptr)
            {
                badge = in->badge;
                send = (in->tag.seq & amp::REPLY_SEND) != 0u;
            }
            // An address is disclosed only beside the bytes it answers for, and never for a send.
            kos_reply_t reply_to = KOS_REPLY_NONE;
            if (copied and in != nullptr and not send)
            {
                reply_to = amp::inbound_take(record, reply_who(c->call_id));
            }
            RecvOut what;
            recv_out_message(&what, reply_to, badge, static_cast<uint32_t>(n));
            if (not copied or not write_recv_out(user_space_of(c), out, what))
            {
                amp::inbound_fault(record);
                amp::count_deliver_fault();
                return -KOS_EFAULT;
            }
            if (reply_to == KOS_REPLY_NONE)
            {
                // A send landed whole is answered the count its receiver took.
                uint32_t taken = 0u;
                if (send)
                {
                    taken = static_cast<uint32_t>(n);
                }
                amp::inbound_reply(record, nullptr, taken);
            }
            return 0;
        }

        // The caller's half of a far reply: the bytes out of the slot it holds, with interrupts
        // open, then the slot released under the lock. Every return of the call reaches here, so
        // a result the reply did not write still gives the slot back.
        __attribute__((noinline)) void far_reply_land(Thread* c, uintptr_t buf)
        {
            uint32_t const hold = c->far_hold - 1u;
            intptr_t const n = c->wait_result;
            int32_t copy = 0;
            if (n >= 0)
            {
                copy = far_hold_copy(c, hold, buf, static_cast<size_t>(n));
            }
            IrqLock lock;
            c->far_hold = 0u;
            bool const live = amp::hold_live(hold);
            amp::hold_release(hold);
            if (n >= 0 and (copy == -KOS_EPIPE or not live))
            {
                c->wait_result = -KOS_EPIPE;
            }
            else if (n >= 0 and copy != 0)
            {
                amp::count_deliver_fault();
                c->wait_result = -KOS_EFAULT;
            }
        }
#endif
    }

    namespace
    {
        // A fresh endpoint, `refs` references held on it and `c`'s capability of `rights` among
        // them: its slot, or -KOS_EAGAIN (the task's budget), -KOS_ENOMEM (the pool) or
        // -KOS_EMFILE. Caller holds IrqLock.
        int endpoint_mint(Thread* c, uint8_t rights, uint8_t refs, uint32_t* out_cap)
        {
            *out_cap = KCAP_INVALID;
            Kernel& k = kernel();
            Endpoint* ep = nullptr;
            int const i = endpoint_slot_claim(c->task, &ep);
            if (i == SLOT_OVER_BUDGET)
            {
                return -KOS_EAGAIN;
            }
            // The bound, not the sign: an index this unit cannot bound reads as out of range below.
            if (k.endpoints.at(i) == nullptr)
            {
                return -KOS_ENOMEM;
            }
            if ((rights & CAP_WAIT) != 0)
            {
                ep->recv_holders = 1;
            }
            if ((rights & CAP_HANDOUT) != 0)
            {
                ep->handout_holders = 1;
            }
            k.endpoints.refs()[i] = refs;
            int const obj = k.endpoints.handle_for(i);
            int const rc = cap_install(c, obj, CapType::CAP_ENDPOINT, rights, out_cap);
            if (rc != 0)
            {
                k.endpoints.refs()[i] = 0;
                k.endpoints.free(obj);
                return rc;
            }
            return i;
        }
    }

    int endpoint_create(uint32_t* out_cap)
    {
        IrqLock lock;
        int const i = endpoint_mint(sched::current(), CAP_RIGHTS_ALL, 1, out_cap);
        if (i < 0)
        {
            return i;
        }
        return 0;
    }

    static_assert(KCAP_BADGE_NONE == KOS_BADGE_NONE, "the unbadged value is the ABI's");
    static_assert(sizeof(CapEntry::badge) == sizeof(RecvOut::badge),
                  "the entry stores the badge at the width the receive delivers it");

    int endpoint_badge(Thread* c, uint32_t src_cap, uint32_t badge, uint32_t* out_cap)
    {
        IrqLock lock;
        *out_cap = KCAP_INVALID;
        if (badge == KCAP_BADGE_NONE)
        {
            return -KOS_EINVAL;
        }
        int err = 0;
        if (cap_resolve_e(c, src_cap, CapType::CAP_ENDPOINT, CAP_SIGNAL | CAP_HANDOUT, &err)
            == nullptr)
        {
            return -err;
        }
        CapEntry const* const e = cap_lookup(c, src_cap);
        int const obj = e->obj;
        // No HANDOUT on the copy: a holder minting from its own badged copy could send as any
        // client of the server.
        uint8_t const rights = static_cast<uint8_t>(e->rights & (CAP_SIGNAL | CAP_TRANSFER));
        return cap_install_copy(c, obj, CapType::CAP_ENDPOINT, rights, badge, out_cap);
    }

#if KICKOS_AMP_NODE
    static_assert(amp::NODE_MAX + 1u <= 0xFFu,
                  "a node index plus one must fit Endpoint::far_node, whose 0 is the local "
                  "sentinel");
    static_assert(amp::PORT_MAX <= 0xFFu, "a port must fit Endpoint::far_port");
#endif

#if KICKOS_AMP_NODE
    // Caller holds IrqLock and must check privilege.
    int amp_endpoint_mint(Thread* c, uint32_t node, uint32_t port, uint8_t rights, uint32_t* out_cap)
    {
        *out_cap = KCAP_INVALID;
        // port_minted validates both arguments. PORT_REPLY is reserved for replies.
        if (not amp::port_minted(node, port) or node == amp::self() or port == amp::PORT_REPLY)
        {
            return -KOS_EINVAL;
        }
        // Never CAP_WAIT: receive and server binding on a far endpoint are refused.
        int const i = endpoint_mint(c, rights, 1, out_cap);
        if (i < 0)
        {
            return i;
        }
        Endpoint* const ep = kernel().endpoints.slot(i);
        ep->far_node = static_cast<uint8_t>(node + 1u);
        ep->far_port = static_cast<uint8_t>(port);
        return 0;
    }
#endif

    namespace
    {
        // The room for a reply that makes a rendezvous a send. A call's is at most KOS_EP_MSG_MAX.
        constexpr size_t NO_REPLY = SIZE_MAX;

        // message_move's answer where the receiver's own buffer or struct refused the message: no byte
        // count or -KOS_E* is this.
        constexpr int32_t RECEIVER_FAULT = INT32_MIN + 4;

        // The transfer of `s`'s message, in its ipc fields, into receiver `r`'s buffer and OUT half,
        // whichever of the two runs: the bytes taken, truncated as a datagram, with the reply address
        // of a call. -KOS_EFAULT where `s`'s buffer is the one refused, two that overlap included, and
        // the receiver has been told nothing; else RECEIVER_FAULT.
        __attribute__((always_inline)) inline int32_t message_move(Thread* s, bool call, Thread* r,
                                                                   UserOwner space, uintptr_t buf,
                                                                   size_t cap_len, uintptr_t out)
        {
            size_t const n = ipc_len_min(s->ipc.len, cap_len);
            CopyRefused const refused = ep_copy(space, buf, ipc_buf_space(s), s->ipc.buf, n);
            if (refused != CopyRefused::NONE)
            {
                if (refused == CopyRefused::DST)
                {
                    return RECEIVER_FAULT;
                }
                return -KOS_EFAULT;
            }
            kos_reply_t reply_to = KOS_REPLY_NONE;
            if (call)
            {
                reply_to = s->call_id;
            }
            RecvOut what;
            recv_out_message(&what, reply_to, s->ipc.badge, static_cast<uint32_t>(n));
            if (not write_recv_out(user_space_of(r), out, what))
            {
                return RECEIVER_FAULT;
            }
            return static_cast<int32_t>(n);
        }

        // What a wait that `limit` allows none of answers, else 0.
        // always_inline: on the path of every call, and -Os would make it a function.
        __attribute__((always_inline)) inline int32_t limit_refusal(WaitLimit const& limit)
        {
            if (limit.none())
            {
                return 0;
            }
            if (limit.poll())
            {
                return -KOS_EAGAIN;
            }
            if (ktime_limit_word_passed(limit.word, limit.kind))
            {
                return -KOS_ETIMEDOUT;
            }
            return 0;
        }

        // Whether the map loaded now admits every store a take into parked receiver `w` makes.
        bool receiver_stores_admitted(Thread const* w)
        {
            return kstore_admitted(w->ipc.buf, w->ipc.len)
                   and kstore_admitted(w->ipc.recv_out, sizeof(RecvOut));
        }

        // One attempt of a send or a call, under the lock: its answer, or PARKED with the park's
        // epoch in `*out_epoch`, and `*out_far_slot` set where the park waits for a slot of a lane
        // of a far call ring. `slot_woken` is an attempt such a park's wake readied.
        int32_t rendezvous_once(Thread* c, uint32_t cap, uintptr_t buf, size_t len, size_t recv_cap,
                                WaitLimit const& limit, [[maybe_unused]] bool slot_woken,
                                uint32_t* out_epoch, [[maybe_unused]] bool* out_far_slot)
        {
            bool const call = recv_cap != NO_REPLY;
            IrqLock lock;
            // Check cancellation before removing a receiver or creating reply state.
            // A nonreturning exit after those changes would strand the receiver.
            ParkToken const ask = park_cancel_pending(c);
            if (ask.cancelled())
            {
                sched::exit_current(KOS_EXIT_CANCELLED, sched::EXIT_RETURN, &lock);
            }
#if KICKOS_AMP_NODE
            FarSlotRelay relay(slot_woken, lock);
#endif
            int err = 0;
            Endpoint* e = static_cast<Endpoint*>(
                cap_resolve_e(c, cap, CapType::CAP_ENDPOINT, CAP_SIGNAL, &err));
            if (e == nullptr)
            {
                return -err;
            }
            uint32_t const badge = sender_badge(c, cap);
            // A far endpoint is told apart before its holders are checked: it has no local receiver.
            bool const far = endpoint_is_far(e);
#if KICKOS_AMP_NODE
            if (slot_woken and not far)
            {
                return NO_LONGER_FAR;
            }
            // Whatever the deadline, as for a dead endpoint below.
            if (far and (kernel().far_send.stopped & (1u << endpoint_far_node(e))) != 0u)
            {
                return -KOS_EPIPE;
            }
#endif
            if (not far and not endpoint_servable(e))
            {
                return -KOS_ECONNREFUSED;
            }
            // A dying receiver takes nothing. The sender waits for the next receiver, or for the
            // refusal of an endpoint that death leaves dead for good.
            Thread* w = wq_peek_highest(e->recv_waiters);
            if (not endpoint_takes_to(e, w))
            {
                w = nullptr;
            }
            // Only a send to a waiting receiver never parks: a call waits for its reply, and a far
            // send for the serving node's answer.
            if (call or w == nullptr)
            {
                int32_t const refusal = limit_refusal(limit);
                if (refusal != 0)
                {
                    return refusal;
                }
            }
#if KICKOS_AMP_NODE
            if (far)
            {
                return far_rendezvous(c, e, buf, len, recv_cap, not call, badge, limit, ask,
                                      out_epoch, out_far_slot, &relay, lock);
            }
#endif
            if (call)
            {
                c->call_id += REPLY_CALL_STEP;
            }
            c->ipc.buf = buf;
            c->ipc.len = len;
            c->ipc.badge = badge;
            Thread* woken = nullptr;
            int32_t n = 0;
            if (w != nullptr)
            {
                n = message_move(c, call, w, ipc_buf_space(w), w->ipc.buf, w->ipc.len,
                                 w->ipc.recv_out);
                if (n == -KOS_EFAULT)
                {
                    return n; // The receiver is still parked.
                }
                if (n < 0 and receiver_stores_admitted(w))
                {
                    (void)wq_pop_highest(e->recv_waiters); // IrqLock keeps w at the head.
                    w->wait_result = -KOS_EFAULT;
                    sched::wake(w, lock);
                    return -KOS_EFAULT;
                }
                if (n < 0)
                {
                    int32_t const refusal = limit_refusal(limit);
                    if (refusal != 0)
                    {
                        return refusal;
                    }
                    // `c`'s map refuses a store w's own takes: `c` queues, and the receivers receive
                    // again. All of them: one left parked beside `c` would never hear of it where w
                    // leaves without taking. `c` lends to w, the first to run.
                    Thread* const before = e->server;
                    endpoint_server_set(e, w);
                    if (before != nullptr and before != w)
                    {
                        pi_settle(before, lock);
                    }
                    for (Thread* r = wq_pop_highest(e->recv_waiters); r != nullptr;
                         r = wq_pop_highest(e->recv_waiters))
                    {
                        r->wait_result = RECV_AGAIN;
                        if (sched::wake_no_resched(r, lock))
                        {
                            sched::keep_top(r, &woken, lock);
                        }
                    }
                    w = nullptr;
                }
            }
            if (w != nullptr)
            {
                (void)wq_pop_highest(e->recv_waiters); // IrqLock keeps w at the head.
                w->wait_result = 0;
                // A send that moved no byte consumed the receiver as well: a writer offering the rest
                // again then parks until the receiver receives again, rather than spinning on it.
                if (not call)
                {
                    sched::wake(w, lock);
                    return n; // did not block: no resume barrier
                }
                // The request was fully copied above, so the reply may overwrite buf.
                reply_wait_seat(c, buf, recv_cap);
                // Donate to the server before waking it.
                if (c->prio > w->prio)
                {
                    sched::set_prio(w, c->prio, lock);
                }
                *out_epoch = park_queueless(ask)(c, WAIT_EP_REPLY, w, lock);
                reply_donor_park(w, c); // Off the ready queue; link can be reused.
                if (sched::wake_no_resched(w, lock))
                {
                    woken = w;
                }
            }
            else
            {
                c->sent_to_stdout = static_cast<uint8_t>(cap == KOS_CAP_STDOUT);
                // One wait kind for a sender and a caller, whose transfer the receive completes:
                // call_state separates the two.
                c->call_state = CALL_NONE;
                if (call)
                {
                    c->call_rx_cap = static_cast<uint16_t>(recv_cap);
                    c->call_state = CALL_SEND_WAIT;
                }
                // On send_waiters before the donation, whose recomputes count it there.
                *out_epoch = wq_park(ask)(e->send_waiters, WAIT_EP_SEND, e, lock);
                if (call and e->server != nullptr and c->prio > e->server->prio)
                {
                    pi_raise(e->server, c->prio, lock);
                }
            }
            // Before the switch. A call keeps this deadline as it moves from send_waiters to
            // reply_waiters.
            ktime_limit_arm(c, limit, lock);
            sched::reschedule(woken, lock);
            return PARKED;
        }

        // A call, or a send where `recv_cap` is NO_REPLY, its buffer checked: the bytes replied or
        // sent, or -KOS_E*.
        [[gnu::hot]]
        int32_t rendezvous(uint32_t cap, uintptr_t buf, size_t len, size_t recv_cap,
                           uint64_t deadline)
        {
            WaitLimit const limit(deadline);
            Thread* const c = sched::current();
            bool slot_woken = false;
            while (true)
            {
                uint32_t epoch = 0;
                bool far_slot = false;
                int32_t const rc = rendezvous_once(c, cap, buf, len, recv_cap, limit, slot_woken,
                                                   &epoch, &far_slot);
#if KICKOS_AMP_NODE
                if (rc == NO_LONGER_FAR)
                {
                    slot_woken = false;
                    continue;
                }
#endif
                if (rc != PARKED)
                {
                    return rc;
                }
                wq_confirm_resume(c, epoch);
                // A far slot wait the slot's wake ended reads 0 and publishes again.
                if (not far_slot or c->wait_result != 0)
                {
                    break;
                }
                slot_woken = true;
            }
            c->call_state = CALL_NONE;
#if KICKOS_AMP_NODE
            if (c->far_hold != 0u and recv_cap != NO_REPLY)
            {
                far_reply_land(c, buf);
            }
            else if (c->far_hold != 0u)
            {
                // A far send's answer carries no bytes: its slot goes back uncopied.
                IrqLock lock;
                amp::hold_release(c->far_hold - 1u);
                c->far_hold = 0u;
            }
#endif
            return static_cast<int32_t>(c->wait_result);
        }
    }

    // Return bytes sent or -KOS_E*. An endpoint dead for good refuses it -KOS_ECONNREFUSED at
    // once, whatever the deadline; any other waits for a receiver. The deadline bounds only the
    // parked wait, and a passed one never parks: KOS_POLL is refused -KOS_EAGAIN and any other
    // -KOS_ETIMEDOUT. A far send is a rendezvous too: it parks until a receiver on the serving
    // node takes it, after a slot of its port's lane of the peer's call ring where that lane is
    // full, so KOS_POLL always answers it -KOS_EAGAIN. Endpoint death, timeout and cancellation
    // send no data.
    [[gnu::hot]]
    int32_t endpoint_send(uint32_t cap, uintptr_t buf, size_t len, uint64_t deadline)
    {
        if (len > KOS_EP_MSG_MAX)
        {
            return -KOS_EINVAL;
        }
        if (not user_readable_ok(buf, len))
        {
            return -KOS_EFAULT; // Validate in caller context.
        }
        return rendezvous(cap, buf, len, NO_REPLY, deadline);
    }

    namespace
    {
        // endpoint_take's answer where no work waits: no byte count or -KOS_E* is this.
        constexpr int32_t TAKE_NONE = INT32_MIN + 1;

        // Answer `s`, a sender or caller popped off c's endpoint, with `answer`, and drop the
        // donation a caller gave `c`. call_state is cleared before the wake.
        void caller_refuse(Thread* c, Thread* s, int32_t answer, DeferredWake* dw)
        {
            s->call_state = CALL_NONE;
            s->wait_result = answer;
            uint8_t const np = thread_effective_prio(c);
            if (np != c->prio)
            {
                sched::set_prio(c, np, dw->held());
            }
            dw->wake(s);
        }

        // Whether a receiver of `e` is to take a held record. None while the driver is about to end:
        // it would end with the record unwritten, which the reclaim then writes.
        [[gnu::hot]]
        bool held_waits(Endpoint const* e)
        {
            return e->console == EP_CONSOLE_SERVED and console_held_ready() != 0 and not task_console_ending();
        }

        // The front of the held records, as much as `cap` takes, into a receiver's buffer and OUT
        // half, badged as a stdout seat's send: 0, or -KOS_EFAULT. Taken on a refused copy too, or
        // every receive into that buffer refuses it again; kept where the map loaded is not the
        // receiver's (`foreign`) and refuses the store, for the receiver's own next receive. The
        // caller has checked something is held.
        int32_t held_copy(UserOwner buf_space, UserOwner out_space, uintptr_t buf, size_t cap,
                          uintptr_t out, bool foreign)
        {
            uint32_t n = console_held_ready();
            if (cap < n)
            {
                n = static_cast<uint32_t>(cap);
            }
            if (foreign
                and (not kstore_admitted(buf, n) or not kstore_admitted(out, sizeof(RecvOut))))
            {
                return -KOS_EFAULT;
            }
            int32_t result = 0;
            RecvOut what;
            recv_out_message(&what, KOS_REPLY_NONE, KOS_RIGHT_WRITE, n);
            if (not kaccess_to_user(buf_space, buf, console_held_data(), n)
                or not write_recv_out(out_space, out, what))
            {
                result = -KOS_EFAULT;
            }
            console_held_take(n);
            return result;
        }

        // What receiver `r`, its buffer `buf` of `cap_len` in `space`, takes of the work waiting on
        // `e`, in this order: a held kernel record of the served console, a parked sender or caller,
        // a far send or call held for `e`. 0 with the message told at `out`, the length of a far one
        // for `r` to land (Thread::far_hold), -KOS_EFAULT for `r`'s own buffer or struct, TAKE_NONE
        // where no work waits, or RECV_AGAIN past a sender told that its own buffer is refused.
        // `foreign` where `r` is not the thread whose map is loaded. The one take of a
        // receive and of the pairing at a console's serve.
        // noinline: inlined into the receive, its locals would widen every syscall chain's frame.
        [[gnu::hot]]
        __attribute__((noinline)) int32_t endpoint_take(Endpoint* e, Thread* r, UserOwner space,
                                                        uintptr_t buf, size_t cap_len,
                                                        uintptr_t out, bool foreign,
                                                        DeferredWake* dw)
        {
            // Back for more, so the driver has written what it was handed before.
            if (e->console == EP_CONSOLE_SERVED and not foreign)
            {
                console_held_written();
            }
            if (cap_len != 0 and held_waits(e))
            {
                return held_copy(space, user_space_of(r), buf, cap_len, out, foreign);
            }
            Thread* const s = wq_pop_highest(e->send_waiters);
            if (s != nullptr)
            {
                bool const call = s->call_state == CALL_SEND_WAIT;
                int32_t const n = message_move(s, call, r, space, buf, cap_len, out);
                if (n < 0)
                {
                    caller_refuse(r, s, -KOS_EFAULT, dw);
                    if (n == RECEIVER_FAULT)
                    {
                        return -KOS_EFAULT;
                    }
                    return RECV_AGAIN;
                }
                if (not call)
                {
                    s->wait_result = n;
                    dw->wake(s);
                    return 0;
                }
                reply_wait_seat(s, s->ipc.buf, s->call_rx_cap);
                reply_donor_park(r, s);
                if (s->prio > r->prio)
                {
                    sched::set_prio(r, s->prio, dw->held());
                }
                return 0;
            }
#if KICKOS_AMP_NODE
            {
                int32_t const far = far_held_take(r, e, cap_len);
                if (far >= 0)
                {
                    return far;
                }
            }
#endif
            return TAKE_NONE;
        }
    }

    namespace
    {
        // The receiver parked on `e` that goes first among those that may take: the highest
        // priority, the earliest park among equals. nullptr where none may. `held` passes over a
        // receiver of no room, which takes no held record.
        Thread* receiver_first(Endpoint* e, bool held)
        {
            Thread* first = nullptr;
            for (ListNode* n = e->recv_waiters.head; n != nullptr; n = n->next)
            {
                Thread* const t = thread_of(n);
                if (endpoint_takes_to(e, t) and not (held and t->ipc.len == 0)
                    and (first == nullptr or t->prio > first->prio))
                {
                    first = t;
                }
            }
            return first;
        }

        // Whether a take on `e` may find work. May answer true for a far-held record already
        // answered.
        bool endpoint_work_waits(Endpoint const* e)
        {
            if (not e->send_waiters.empty()
                or held_waits(e))
            {
                return true;
            }
#if KICKOS_AMP_NODE
            if (g_far_held_count[amp::self()] != 0u
                and far_held_oldest(kernel().endpoints.index_of(e)) != nullptr)
            {
                return true;
            }
#endif
            return false;
        }

        // Exactly w: a take may have changed its priority, so no rescan names it.
        void receiver_answer(Endpoint* e, Thread* w, int32_t result, DeferredWake* dw)
        {
            e->recv_waiters.unlink(&w->link);
            w->clear_wait_edge();
            w->wait_result = result;
            dw->wake(w);
        }
    }

    Thread* endpoint_pair_waiting(Endpoint* e, Held held)
    {
        DeferredWake dw(held);
        while (true)
        {
            // With no sender parked, the work is a held record.
            Thread* const w = receiver_first(e, e->send_waiters.empty());
            if (w == nullptr or not endpoint_work_waits(e))
            {
                return dw.take();
            }
            // A store the loaded map refuses would answer both ends -KOS_EFAULT for a buffer the
            // receiver's own map admits. A lower receiver may take the work before it runs.
            if (not receiver_stores_admitted(w))
            {
                receiver_answer(e, w, RECV_AGAIN, &dw);
                continue;
            }
            int32_t const took = endpoint_take(e, w, ipc_buf_space(w), w->ipc.buf, w->ipc.len,
                                               w->ipc.recv_out, true, &dw);
            // A caller w took or refused donated to the endpoint's server as it parked.
            if (e->server != nullptr and e->server != w)
            {
                pi_settle(e->server, held);
            }
            if (took == TAKE_NONE)
            {
                return dw.take();
            }
            // Past a refused sender too: w meets the rest in its own receive, so this hold of the lock
            // refuses no more senders than it finds receivers.
            receiver_answer(e, w, took, &dw);
        }
    }

    void cap_console_deliver(Held held)
    {
        Endpoint* const e = cap_console_endpoint();
        if (e == nullptr or not held_waits(e))
        {
            return;
        }
        DeferredWake dw(held);
        while (true)
        {
            Thread* const w = receiver_first(e, true);
            if (w == nullptr)
            {
                return;
            }
            if (not receiver_stores_admitted(w))
            {
                receiver_answer(e, w, RECV_AGAIN, &dw);
                continue;
            }
            receiver_answer(e, w,
                            held_copy(ipc_buf_space(w), user_space_of(w), w->ipc.buf, w->ipc.len,
                                      w->ipc.recv_out, true),
                            &dw);
            return;
        }
    }

    // Receive with IrqLock held. Add wakes to dw; parking takes its pending wake.
    // Returns endpoint_take's answer for a sender that waited, RECV_NOTIFIED or -KOS_E*. On park, sets
    // parked and epoch; the caller must run wq_confirm_resume before reading wait_result.
    [[gnu::hot]]
    int32_t endpoint_recv_locked(ParkToken const& ask, Thread* c, uint32_t cap, uintptr_t buf,
                                 size_t cap_len, uintptr_t out, uint32_t accept,
                                 WaitLimit const& limit, DeferredWake* dw, bool* parked,
                                 uint32_t* epoch)
    {
        *parked = false;
        int err = 0;
        Endpoint* e = static_cast<Endpoint*>(
            cap_resolve_e(c, cap, CapType::CAP_ENDPOINT, CAP_WAIT, &err));
        if (e == nullptr)
        {
            return -err;
        }
        // Whoever watches for this task's readiness is told the first time a member waits on its
        // ready endpoint, through the deferred wake: switching to it here would leave wq_block
        // parking the watcher instead of this receiver.
        if (c->task != nullptr and c->task->watch_ep != 0
            and (c->task->marks & KOS_TASK_READY) == 0)
        {
            Thread* const watcher = task_note_receive(c->task, cap_lookup(c, cap)->obj, dw->held());
            if (watcher != nullptr)
            {
                dw->offer(watcher);
            }
            // The bit it raised may be one this receive accepts, and nothing raises it again.
            if (accept != 0u)
            {
                int const raised = notify_window_again(c, accept);
                if (raised != 0)
                {
                    return raised;
                }
            }
        }
        Thread* const before = e->server;
        endpoint_server_set(e, c);
        // Defer rescheduling: changing current() here would make wq_block park the
        // woken caller instead of this receiver.
        int32_t const took = endpoint_take(e, c, user_space_of(c), buf, cap_len, out, false,
                                           dw);
        // The callers still queued lend to `c` from here on, and no more to the server before.
        if (before != c)
        {
            if (before != nullptr)
            {
                pi_settle(before, dw->held());
            }
            pi_settle(c, dw->held());
        }
        if (took != TAKE_NONE)
        {
            return took;
        }
        int32_t const refusal = limit_refusal(limit);
        if (refusal != 0)
        {
            return refusal;
        }
        c->ipc.buf = buf;
        c->ipc.len = cap_len;
        c->ipc.recv_out = out;
        ktime_limit_arm(c, limit, dw->held());
        *epoch = wq_park(ask)(e->recv_waiters, WAIT_EP_RECV, e, dw->held());
        // Before the switch, which on an inline swap returns only at the wake.
        if (accept != 0u)
        {
            notify_window_park(c, accept, dw->held());
        }
        // Transfer the pending wake to the park's reschedule, including peer notification.
        sched::reschedule(dw->take(), dw->held());
        *parked = true;
        return 0;
    }

    // Send a request and receive its reply in one buffer. Returns reply bytes
    // or -KOS_E*: EINVAL for length, EFAULT for buffers, EBADF/EACCES for capability
    // access, EPIPE for endpoint/server death, ECONNREFUSED for an endpoint dead for good, EAGAIN,
    // ETIMEDOUT, or ECANCELED. One deadline
    // covers both send and reply waits, and a passed one takes nothing: KOS_POLL answers EAGAIN
    // and any other ETIMEDOUT before a receiver is taken or a far ring is read, the reply being a
    // park. A far call whose port's lane of the peer ring is full parks until a slot of it frees,
    // publishing nothing and spending no call id before then.
    [[gnu::hot]]
    int32_t endpoint_call(uint32_t cap, uintptr_t buf, size_t send_len, size_t recv_cap,
                          uint64_t deadline)
    {
        if (send_len > KOS_EP_MSG_MAX)
        {
            return -KOS_EINVAL;
        }
        recv_cap = ipc_len_min(recv_cap, KOS_EP_MSG_MAX);
        // The one buffer is read (request) then written (reply): validate both here,
        // in caller context, once.
        if (not user_readable_and_writable_ok(buf, send_len, recv_cap))
        {
            return -KOS_EFAULT;
        }
        return rendezvous(cap, buf, send_len, recv_cap, deadline);
    }

    namespace
    {
        // The caller `reply_to` names while it waits in that very call for a reply from a thread
        // of `c`'s task, else nullptr. The address is the server's own number, so nothing in it is
        // trusted.
        [[gnu::hot]]
        Thread* reply_caller(Thread const* c, kos_reply_t reply_to)
        {
            // The low byte 0 names no slot and wraps out of range.
            uint32_t const index = reply_who(reply_to) - 1u;
            ThreadPool const& tp = kernel().threads;
            if (index >= static_cast<uint32_t>(tp.next))
            {
                return nullptr;
            }
            Thread* const t = &tp.slots()[index];
            if (t->call_id != reply_to)
            {
                return nullptr;
            }
            Thread const* const server = t->wait_server();
            if (server != c and (server == nullptr or server->task != c->task))
            {
                return nullptr;
            }
            return t;
        }
    }

    // Reply with IrqLock held, adding wakes to dw. Returns 0, -KOS_EFAULT for the server's own
    // buffer, or -KOS_ESRCH where `reply_to` names no call waiting on `c`'s task, whose refusal
    // touches nothing. The caller is answered -KOS_EFAULT whichever buffer is refused. A server
    // buffer the boundary check refused (`readable` false) is copied from nowhere.
    [[gnu::hot]]
    int endpoint_reply_locked(Thread* c, kos_reply_t reply_to, uintptr_t buf, size_t len,
                              bool readable, DeferredWake* dw)
    {
#if KICKOS_AMP_NODE
        // The wire carries bytes and length, not errno; protocols must distinguish
        // empty replies from service failure in their payload.
        if (reply_who(reply_to) == REPLY_FAR)
        {
            uint8_t taker = 0;
            uint32_t const record = amp::inbound_of(reply_to, &taker);
            if (record == amp::FAR_RECORD_NONE
                or kernel().threads.slots()[taker - 1u].task != c->task)
            {
                return -KOS_ESRCH;
            }
            uint8_t stage[KOS_EP_MSG_MAX];
            if (not readable or not kaccess_from_user(stage, user_space_of(c), buf, len))
            {
                amp::inbound_fault(record);
                return -KOS_EFAULT;
            }
            amp::inbound_reply(record, stage, static_cast<uint32_t>(len));
            return 0;
        }
#endif
        Thread* const caller = reply_caller(c, reply_to);
        if (caller == nullptr)
        {
            return -KOS_ESRCH;
        }
        Thread* const server = caller->wait_server();
        reply_donor_unpark(caller);
        size_t const n = ipc_len_min(len, caller->call_rx_cap);
        CopyRefused refused = CopyRefused::SRC;
        if (readable)
        {
            refused = ep_copy(ipc_buf_space(caller), caller->ipc.buf, user_space_of(c), buf, n);
        }
        // The caller is off the server's list; wake it on error too.
        caller->wait_result = static_cast<intptr_t>(n);
        if (refused != CopyRefused::NONE)
        {
            caller->wait_result = -KOS_EFAULT;
        }
        caller->call_state = CALL_NONE;
        if (server == c)
        {
            sched::set_prio(c, thread_effective_prio(c), dw->held());
        }
        else
        {
            pi_settle(server, dw->held());
        }
        // Defer rescheduling so a fused receive can park first.
        dw->wake(caller);
        if (refused == CopyRefused::SRC)
        {
            return -KOS_EFAULT;
        }
        return 0;
    }

    namespace
    {
        int reply_alone(kos_reply_t reply_to, uintptr_t buf, size_t len, bool readable)
        {
            Thread* c = sched::current();
            IrqLock lock;
            int rc;
            {
                DeferredWake dw(lock);
                rc = endpoint_reply_locked(c, reply_to, buf, len, readable, &dw);
            }
            return rc;
        }
    }

    int endpoint_reply(kos_reply_t reply_to, uintptr_t buf, size_t len)
    {
        if (len > KOS_EP_MSG_MAX)
        {
            return -KOS_EINVAL;
        }
        return reply_alone(reply_to, buf, len, user_readable_ok(buf, len));
    }

    namespace
    {
        // A receive that ends with no message: `why` told with an empty OUT half, or -KOS_EFAULT where
        // that cannot be written.
        __attribute__((noinline)) int32_t receive_refused(Thread* c, uintptr_t out, int32_t why)
        {
            RecvOut const nothing{};
            if (not write_recv_out(user_space_of(c), out, nothing))
            {
                return -KOS_EFAULT;
            }
            return why;
        }

        // The end of a receive that accepts the bits `mask` on its window: `rc` is 0 for a message,
        // its OUT half written without bits, RECV_NOTIFIED, or -KOS_E*. A timeout yields to a bit
        // raised since; any other error takes no bit. Caller holds IrqLock.
        [[gnu::hot]]
        int32_t receive_leave(Thread* c, uintptr_t out, uint32_t mask, uint32_t handed, int32_t rc,
                              Held held)
        {
            uint32_t bits = 0u;
            if (rc == 0 or rc == RECV_NOTIFIED or rc == -KOS_ETIMEDOUT)
            {
                bits = notify_window_bits(c, handed, mask);
            }
            bool told = true;
            if (rc != 0)
            {
                RecvOut const what{KOS_REPLY_NONE, KOS_BADGE_NONE, bits, 0u, 0u};
                told = write_recv_out(user_space_of(c), out, what);
                if (not told)
                {
                    rc = -KOS_EFAULT;
                }
                else if (bits != 0u)
                {
                    rc = 0;
                }
            }
            else if (bits != 0u)
            {
                told = kaccess_to_user(user_space_of(c), out + offsetof(RecvOut, bits), &bits,
                                       sizeof(bits));
            }
            notify_window_leave(c, handed, bits, told, held);
            return rc;
        }

        // Whether the message `c` took is still in a slot of the shared window, for it to land with
        // interrupts open.
        inline bool landing_owed(Thread const* c)
        {
#if KICKOS_AMP_NODE
            return c->far_hold != 0u;
#else
            (void)c;
            return false;
#endif
        }
    }

    // Reply and receive using one syscall, lock, and shared buffer. The reply
    // is copied before the receive can overwrite it. lens packs two 9-bit lengths.
    // Defer wakes until receiving finishes or parks, so a resumed client can
    // find the server waiting for its next request.
    // Every -KOS_EFAULT is this server's own buffer or struct: a client that has gone, or whose own
    // buffer is refused, is answered there and the receive goes on.
    [[gnu::hot]]
    int32_t endpoint_reply_recv(kos_reply_t reply_to, uintptr_t buf, uintptr_t lens,
                                uintptr_t recv)
    {
        size_t const reply_len = kos_call_lens_send(lens);
        size_t const recv_cap = kos_call_lens_recv(lens);
        // Misalignment is refused before a privileged access.
        if ((recv & (alignof(uint32_t) - 1)) != 0 or reply_len > KOS_EP_MSG_MAX
            or recv_cap > KOS_EP_MSG_MAX)
        {
            return -KOS_EINVAL;
        }
        Thread* c = sched::current();
        if (not user_readable_and_writable_ok(recv, sizeof(struct kos_recv),
                                              sizeof(struct kos_recv)))
        {
            return -KOS_EFAULT;
        }
        // The one read of the user's struct: another thread may write it while this one waits.
        RecvIn in;
        if (not kaccess_from_user(&in, user_space_of(c), recv, sizeof(in)))
        {
            return -KOS_EFAULT;
        }
        if (in.rsv0 != 0u)
        {
            return -KOS_EINVAL;
        }
        uintptr_t const out = recv + RECV_OUT_AT;
        uint32_t const admit = in.event.bits;
        if (not user_readable_and_writable_ok(buf, reply_len, recv_cap))
        {
            // The reply half still answers its caller.
            if (reply_to != KOS_REPLY_NONE)
            {
                (void)reply_alone(reply_to, buf, reply_len, false);
            }
            return receive_refused(c, out, -KOS_EFAULT);
        }
        uint32_t epoch = 0;
        bool parked = false;
        int32_t rc = 0;
        {
            IrqLock lock;
            ParkToken const ask = park_cancel_pending(c);
            if (ask.cancelled())
            {
                sched::exit_current(KOS_EXIT_CANCELLED, sched::EXIT_RETURN, &lock);
            }
            // Before the reply, so a refused wait leaves nothing half done.
            Notification* named = nullptr;
            if (admit != 0u)
            {
                int nerr = 0;
                named = notify_named(c, in.event.notification, &nerr);
                if (named == nullptr)
                {
                    return receive_refused(c, out, -nerr);
                }
            }
            // Complete the wake while IrqLock is held.
            DeferredWake dw(lock);
            if (reply_to != KOS_REPLY_NONE
                and endpoint_reply_locked(c, reply_to, buf, reply_len, true, &dw) == -KOS_EFAULT)
            {
                return receive_refused(c, out, -KOS_EFAULT);
            }
            if (admit != 0u and notify_window_open(c, named, admit, lock))
            {
                // Return the notification now; a queued message can be received next time.
                rc = RECV_NOTIFIED;
            }
            else
            {
                rc = endpoint_recv_locked(ask, c, in.ep, buf, recv_cap, out, admit,
                                          WaitLimit(kos_limit_word(in.until.ns)), &dw, &parked,
                                          &epoch);
            }
            if (admit != 0u and not parked and rc != RECV_AGAIN and not landing_owed(c))
            {
                return receive_leave(c, out, admit, 0u, rc, lock);
            }
        }
        while (true)
        {
            uint32_t handed = 0;
            if (parked)
            {
                wq_confirm_resume(c, epoch);
                parked = false;
                rc = static_cast<int32_t>(c->wait_result);
                handed = c->notify_bits;
            }
#if KICKOS_AMP_NODE
            if (landing_owed(c))
            {
                rc = far_call_land(c, buf, out, rc);
            }
#endif
            if (admit == 0u and rc != RECV_AGAIN)
            {
                if (rc != 0)
                {
                    return receive_refused(c, out, rc);
                }
                return 0;
            }
            // After the resume barrier: a deferred switch may not have run when
            // the park returns, and the barrier needs interrupts enabled.
            IrqLock lock;
            if (rc != RECV_AGAIN)
            {
                return receive_leave(c, out, admit, handed, rc, lock);
            }
            ParkToken const ask = park_cancel_pending(c);
            if (ask.cancelled())
            {
                sched::exit_current(KOS_EXIT_CANCELLED, sched::EXIT_RETURN, &lock);
            }
            DeferredWake dw(lock);
            WaitLimit const limit(kos_limit_word(in.until.ns));
            rc = 0;
            if (admit != 0u)
            {
                rc = notify_window_again(c, admit);
            }
            // Ahead of the take, which looks at the limit only where nothing waits: clients refused one
            // after the other would hold this receive past its deadline.
            if (rc == 0)
            {
                rc = limit_refusal(limit);
            }
            if (rc == 0)
            {
                rc = endpoint_recv_locked(ask, c, in.ep, buf, recv_cap, out, admit, limit, &dw,
                                          &parked, &epoch);
            }
            if (admit != 0u and not parked and rc != RECV_AGAIN and not landing_owed(c))
            {
                return receive_leave(c, out, admit, 0u, rc, lock);
            }
        }
    }

#if KICKOS_AMP_NODE
    // Called from the doorbell handler with local interrupts masked.
    bool endpoint_far_reply_deliver(uint32_t from, amp::ReplyTag const& tag, uint32_t hold,
                                    uint32_t len, uint32_t word, Held held)
    {
        // The low byte 0 names no slot and wraps out of range. A node that runs no kernel has an
        // empty pool and refuses every tag here.
        uint32_t const index = reply_who(tag.thread) - 1u;
        ThreadPool const& tp = kernel().threads;
        if (index >= static_cast<uint32_t>(tp.next))
        {
            return false;
        }
        Thread* const caller = &tp.slots()[index];
        amp::ReplyTag const own = amp::reply_tag(caller->call_id);
        if (caller->wait_kind != WAIT_EP_FAR_REPLY or caller->ipc.far_node != from
            or own.thread != tag.thread or own.seq != (tag.seq & ~amp::REPLY_SEND))
        {
            return false;
        }
        intptr_t result = static_cast<intptr_t>(ipc_len_min(len, caller->call_rx_cap));
        if (word == amp::REPLY_REFUSED)
        {
            result = -KOS_ECONNREFUSED;
        }
        else if (word == amp::REPLY_FAULTED)
        {
            result = -KOS_EFAULT;
        }
        caller->far_hold = hold + 1u;
        caller->wait_result = result;
        caller->call_state = CALL_NONE;
        caller->clear_wait_edge();
        sched::wake(caller, held);
        return true;
    }

    void endpoint_far_send_wake(Held held)
    {
        far_slot_wake(0u, held);
    }

    void endpoint_far_send_relay(Held held)
    {
        far_slot_wake(1u, held);
    }

    namespace
    {
        // Node `node`'s bit, 0 where it had ended before.
        uint32_t far_node_ends(uint32_t node, Held)
        {
            FarSendWaits& w = kernel().far_send;
            uint32_t const bit = (1u << node) & ~w.stopped;
            w.stop_owed = w.stop_owed | bit;
            w.stopped = w.stopped | bit;
            return bit;
        }
    }

    extern "C" void kickos_amp_node_stopped(uint32_t node)
    {
        IrqLock lock;
        FarSendWaits& w = kernel().far_send;
        w.stop_unsaid = w.stop_unsaid | far_node_ends(node, lock);
    }

    void endpoint_far_node_absent(uint32_t node)
    {
        IrqLock lock;
        (void)far_node_ends(node, lock);
    }

#if KICKOS_AMP_OWN_IMAGE
    extern "C" void kickos_amp_node_absent(uint32_t node)
    {
        endpoint_far_node_absent(node);
        amp::absent_tell(node);
        kprintf("KickOS: node %u has no image, its core stays off\n", static_cast<unsigned>(node));
    }
#endif

    bool endpoint_far_node_stopped(uint32_t node)
    {
        return (kernel().far_send.stopped & (1u << node)) != 0u;
    }

    void endpoint_far_stopped_abort(Held held)
    {
        Kernel& k = kernel();
        uint32_t const owed = k.far_send.stop_owed;
        if (owed == 0u)
        {
            return;
        }
        k.far_send.stop_owed = 0u;
        for (int s = 0; s < k.threads.next; s++)
        {
            Thread* const t = &k.threads.slots()[s];
            if ((t->wait_kind == WAIT_EP_FAR_REPLY or t->wait_kind == WAIT_EP_FAR_SEND)
                and (owed & (1u << t->ipc.far_node)) != 0u)
            {
                thread_abort_park(t, -KOS_EPIPE, held);
            }
        }
        // Their calls too, whose answer nobody is left to take.
        for (FarHeld& h : g_far_held[amp::self()])
        {
            if (h.ep1 == 0u)
            {
                continue;
            }
            amp::Inbound const* const in = amp::inbound_at(h.record);
            if (in != nullptr and (owed & (1u << in->from)) != 0u
                and (in->tag.seq & amp::REPLY_SEND) == 0u)
            {
                far_held_clear(h);
                amp::inbound_withdraw(h.record);
            }
        }
        notify_nodes_stopped(owed, held);
    }

    void endpoint_far_stopped_say(void)
    {
        FarSendWaits& w = kernel().far_send;
        for (uint32_t node = 0; w.stop_unsaid != 0u and node < amp::NODE_MAX; node++)
        {
            uint32_t const bit = 1u << node;
            bool again = false;
            {
                IrqLock lock;
                if ((w.stop_unsaid & bit) == 0u)
                {
                    continue;
                }
                w.stop_unsaid = w.stop_unsaid & ~bit;
                again = (w.stop_refused & bit) != 0u;
            }
            char line[diag::kNodeStoppedMax];
            size_t const n = diag::node_stopped_line(line, node);
            if (kconsole_isr_record(line, n, again) != 0)
            {
                continue;
            }
            IrqLock lock;
            w.stop_unsaid = w.stop_unsaid | bit;
            w.stop_refused = w.stop_refused | bit;
            (void)console_tx_room_want(console_tx_line_needed(line, n, KICKOS_CONSOLE_CRLF));
        }
    }

    void endpoint_far_send_seat(Thread* t, uint32_t node, uint32_t lane, uint32_t tail)
    {
        FarSendWaits& w = kernel().far_send;
        t->ipc.far_node = node;
        t->ipc.far_lane = lane;
        t->ipc.far_ticket = w.ticket;
        w.ticket = w.ticket + 1u;
        w.waiting[node][lane] = static_cast<uint16_t>(w.waiting[node][lane] + 1u);
        w.seen[node][lane] = tail;
    }

    void endpoint_far_send_leave(Thread const* t)
    {
        uint16_t& waiting = kernel().far_send.waiting[t->ipc.far_node][t->ipc.far_lane];
        KICKOS_ASSERT(waiting != 0u);
        waiting = static_cast<uint16_t>(waiting - 1u);
    }

    void endpoint_far_call_withdraw(Thread const* t)
    {
        amp::call_withdraw(static_cast<uint32_t>(t->ipc.far_node), t->ipc.far_lane,
                           static_cast<uint32_t>(t->ipc.far_at));
    }

    uint32_t endpoint_far_send_waiting(uint32_t node, uint32_t lane)
    {
        return kernel().far_send.waiting[node][lane];
    }

    // Runs in the doorbell handler with local interrupts masked; takes no lock and copies
    // nothing. False pops no receiver, and dispatch_call holds or refuses the call.
    bool endpoint_far_call_deliver(uint32_t from, uint32_t port, amp::ReplyTag const& tag,
                                   uint32_t badge, uint32_t len, uint32_t slot, Held held)
    {
        uint16_t const bound = amp::port_endpoint(port);
        // The binding holds the endpoint slot alive, so lookup uses its index.
        Endpoint* const e = kernel().endpoints.at(static_cast<int>(bound));
        if (e == nullptr)
        {
            return false;
        }
        Thread* const w = wq_peek_highest(e->recv_waiters);
        if (not endpoint_takes_to(e, w))
        {
            return false;
        }
        // BEFORE THE POP: a receiver once popped is completed, and it can only land a call its
        // record holds, the landing reading the payload out of that slot.
        uint32_t const record = amp::inbound_seat(from, slot, tag, badge);
        if (record == amp::FAR_RECORD_NONE)
        {
            return false;
        }
        (void)wq_pop_highest(e->recv_waiters); // IrqLock keeps w at the head.
        size_t const n = ipc_len_min(len, w->ipc.len);
        w->far_hold = record + 1u;
        w->wait_result = static_cast<intptr_t>(n);
        sched::wake(w, held);
        return true;
    }

    bool endpoint_far_hold(uint32_t from, uint32_t port, amp::ReplyTag const& tag,
                           uint32_t badge, uint32_t len, uint32_t slot, Held)
    {
        uint16_t const bound = amp::port_endpoint(port);
        Endpoint const* const e = kernel().endpoints.at(static_cast<int>(bound));
        if (e == nullptr or not endpoint_servable(e))
        {
            return false;
        }
        for (FarHeld& h : g_far_held[amp::self()])
        {
            if (h.ep1 != 0u and amp::hold_live(h.record))
            {
                continue;
            }
            uint32_t const record = amp::inbound_seat(from, slot, tag, badge);
            // take_call leaves a call unread where its slot's record still stands.
            KICKOS_ASSERT(record != amp::FAR_RECORD_NONE);
            if (record == amp::FAR_RECORD_NONE)
            {
                return false;
            }
            if (h.ep1 == 0u)
            {
                g_far_held_count[amp::self()]++;
            }
            uint32_t& seq = g_far_held_seq[amp::self()];
            h.record = record;
            h.len = len;
            h.seq = seq;
            h.ep1 = static_cast<uint16_t>(bound + 1u);
            seq = seq + 1u;
            return true;
        }
        // Every live entry holds a live record, of which this node has FAR_HELD_MAX at most.
        KICKOS_ASSERT(false);
        return false;
    }

    void endpoint_far_held_withdrawn(Held)
    {
        if (g_far_held_count[amp::self()] == 0u)
        {
            return;
        }
        for (FarHeld& h : g_far_held[amp::self()])
        {
            if (h.ep1 != 0u and amp::call_withdrawn(h.record))
            {
                far_held_clear(h);
                amp::inbound_withdraw(h.record);
            }
        }
    }

    void endpoint_far_held_move(Endpoint const* from, Endpoint const* to, Held)
    {
        if (g_far_held_count[amp::self()] == 0u)
        {
            return;
        }
        int const ep = kernel().endpoints.index_of(from);
        int const dest = kernel().endpoints.index_of(to);
        for (FarHeld& h : g_far_held[amp::self()])
        {
            if (h.ep1 != 0u and static_cast<int>(h.ep1) - 1 == ep)
            {
                h.ep1 = static_cast<uint16_t>(dest + 1);
            }
        }
    }

    void endpoint_far_held_refuse(Endpoint const* e, Held)
    {
        if (g_far_held_count[amp::self()] == 0u)
        {
            return;
        }
        int const ep = kernel().endpoints.index_of(e);
        for (FarHeld& h : g_far_held[amp::self()])
        {
            if (h.ep1 == 0u or static_cast<int>(h.ep1) - 1 != ep)
            {
                continue;
            }
            far_held_clear(h);
            if (amp::hold_live(h.record))
            {
                amp::inbound_refuse(h.record);
            }
        }
    }

    // Kernel initialization only, with IrqLock held. The static configuration already
    // permits these crossings, so no per-entry authorization check is needed here.
    int amp_port_bind_local(Thread* c, uint32_t port, uint32_t* out_cap)
    {
        *out_cap = KCAP_INVALID;
        // PORT_REPLY is reserved for replies, not service calls.
        if (not amp::port_minted(amp::self(), port) or port == amp::PORT_REPLY)
        {
            return -KOS_EINVAL;
        }
        // Keep separate references for the capability and binding: port_bind stores
        // a slot index, so the binding must keep that slot alive after the cap closes.
        int const i = endpoint_mint(c, CAP_RIGHTS_ALL, 2, out_cap);
        if (i < 0)
        {
            return i;
        }
        amp::port_bind(port, static_cast<uint16_t>(i));
        for (FarHeld& h : g_far_held[amp::self()])
        {
            if (h.ep1 != 0u and static_cast<int>(h.ep1) - 1 == i)
            {
                KICKOS_ASSERT(not amp::hold_live(h.record));
                far_held_clear(h);
            }
        }
        return 0;
    }

    // Install CONFIG_KICKOS_AMP_PORTS capabilities into root before it runs.
    // Local-node entries create local endpoints; other entries create far endpoints.
    // Entry i must occupy KICKOS_CAP_FIRST_DYNAMIC + i. Install in list order
    // before any other dynamic capability, with enough slots for every entry.
    // The slot check rejects a boot that breaks this ABI layout.
    void amp_ports_seat(Thread* root)
    {
        IrqLock lock;
        KICKOS_ASSERT(amp::self() == amp::SELF_NODE);
        for (uint32_t i = 0; i < amp::PORT_COUNT; i++)
        {
            uint32_t const node = amp::PORT_NODE[i];
            uint32_t const port = amp::PORT_PORT[i];
            uint32_t cap = KCAP_INVALID;
            int rc = 0;
            if (node == amp::SELF_NODE)
            {
                rc = amp_port_bind_local(root, port, &cap);
            }
            else
            {
                rc = amp_endpoint_mint(root, node, port, CAP_SIGNAL | CAP_TRANSFER, &cap);
            }
            if (rc != 0)
            {
                kpanic(diag::kBootAmpPort);
            }
            // Check the full handle. The public AMP ABI uses a bare index and therefore
            // requires generation zero.
            if (cap != KICKOS_CAP_FIRST_DYNAMIC + i)
            {
                kpanic(diag::kBootAmpSlot);
            }
        }
        if (kickos_stdout_port == KICKOS_STDOUT_PORT_NONE)
        {
            return;
        }
        for (uint32_t i = 0; i < amp::PORT_COUNT; i++)
        {
            if (amp::PORT_PORT[i] != kickos_stdout_port or amp::PORT_NODE[i] == amp::SELF_NODE)
            {
                continue;
            }
            CapEntry const* const e = cap_lookup(root, KICKOS_CAP_FIRST_DYNAMIC + i);
            if (e != nullptr and cap_stdout_far_seat(cap_obj(*e), lock))
            {
                return;
            }
        }
        kpanic(diag::kBootAmpStdout);
    }
#endif
}
