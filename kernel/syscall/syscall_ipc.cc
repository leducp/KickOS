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

        // The word a far request `tag` routes is answered where receiver `r`, its metadata at
        // `badge_out`, can answer no call, as a local call is refused; KOS_BADGE_NONE where `r`
        // takes the request.
        uint32_t far_call_refusal(Thread* r, uintptr_t badge_out, amp::ReplyTag const& tag)
        {
            if ((tag.seq & amp::REPLY_SEND) != 0u)
            {
                return KOS_BADGE_NONE;
            }
            if (badge_out == 0)
            {
                return amp::REPLY_NO_CALLS;
            }
            if (not cap_can_take_reply(r))
            {
                return amp::REPLY_NO_ROOM;
            }
            return KOS_BADGE_NONE;
        }

        // Hands `c`, its metadata at `badge_out`, the oldest send or call held for `e` that it can
        // take, as a delivery would: the length it lands, with Thread::far_hold naming the record.
        // The calls ahead of it are refused. -1 where none is held. Caller holds IrqLock.
        int32_t far_held_take(Thread* c, Endpoint const* e, size_t cap_len, uintptr_t badge_out)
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
                uint32_t const refusal =
                    far_call_refusal(c, badge_out, amp::inbound_at(record)->tag);
                if (refusal != KOS_BADGE_NONE)
                {
                    amp::inbound_refuse(record, refusal);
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
#if KICKOS_AMP_STOPS_NODES
            if ((kernel().far_send.stopped & (1u << node)) != 0u)
            {
                return -KOS_EPIPE;
            }
#endif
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
        // sequence is committed only once the publication is taken.
        int32_t far_rendezvous(Thread* c, Endpoint* e, uintptr_t buf, size_t len,
                               size_t recv_cap, bool send, uint32_t badge, WaitLimit const& limit,
                               ParkToken const& ask, uint32_t* out_epoch, bool* out_far_slot,
                               FarSlotRelay* relay, Held held)
        {
            int const idx = kernel().threads.index_of(c);
            KICKOS_ASSERT(idx >= 0); // The idle thread is outside the pool and cannot call.
            uint16_t const seq = static_cast<uint16_t>(c->call_seq + 1u);
            uint32_t route = amp::reply_seq(seq);
            if (send)
            {
                route = route | amp::REPLY_SEND;
                recv_cap = len;
            }
            amp::ReplyTag const tag = {kernel().threads.handle_for(idx), route};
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
            c->call_seq = seq;
            reply_wait_seat(c, buf, recv_cap);
            uint32_t const node = endpoint_far_node(e);
            uint32_t const lane = amp::lane_for(amp::Class::CALL, node, e->far_port).index;
            // After reply_wait_seat, whose fields these share: the far reply reads none.
            c->ipc.far_node = node;
            c->ipc.far_lane = lane;
            c->ipc.far_at = amp::call_head(node, lane) - 1u;
            // Priority does not cross to the peer's scheduler.
            *out_epoch = park_queueless(ask)(c, WAIT_EP_FAR_REPLY, e, held);
            ktime_limit_arm(c, limit, held);
            // No wake schedules this park; request a switch explicitly.
            sched::reschedule(nullptr, held);
            return PARKED;
        }

        // The receiver's half of a far call: `n` bytes out of the slot its record holds, with
        // interrupts open, and then the record settled under the lock. Every refusal answers
        // the record, whose reply releases the slot; a record a resynchronisation freed
        // mid-landing was answered by that resynchronisation and names a slot no longer this
        // call's.
        __attribute__((noinline)) int32_t far_call_land(Thread* c, uintptr_t buf,
                                                        uintptr_t badge_out, int32_t n)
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
                return -KOS_EPIPE;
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
            // A capability is disclosed only beside the bytes it answers for, and never for a send.
            uint32_t rcap = KCAP_INVALID;
            if (copied and in != nullptr and not send)
            {
                // Outside the assert, as the local mint. far_call_refusal admitted the call.
                int const minted = cap_install_far_reply(c, record, &rcap);
                KICKOS_ASSERT(minted == 0);
                (void)minted;
            }
            bool const info_ok = write_recv_info(user_space_of(c), badge_out, badge, rcap);
            if (not info_ok and rcap != KCAP_INVALID)
            {
                bool const undone = cap_uninstall_far_reply(c, rcap, record);
                KICKOS_ASSERT(undone);
                (void)undone;
                rcap = KCAP_INVALID;
            }
            if (not copied or not info_ok)
            {
                amp::inbound_fault(record);
                // One count per arrival, both copies refused included.
                amp::count_deliver_fault();
                return -KOS_EFAULT;
            }
            if (rcap == KCAP_INVALID)
            {
                // A send landed whole is answered the count its receiver took.
                uint32_t taken = 0u;
                if (send)
                {
                    taken = static_cast<uint32_t>(n);
                }
                amp::inbound_reply(record, nullptr, taken);
            }
            return n;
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

    // Rollback endpoint_refs (all capabilities) and both holder counts (WAIT and HANDOUT).
    int endpoint_create(uint32_t* out_cap)
    {
        IrqLock lock;
        *out_cap = KCAP_INVALID;
        Thread* c = sched::current();
        Endpoint* ep = nullptr;
        int const i = endpoint_claim_created(c->task, &ep);
        if (i == SLOT_OVER_BUDGET)
        {
            return -KOS_EAGAIN; // the task holds its budget of endpoints
        }
        // The bound, not the sign: an index this unit cannot bound reads as out of range below.
        if (kernel().endpoints.at(i) == nullptr)
        {
            return -KOS_ENOMEM;
        }
        kernel().endpoints.refs()[i] = 1;
        int const obj = kernel().endpoints.handle_for(i);
        int const rc = cap_install(c, obj, CapType::CAP_ENDPOINT, CAP_RIGHTS_ALL, out_cap);
        if (rc != 0)
        {
            kernel().endpoints.refs()[i] = 0;
            kernel().endpoints.free(obj);
            return rc;
        }
        return 0;
    }

    static_assert(KCAP_BADGE_NONE == KOS_BADGE_NONE, "the unbadged value is the ABI's");
    static_assert(sizeof(CapEntry::badge) == sizeof(kos_recv_info::badge),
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
        // The reference comes BEFORE the slot: a refused bump must leave no capability.
        if (not obj_ref_inc(CapType::CAP_ENDPOINT, obj, rights))
        {
            return -KOS_EOVERFLOW;
        }
        uint32_t const index = cap_run_peek_free(c->cap_free_head);
        if (index == KCAP_NO_SLOT)
        {
            obj_ref_undo(CapType::CAP_ENDPOINT, obj, rights);
            return -KOS_EMFILE;
        }
        CapEntry const* const ne = cap_install_at(c, static_cast<int>(index), obj,
                                                  CapType::CAP_ENDPOINT, rights, badge);
        *out_cap = (static_cast<uint32_t>(ne->gen) << KCAP_INDEX_BITS) | index;
        return 0;
    }

#if KICKOS_AMP_NODE
    static_assert(amp::NODE_MAX + 1u <= 0xFFu,
                  "a node index plus one must fit Endpoint::far_node, whose 0 is the local "
                  "sentinel");
    static_assert(amp::PORT_MAX <= 0xFFu, "a port must fit Endpoint::far_port");
    // Keep the wire sequence as wide as call_seq to prevent premature wraparound.
    static_assert(amp::REPLY_SEQ_MASK == (1u << (8u * sizeof(Thread::call_seq))) - 1u,
                  "the reply tag's validated width must be the whole of Thread::call_seq");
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
        Endpoint* ep = nullptr;
        int const i = endpoint_slot_claim(c->task, &ep);
        // As endpoint_create's.
        if (i == SLOT_OVER_BUDGET)
        {
            return -KOS_EAGAIN;
        }
        if (kernel().endpoints.at(i) == nullptr)
        {
            return -KOS_ENOMEM;
        }
        ep->far_node = static_cast<uint8_t>(node + 1u);
        ep->far_port = static_cast<uint8_t>(port);
        kernel().endpoints.refs()[i] = 1;
        int const obj = kernel().endpoints.handle_for(i);
        // Never CAP_WAIT: receive and server binding on a far endpoint are refused.
        int const rc = cap_install(c, obj, CapType::CAP_ENDPOINT, rights, out_cap);
        if (rc != 0)
        {
            kernel().endpoints.refs()[i] = 0;
            kernel().endpoints.free(obj);
            return rc;
        }
        return 0;
    }
#endif

    namespace
    {
        // One attempt of endpoint_send, under the lock: its answer, or PARKED with the park's
        // epoch in `*out_epoch`, and `*out_far_slot` set where the park waits for a slot of a lane
        // of a far call ring. `slot_woken` is an attempt such a park's wake readied.
        int32_t send_once(Thread* c, uint32_t cap, uintptr_t buf, size_t len,
                          WaitLimit const& limit, [[maybe_unused]] bool slot_woken,
                          uint32_t* out_epoch, [[maybe_unused]] bool* out_far_slot)
        {
            IrqLock lock;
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
#if KICKOS_AMP_NODE
            // Handle far endpoints before checking the holders: they have no local receiver.
            if (endpoint_is_far(e))
            {
                // A far rendezvous always waits for the serving node's answer.
                if (limit.poll())
                {
                    return -KOS_EAGAIN;
                }
                if (ktime_limit_passed(limit))
                {
                    return -KOS_ETIMEDOUT;
                }
                return far_rendezvous(c, e, buf, len, 0u, true, badge, limit, ask, out_epoch,
                                      out_far_slot, &relay, lock);
            }
#endif
            if (not endpoint_servable(e))
            {
                return -KOS_ECONNREFUSED;
            }
            // Consumed even when it takes no byte: a writer offering the rest again then parks
            // until the receiver receives again, rather than spinning on it. A receiver that takes
            // nothing leaves the sender waiting for the next one, or for the refusal of an endpoint
            // its death leaves dead for good.
            Thread* w = wq_peek_highest(e->recv_waiters);
            if (endpoint_takes_to(e, w))
            {
                (void)wq_pop_highest(e->recv_waiters); // IrqLock keeps w at the head.
                size_t const n = ipc_len_min(len, w->ipc.len); // datagram truncation, not an error
                // Wake the removed receiver with EFAULT; a partial copy is not a zero-length
                // message.
                if (not ep_copy(ipc_buf_space(w), w->ipc.buf, user_space_of(c), buf, n)
                    or not write_recv_info(user_space_of(w), w->ipc.badge_out, badge,
                                           KCAP_INVALID))
                {
                    w->wait_result = -KOS_EFAULT;
                    sched::wake(w, lock);
                    return -KOS_EFAULT;
                }
                w->wait_result = static_cast<intptr_t>(n);
                sched::wake(w, lock);
                return static_cast<int>(n); // did not block: no resume barrier
            }
            if (limit.poll())
            {
                return -KOS_EAGAIN;
            }
            if (ktime_limit_passed(limit))
            {
                return -KOS_ETIMEDOUT;
            }
            c->ipc.buf = buf;
            c->ipc.len = len;
            c->ipc.badge = badge;
            c->call_state = CALL_NONE;
            ktime_limit_arm(c, limit, lock);
            *out_epoch = wq_block(ask)(e->send_waiters, WAIT_EP_SEND, e, nullptr, lock);
            return PARKED;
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
        Thread* c = sched::current();
        bool slot_woken = false;
        while (true)
        {
            uint32_t epoch = 0;
            bool far_slot = false;
            int32_t const rc =
                send_once(c, cap, buf, len, WaitLimit(deadline), slot_woken, &epoch, &far_slot);
            if (rc != PARKED)
            {
                return rc;
            }
            wq_confirm_resume(c, epoch);
            // n (>= 0), -KOS_ECONNREFUSED (dead for good), -KOS_ETIMEDOUT (ktime_on_timer), or
            // -KOS_ECANCELED (this parked caller was cancelled). A far slot wait the slot's wake
            // ended reads 0 and publishes again.
            if (not far_slot or c->wait_result != 0)
            {
                break;
            }
            slot_woken = true;
        }
#if KICKOS_AMP_NODE
        // A far send's answer carries no bytes: its slot goes back uncopied.
        if (c->far_hold != 0u)
        {
            IrqLock lock;
            amp::hold_release(c->far_hold - 1u);
            c->far_hold = 0u;
        }
#endif
        return static_cast<int32_t>(c->wait_result);
    }

    namespace
    {
        // endpoint_take's answer where no work waits: no byte count or -KOS_E* is this.
        constexpr int32_t TAKE_NONE = INT32_MIN + 1;

        // Answer `s`, a SEND_WAIT caller popped off c's endpoint, with `answer`, and drop the
        // donation it gave `c`. call_state is cleared before the wake.
        void caller_refuse(Thread* c, Thread* s, int32_t answer, DeferredWake* dw)
        {
            s->call_state = CALL_NONE;
            s->wait_result = answer;
            uint8_t const np = thread_effective_prio(c);
            if (np != c->prio)
            {
                sched::set_prio(c, np, dw->held());
            }
            if (sched::wake_no_resched(s, dw->held()))
            {
                dw->offer(s);
            }
        }

        // Refuses with `answer` every SEND_WAIT caller on `e` that a pop would reach before the
        // highest plain sender, and drops the donation they gave `r`.
        void callers_refuse_above_plain(Endpoint* e, Thread* r, int32_t answer, DeferredWake* dw)
        {
            Thread* top = nullptr;
            Thread* plain = nullptr;
            for (ListNode* n = e->send_waiters.head; n != nullptr; n = n->next)
            {
                Thread* const s = thread_of(n);
                if (top == nullptr or s->prio > top->prio)
                {
                    top = s;
                }
                if (s->call_state != CALL_SEND_WAIT and (plain == nullptr or s->prio > plain->prio))
                {
                    plain = s;
                }
            }
            if (top == plain)
            {
                return;
            }
            bool before_plain = true;
            ListNode* n = e->send_waiters.head;
            while (n != nullptr)
            {
                ListNode* const after = n->next;
                Thread* const s = thread_of(n);
                if (s == plain)
                {
                    before_plain = false;
                }
                else if (s->call_state == CALL_SEND_WAIT
                         and (plain == nullptr or s->prio > plain->prio
                              or (before_plain and s->prio == plain->prio)))
                {
                    e->send_waiters.unlink(&s->link);
                    s->clear_wait_edge();
                    s->call_state = CALL_NONE;
                    s->wait_result = answer;
                    if (sched::wake_no_resched(s, dw->held()))
                    {
                        dw->offer(s);
                    }
                }
                n = after;
            }
            uint8_t const np = thread_effective_prio(r);
            if (np != r->prio)
            {
                sched::set_prio(r, np, dw->held());
            }
        }

        // The front of the held records, as much as `cap` takes, into a receiver's buffer and
        // metadata, badged as a stdout seat's send. Taken on a refused copy too, or every receive
        // into that buffer refuses it again; kept where the map loaded is not the receiver's
        // (`foreign`) and refuses the store, for the receiver's own next receive. The caller has
        // checked something is held.
        int32_t held_copy(UserOwner buf_space, UserOwner info_space, uintptr_t buf, size_t cap,
                          uintptr_t badge_out, bool foreign)
        {
            uint32_t n = console_held_ready();
            if (cap < n)
            {
                n = static_cast<uint32_t>(cap);
            }
            if (foreign
                and (not kstore_admitted(buf, n)
                     or (badge_out != 0 and not kstore_admitted(badge_out, sizeof(kos_recv_info)))))
            {
                return -KOS_EFAULT;
            }
            int32_t result = static_cast<int32_t>(n);
            if (not kaccess_to_user(buf_space, buf, console_held_data(), n)
                or not write_recv_info(info_space, badge_out, KOS_RIGHT_WRITE, KCAP_INVALID))
            {
                result = -KOS_EFAULT;
            }
            console_held_take(n);
            return result;
        }

        // What receiver `r`, its buffer `buf` of `cap_len` in `space`, takes of the work waiting on
        // `e`, in this order: a held kernel record of the served console, a parked sender or caller,
        // a far send or call held for `e`. Bytes taken, -KOS_E* for `r`, or TAKE_NONE where no work
        // waits. `foreign` where `r` is not the thread whose map is loaded. The one take of a
        // receive and of the pairing at a console's serve.
        // noinline: inlined into the receive, its locals would widen every syscall chain's frame.
        [[gnu::hot]]
        __attribute__((noinline)) int32_t endpoint_take(Endpoint* e, Thread* r, UserOwner space,
                                                        uintptr_t buf, size_t cap_len,
                                                        uintptr_t badge_out, bool foreign,
                                                        DeferredWake* dw)
        {
            if (e->console == EP_CONSOLE_SERVED and console_held_ready() != 0 and cap_len != 0)
            {
                return held_copy(space, user_space_of(r), buf, cap_len, badge_out, foreign);
            }
            // A receive without metadata cannot return a reply cap, nor one at the reply-cap
            // bound: the callers it would reach first are refused and a plain send still taken.
            if (badge_out == 0)
            {
                callers_refuse_above_plain(e, r, -KOS_ENOTSUP, dw);
            }
            else if (not cap_can_take_reply(r))
            {
                callers_refuse_above_plain(e, r, -KOS_EMFILE, dw);
            }
            Thread* const s = wq_pop_highest(e->send_waiters);
            if (s != nullptr)
            {
                if (s->call_state == CALL_SEND_WAIT)
                {
                    size_t const n = ipc_len_min(s->ipc.len, cap_len);
                    bool ok = ep_copy(space, buf, ipc_buf_space(s), s->ipc.buf, n);
                    if (ok)
                    {
                        uint32_t rcap = KCAP_INVALID;
                        // Allocate outside the assert so release builds also execute it.
                        int const minted = cap_install_reply(r, s, &rcap);
                        KICKOS_ASSERT(minted == 0);
                        ok = write_recv_info(user_space_of(r), badge_out, s->ipc.badge, rcap);
                        if (not ok)
                        {
                            bool const undone = cap_uninstall_reply(r, rcap, s);
                            KICKOS_ASSERT(undone);
                            (void)undone;
                        }
                    }
                    if (not ok)
                    {
                        // Stop on copy failure: if our buffer is invalid, continuing would fail
                        // every queued sender.
                        caller_refuse(r, s, -KOS_EFAULT, dw);
                        return -KOS_EFAULT;
                    }
                    reply_wait_seat(s, s->ipc.buf, s->call_rx_cap);
                    reply_donor_park(r, s);
                    if (s->prio > r->prio)
                    {
                        sched::set_prio(r, s->prio, dw->held());
                    }
                    return static_cast<int>(n);
                }
                size_t const n = ipc_len_min(s->ipc.len, cap_len);
                if (not ep_copy(space, buf, ipc_buf_space(s), s->ipc.buf, n))
                {
                    // Fail both ends and stop; our buffer may be the invalid one.
                    s->wait_result = -KOS_EFAULT;
                    if (sched::wake_no_resched(s, dw->held()))
                    {
                        dw->offer(s);
                    }
                    return -KOS_EFAULT;
                }
                if (not write_recv_info(user_space_of(r), badge_out, s->ipc.badge, KCAP_INVALID))
                {
                    caller_refuse(r, s, -KOS_EFAULT, dw);
                    return -KOS_EFAULT;
                }
                s->wait_result = static_cast<intptr_t>(n);
                if (sched::wake_no_resched(s, dw->held()))
                {
                    dw->offer(s);
                }
                return static_cast<int>(n);
            }
#if KICKOS_AMP_NODE
            {
                int32_t const far = far_held_take(r, e, cap_len, badge_out);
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

        // Whether the map loaded now admits every store a take into parked receiver `w` makes.
        bool receiver_stores_admitted(Thread const* w)
        {
            return kstore_admitted(w->ipc.buf, w->ipc.len)
                   and (w->ipc.badge_out == 0
                        or kstore_admitted(w->ipc.badge_out, sizeof(kos_recv_info)));
        }

        // Whether a take on `e` may find work. May answer true for a far-held record already
        // answered.
        bool endpoint_work_waits(Endpoint const* e)
        {
            if (not e->send_waiters.empty()
                or (e->console == EP_CONSOLE_SERVED and console_held_ready() != 0))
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
            if (sched::wake_no_resched(w, dw->held()))
            {
                dw->offer(w);
            }
        }
    }

    void endpoint_pair_waiting(Endpoint* e, Held held)
    {
        DeferredWake dw(held);
        while (true)
        {
            // With no sender parked, the work is a held record.
            Thread* const w = receiver_first(e, e->send_waiters.empty());
            if (w == nullptr or not endpoint_work_waits(e))
            {
                return;
            }
            // A store the loaded map refuses would answer both ends -KOS_EFAULT for a buffer the
            // receiver's own map admits. A lower receiver may take the work before it runs.
            if (not receiver_stores_admitted(w))
            {
                receiver_answer(e, w, RECV_AGAIN, &dw);
                continue;
            }
            int32_t const took = endpoint_take(e, w, ipc_buf_space(w), w->ipc.buf, w->ipc.len,
                                               w->ipc.badge_out, true, &dw);
            // A caller w took or refused donated to the endpoint's server as it parked.
            if (e->server != nullptr and e->server != w)
            {
                pi_settle(e->server, held);
            }
            if (took == TAKE_NONE)
            {
                return;
            }
            receiver_answer(e, w, took, &dw);
        }
    }

    void cap_console_deliver(Held held)
    {
        Endpoint* const e = cap_console_endpoint();
        if (e == nullptr or e->console != EP_CONSOLE_SERVED or console_held_ready() == 0)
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
                                      w->ipc.badge_out, true),
                            &dw);
            return;
        }
    }

    // Receive with IrqLock held and cap_len clamped. badge_out is zero for a
    // receive without metadata. Add wakes to dw; parking takes its pending wake.
    // Returns bytes received or -KOS_E*. On park, sets parked and epoch; the caller
    // must run wq_confirm_resume before reading wait_result.
    [[gnu::hot]]
    int32_t endpoint_recv_locked(ParkToken const& ask, Thread* c, uint32_t cap, uintptr_t buf,
                                 size_t cap_len, uintptr_t badge_out, WaitLimit const& limit,
                                 DeferredWake* dw, bool* parked, uint32_t* epoch)
    {
        *parked = false;
        int err = 0;
        Endpoint* e = static_cast<Endpoint*>(
            cap_resolve_e(c, cap, CapType::CAP_ENDPOINT, CAP_WAIT, &err));
        if (e == nullptr)
        {
            return -err;
        }
        Thread* const before = e->server;
        endpoint_server_set(e, c);
        // A creator watching for this task's readiness is told the first time a member waits
        // on the endpoint it named, through the deferred wake: switching to it here would
        // leave wq_block parking the creator instead of this receiver.
        Thread* creator = nullptr;
        if (c->task != nullptr and c->task->watch_ep != 0)
        {
            creator = task_note_receive(c->task, cap_lookup(c, cap)->obj);
        }
        if (creator != nullptr)
        {
            dw->offer(creator);
        }
        // Defer rescheduling: changing current() here would make wq_block park the
        // woken caller instead of this receiver.
        int32_t const took = endpoint_take(e, c, user_space_of(c), buf, cap_len, badge_out, false,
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
        if (limit.poll())
        {
            return -KOS_EAGAIN;
        }
        if (ktime_limit_passed(limit))
        {
            return -KOS_ETIMEDOUT;
        }
        c->ipc.buf = buf;
        c->ipc.len = cap_len;
        c->ipc.badge_out = badge_out;
        ktime_limit_arm(c, limit, dw->held());
        *epoch = wq_park(ask)(e->recv_waiters, WAIT_EP_RECV, e, dw->held());
        // Before the switch, which on an inline swap returns only at the wake.
        if (c->notify_bound != KOS_NOTIFY_UNBOUND)
        {
            notify_lend_window(c, dw->held());
        }
        // Transfer the pending wake to the park's reschedule, including peer notification.
        sched::reschedule(dw->take(), dw->held());
        *parked = true;
        return 0;
    }

    namespace
    {
        // One attempt of endpoint_call, under the lock, answering as send_once does.
        int32_t call_once(Thread* c, uint32_t cap, uintptr_t buf, size_t send_len, size_t recv_cap,
                          WaitLimit const& limit, [[maybe_unused]] bool slot_woken,
                          uint32_t* out_epoch, [[maybe_unused]] bool* out_far_slot)
        {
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
            // Handle far endpoints before checking the holders: they have no local receiver.
            bool const far = endpoint_is_far(e);
            if (not far and not endpoint_servable(e))
            {
                return -KOS_ECONNREFUSED;
            }
            if (limit.poll())
            {
                return -KOS_EAGAIN;
            }
            if (ktime_limit_passed(limit))
            {
                return -KOS_ETIMEDOUT;
            }
#if KICKOS_AMP_NODE
            if (far)
            {
                return far_rendezvous(c, e, buf, send_len, recv_cap, false, badge, limit, ask,
                                      out_epoch, out_far_slot, &relay, lock);
            }
#endif
            Thread* w = wq_peek_highest(e->recv_waiters);
            // A dying receiver's table may be mid-teardown, which releases IrqLock between
            // chunks. The caller waits for the next receiver, or for the refusal of an endpoint
            // that death leaves dead for good.
            if (not endpoint_takes_to(e, w))
            {
                w = nullptr;
            }
            if (w != nullptr)
            {
                // Probe before removing the receiver so a refusal cannot strand it.
                if (w->ipc.badge_out == 0)
                {
                    return -KOS_ENOTSUP; // Calls require receive metadata.
                }
                if (not cap_can_take_reply(w))
                {
                    return -KOS_EMFILE;
                }
                (void)wq_pop_highest(e->recv_waiters); // IrqLock keeps w at the head.
                size_t const n = ipc_len_min(send_len, w->ipc.len);
                if (not ep_copy(ipc_buf_space(w), w->ipc.buf, user_space_of(c), buf, n))
                {
                    // The caller is unchanged. Wake the receiver because it has left recv_waiters.
                    w->wait_result = -KOS_EFAULT;
                    sched::wake(w, lock);
                    return -KOS_EFAULT;
                }
                c->call_seq++; // Advance before packing the reply capability.
                uint32_t rcap = KCAP_INVALID;
                // Not inside the assert: a compiled-out condition would drop the mint.
                int const minted = cap_install_reply(w, c, &rcap);
                KICKOS_ASSERT(minted == 0);
                if (not write_recv_info(user_space_of(w), w->ipc.badge_out, badge, rcap))
                {
                    // Revoke the undisclosed capability and fail both ends.
                    // The receiver has left recv_waiters, but the caller has not parked.
                    bool const undone = cap_uninstall_reply(w, rcap, c);
                    KICKOS_ASSERT(undone);
                    (void)undone;
                    w->wait_result = -KOS_EFAULT;
                    sched::wake(w, lock);
                    return -KOS_EFAULT;
                }
                w->wait_result = static_cast<intptr_t>(n);
                // The request was fully copied above, so the reply may overwrite buf.
                reply_wait_seat(c, buf, recv_cap);
                // Donate to the server before waking it.
                if (c->prio > w->prio)
                {
                    sched::set_prio(w, c->prio, lock);
                }
                *out_epoch = park_queueless(ask)(c, WAIT_EP_REPLY, w, lock);
                reply_donor_park(w, c); // Off the ready queue; link can be reused.
                // Arm the reply deadline before the switch.
                ktime_limit_arm(c, limit, lock);
                Thread* woken = nullptr;
                if (sched::wake_no_resched(w, lock))
                {
                    woken = w;
                }
                sched::reschedule(woken, lock);
                // Close inside IrqLock so a deferred switch does not add the round trip.
                // Keep fastpath and slowpath samples separate.
            }
            else
            {
                // Slowpath: park on send_waiters as a call; recv completes the mint and the
                // transfer in server context later.
                c->ipc.buf = buf;
                c->ipc.len = send_len;
                c->ipc.badge = badge;
                c->call_rx_cap = recv_cap;
                c->call_seq++; // Packed when the receiver removes this call.
                c->call_state = CALL_SEND_WAIT;
                // Same wait kind as a plain sender; call_state is what separates the two. On
                // send_waiters before the donation, whose recomputes count it there.
                *out_epoch = wq_park(ask)(e->send_waiters, WAIT_EP_SEND, e, lock);
                if (e->server != nullptr and c->prio > e->server->prio)
                {
                    pi_raise(e->server, c->prio, lock);
                }
                // Keep this deadline when the caller moves from send_waiters to reply_waiters.
                ktime_limit_arm(c, limit, lock);
                sched::reschedule(nullptr, lock);
            }
            return PARKED;
        }
    }

    // Send a request and receive its reply in one buffer. Returns reply bytes
    // or -KOS_E*: EINVAL for length, EFAULT for buffers, EBADF/EACCES for capability
    // access, EPIPE for endpoint/server death, EMFILE for server reply-cap capacity,
    // ENOTSUP for a receiver without metadata, ECONNREFUSED for an endpoint dead for good,
    // EAGAIN, ETIMEDOUT, or ECANCELED. One deadline covers both send and reply waits, and a
    // passed one takes nothing: KOS_POLL answers EAGAIN and any other ETIMEDOUT before a
    // receiver is taken or a far ring is read, the reply being a park. A far call whose port's
    // lane of the peer ring is full parks until a slot of it frees, publishing nothing and
    // spending no sequence before then.
    [[gnu::hot]]
    int32_t endpoint_call(uint32_t cap, uintptr_t buf, size_t send_len, size_t recv_cap,
                          uint64_t deadline)
    {
        WaitLimit const limit(deadline);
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
        Thread* c = sched::current();
        bool slot_woken = false;
        while (true)
        {
            uint32_t epoch = 0;
            bool far_slot = false;
            int32_t const rc =
                call_once(c, cap, buf, send_len, recv_cap, limit, slot_woken, &epoch, &far_slot);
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
        if (c->far_hold != 0u)
        {
            far_reply_land(c, buf);
        }
#endif
        // reply bytes, or -KOS_EPIPE/-KOS_EMFILE/-KOS_ENOTSUP/-KOS_ETIMEDOUT/-KOS_ECANCELED
        return static_cast<int32_t>(c->wait_result);
    }

    // Reply with IrqLock held. Consumes the reply cap and adds wakes to dw.
    // Returns 0 or -KOS_E* (EBADF, EFAULT, or ESRCH). A server buffer the boundary check
    // refused (`readable` false) is copied from nowhere: the caller is answered -KOS_EFAULT.
    [[gnu::hot]]
    int endpoint_reply_locked(Thread* c, uint32_t reply_cap, uintptr_t buf, size_t len,
                              bool readable, DeferredWake* dw)
    {
        CapEntry* e = cap_lookup(c, reply_cap);
        if (e == nullptr or e->type != static_cast<uint8_t>(CapType::CAP_REPLY))
        {
            return -KOS_EBADF;
        }
#if KICKOS_AMP_NODE
        // Reply to a caller in another kernel using the reserved reply-record range.
        // The wire carries bytes and length, not errno; protocols must distinguish
        // empty replies from service failure in their payload.
        if (ThreadPool::far_reply_is(cap_reply_handle(*e)))
        {
            uint32_t const record =
                ThreadPool::far_reply_record(cap_reply_handle(*e));
            // A record that died and seated again since the install is a stranger's call.
            bool const current = cap_obj(*e) == e->obj;
            // Consume the reply capability on every exit.
            cap_slot_vacate(c, reply_cap & KCAP_INDEX_MASK, e);
            if (not current)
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
        // The vacate overwrites `obj`, so the caller is resolved first.
        Thread* caller = cap_reply_caller(*e);
        cap_slot_vacate(c, reply_cap & KCAP_INDEX_MASK, e);
        // A far caller's ipc names its call's slot, not a buffer to copy into.
        if (caller != nullptr and caller->wait_kind == WAIT_EP_FAR_REPLY)
        {
            caller = nullptr;
        }
        // Unlink the donor before recomputing priority. A caller now waiting on another
        // server no longer belongs to this reply.
        if (caller != nullptr and not reply_donor_unpark(c, caller))
        {
            caller = nullptr;
        }
        if (caller == nullptr)
        {
            // Timeout leaves CALL_NONE and an outstanding server capability.
            // Remove its donation even though the caller is already awake.
            sched::set_prio(c, thread_effective_prio(c), dw->held());
            return -KOS_ESRCH; // caller aborted or reused; the cap is consumed regardless
        }
        size_t const n = ipc_len_min(len, caller->call_rx_cap);
        bool const ok =
            readable
            and ep_copy(ipc_buf_space(caller), caller->ipc.buf, user_space_of(c), buf, n);
        // The capability is consumed and the caller is off its queue; wake it on error.
        caller->wait_result = static_cast<intptr_t>(n);
        if (not ok)
        {
            caller->wait_result = -KOS_EFAULT;
        }
        caller->call_state = CALL_NONE;
        sched::set_prio(c, thread_effective_prio(c), dw->held());
        // Defer rescheduling so a fused receive can park first.
        if (sched::wake_no_resched(caller, dw->held()))
        {
            dw->offer(caller);
        }
        if (not ok)
        {
            return -KOS_EFAULT;
        }
        return 0;
    }

    namespace
    {
        int reply_alone(uint32_t reply_cap, uintptr_t buf, size_t len, bool readable)
        {
            Thread* c = sched::current();
            IrqLock lock;
            int rc;
            {
                DeferredWake dw(lock);
                rc = endpoint_reply_locked(c, reply_cap, buf, len, readable, &dw);
            }
            return rc;
        }
    }

    int endpoint_reply(uint32_t reply_cap, uintptr_t buf, size_t len)
    {
        len = ipc_len_min(len, KOS_EP_MSG_MAX); // the caller's capacity clamps it anyway
        return reply_alone(reply_cap, buf, len, user_readable_ok(buf, len));
    }

    // Reply and receive using one syscall, lock, and shared buffer. The reply
    // is copied before the receive can overwrite it. lens packs two 9-bit lengths.
    // Defer wakes until receiving finishes or parks, so a resumed client can
    // find the server waiting for its next request.
    // ESRCH still allows receiving: that transaction has already ended. EBADF
    // and EFAULT abort receiving so its result cannot hide the reply error.
    // After server-buffer validation, a reply EFAULT can be a client-buffer fault;
    // service loops must handle it without terminating the shared service.
    // opts->notify reads 0 from entry until a leave writes the consumed bits, which it takes
    // only once written. A refused leave answers -KOS_EFAULT, except after a received message.
    [[gnu::hot]]
    int32_t endpoint_reply_recv(uint32_t reply_cap, uintptr_t buf, uintptr_t lens,
                                uintptr_t opts)
    {
        size_t reply_len = kos_call_lens_send(lens);
        size_t recv_cap = kos_call_lens_recv(lens);
        // Packing saturates at 511, so an oversized length reaches this clamp instead of
        // wrapping.
        reply_len = ipc_len_min(reply_len, KOS_EP_MSG_MAX);
        recv_cap = ipc_len_min(recv_cap, KOS_EP_MSG_MAX);
        if ((opts & (alignof(uint32_t) - 1)) != 0)
        {
            return -KOS_EINVAL; // reject misalignment before privileged accesses
        }
        Thread* c = sched::current();
        if (not user_readable_and_writable_ok(opts, sizeof(kos_reply_recv_opts),
                                              sizeof(kos_reply_recv_opts)))
        {
            return -KOS_EFAULT;
        }
        // Snapshot the user-writable inputs once before parking, including the
        // in/out notify mask. info is output-only: neither copied nor read here.
        kos_reply_recv_opts in;
        if (not kaccess_from_user(&in, user_space_of(c), opts,
                                  offsetof(kos_reply_recv_opts, info)))
        {
            return -KOS_EFAULT;
        }
        uint32_t const admit = in.notify;
        uintptr_t const notify_out = opts + offsetof(kos_reply_recv_opts, notify);
        if (admit != 0u)
        {
            uint32_t const none = 0;
            if (not kaccess_to_user(user_space_of(c), notify_out, &none, sizeof(none)))
            {
                return -KOS_EFAULT;
            }
        }
        int leave_rc = 0;
        if ((in.flags & ~KOS_RECV_NO_INFO) != 0 or in.rsv0 != 0u)
        {
            return -KOS_EINVAL;
        }
        if (not user_readable_and_writable_ok(buf, reply_len, recv_cap))
        {
            // The reply half still consumes its cap and answers its caller.
            if (reply_cap != KOS_CAP_NONE
                and reply_alone(reply_cap, buf, reply_len, false) == -KOS_EBADF)
            {
                return -KOS_EBADF;
            }
            return -KOS_EFAULT;
        }
        uintptr_t badge_out = opts + offsetof(kos_reply_recv_opts, info);
        if ((in.flags & KOS_RECV_NO_INFO) != 0)
        {
            badge_out = 0; // no metadata; reject calls
        }
        uint32_t epoch = 0;
        bool parked = false;
        int32_t rc = 0;
        uint32_t opened = 0;
        bool reply_refused = false;
        {
            IrqLock lock;
            ParkToken const ask = park_cancel_pending(c);
            if (ask.cancelled())
            {
                sched::exit_current(KOS_EXIT_CANCELLED, sched::EXIT_RETURN, &lock);
            }
#if KICKOS_KERNEL_CORES > 1
            // Before the reply, so a refused wait leaves nothing half done.
            if (admit != 0u)
            {
                int const arc = notify_wait_admit(c);
                if (arc != 0)
                {
                    return arc;
                }
            }
#endif
            {
                // Complete the wake while IrqLock is held.
                DeferredWake dw(lock);
                if (reply_cap != KOS_CAP_NONE)
                {
                    int const rrc =
                        endpoint_reply_locked(c, reply_cap, buf, reply_len, true, &dw);
                    if (rrc != 0 and rrc != -KOS_ESRCH)
                    {
                        rc = rrc;
                        reply_refused = true;
                    }
                }
                if (not reply_refused)
                {
                    // Open the mask on whatever notification this thread is bound to and
                    // rearm the signallers it covers. The matching leave consumes bits and
                    // marks them for the next rearm.
                    opened = notify_wait_enter(c, admit, lock);
                    if ((notify_pending_of(c) & opened) != 0u)
                    {
                        // Return the notification now; a queued message can be received next
                        // time.
                        rc = -KOS_ENOTIFY;
                    }
                    else
                    {
                        rc = endpoint_recv_locked(ask, c, in.ep, buf, recv_cap, badge_out,
                                                  WaitLimit(kos_limit_word(in.until.ns)), &dw,
                                                  &parked, &epoch);
                    }
                    if (not parked and admit != 0u)
                    {
                        leave_rc = notify_wait_leave(c, opened, notify_out, lock);
                    }
                }
            }
        }
        bool resumed = false;
        while (parked)
        {
            wq_confirm_resume(c, epoch);
            resumed = true;
            parked = false;
            rc = static_cast<int32_t>(c->wait_result);
            if (rc == RECV_AGAIN)
            {
                IrqLock lock;
                ParkToken const ask = park_cancel_pending(c);
                if (ask.cancelled())
                {
                    sched::exit_current(KOS_EXIT_CANCELLED, sched::EXIT_RETURN, &lock);
                }
                DeferredWake dw(lock);
                rc = -KOS_ENOTIFY;
                if ((notify_pending_of(c) & opened) == 0u)
                {
                    rc = endpoint_recv_locked(ask, c, in.ep, buf, recv_cap, badge_out,
                                              WaitLimit(kos_limit_word(in.until.ns)), &dw,
                                              &parked, &epoch);
                }
            }
        }
#if KICKOS_AMP_NODE
        if (c->far_hold != 0u)
        {
            rc = far_call_land(c, buf, badge_out, rc);
        }
#endif
        if (resumed and admit != 0u)
        {
            // After the resume barrier: a deferred switch may not have run when
            // the park returns, and the barrier needs interrupts enabled.
            IrqLock lock;
            leave_rc = notify_wait_leave(c, opened, notify_out, lock);
        }
        if (leave_rc != 0 and rc < 0)
        {
            return leave_rc;
        }
        return rc;
    }

#if KICKOS_AMP_NODE
    // Called from the doorbell handler with local interrupts masked.
    bool endpoint_far_reply_deliver(uint32_t from, amp::ReplyTag const& tag, uint32_t hold,
                                    uint32_t len, uint32_t word, Held held)
    {
        Thread* caller =
            cap_reply_thread(tag.thread, amp::reply_seq(tag.seq), amp::REPLY_SEQ_MASK);
        if (caller == nullptr)
        {
            return false;
        }
        Endpoint const* const e = caller->wait_far_endpoint();
        if (e == nullptr or endpoint_far_node(e) != from)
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
        else if (word == amp::REPLY_NO_ROOM)
        {
            result = -KOS_EMFILE;
        }
        else if (word == amp::REPLY_NO_CALLS)
        {
            result = -KOS_ENOTSUP;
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

#if KICKOS_AMP_STOPS_NODES
    extern "C" void kickos_amp_node_stopped(uint32_t node)
    {
        IrqLock lock;
        FarSendWaits& w = kernel().far_send;
        w.stopped = w.stopped | (1u << node);
        w.stop_owed = w.stop_owed | (1u << node);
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
    }
#endif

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
    // nothing. False pops no receiver, and dispatch_call holds or refuses the call. A call its
    // receiver could not answer is refused here, true, the receiver still parked.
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
        uint32_t const refusal = far_call_refusal(w, w->ipc.badge_out, tag);
        if (refusal != KOS_BADGE_NONE)
        {
            amp::inbound_refuse(record, refusal);
            return true;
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
                amp::inbound_refuse(h.record, amp::REPLY_REFUSED);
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
        Endpoint* ep = nullptr;
        int const i = endpoint_slot_claim(c->task, &ep);
        // As endpoint_create's.
        if (i == SLOT_OVER_BUDGET)
        {
            return -KOS_EAGAIN;
        }
        if (kernel().endpoints.at(i) == nullptr)
        {
            return -KOS_ENOMEM;
        }
        // Keep separate references for the capability and binding: port_bind stores
        // a slot index, so the binding must keep that slot alive after the cap closes.
        kernel().endpoints.refs()[i] = 2;
        int const obj = kernel().endpoints.handle_for(i);
        int const rc = cap_install(c, obj, CapType::CAP_ENDPOINT, CAP_RIGHTS_ALL, out_cap);
        if (rc != 0)
        {
            kernel().endpoints.refs()[i] = 0;
            kernel().endpoints.free(obj);
            return rc;
        }
        ep->recv_holders = 1;
        ep->handout_holders = 1;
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
            if (e != nullptr and cap_stdout_far_seat(root, cap_obj(*e), lock))
            {
                return;
            }
        }
        kpanic(diag::kBootAmpStdout);
    }
#endif
}
