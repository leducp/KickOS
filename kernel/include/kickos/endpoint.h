// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#ifndef KICKOS_ENDPOINT_H
#define KICKOS_ENDPOINT_H

#include <stdint.h>

#include <kickos/arch/arch.h> // KICKOS_AMP_NODE
#include <kickos/config.h>
#include <kickos/list.h>
#include <kickos/sys/abi.h>   // KOS_AMP_RING_SLOTS
#include <kickos/sys/errno.h>
#include <kickos/held.h>

namespace kickos
{
    struct Thread; // kickos/thread.h

#if KICKOS_AMP_NODE
    namespace amp
    {
        // kickos/ampwindow.h
        struct ReplyTag;
    }
#endif

    // A served-endpoint chain entry (Thread::served_head, next_served below): an endpoint
    // pool index biased by one, so the sentinel is 0 and a zeroed TCB or slot is already
    // unlinked with nothing to seat.
    //
    // THE BIAS IS WHAT MAKES SlotPool::at THE WHOLE WALK CONDITION: the sentinel decodes to -1,
    // which at() answers nullptr for, so a served-chain walk carries no sentinel test of its
    // own. One testing both pays a frame on a chain that reaches kpanic, and that descent is
    // measured (tests/static/check_trap_redzone.sh).
    constexpr uint16_t EP_SERVED_NONE = 0;

    constexpr uint16_t ep_served_ref(int index)
    {
        return static_cast<uint16_t>(index + 1);
    }
    constexpr int ep_served_index(uint16_t ref)
    {
        return static_cast<int>(ref) - 1;
    }

    static_assert(ep_served_index(EP_SERVED_NONE) < 0,
                  "EP_SERVED_NONE must decode outside the endpoint pool's indices: the "
                  "served-chain walks in kernel/sync/sync.cc end on SlotPool::at's refusal "
                  "and carry no sentinel test of their own");

    // A cap-named synchronous rendezvous point. There is NO kernel payload storage: the
    // parked side's own user buffer is the storage, stable because that side is BLOCKED, and
    // the ARRIVING thread does the bounded copy under IrqLock.
    // INVARIANT: the endpoint names nothing by address: no buffer address is stored here or
    // handed out as a badge.
    // INVARIANT: the two waitqs are never simultaneously non-empty, because an arrival
    // always drains the opposite queue before parking on its own.
    struct Endpoint
    {
        List send_waiters;
        List recv_waiters;
        // Live caps carrying CAP_WAIT naming this endpoint, and the single home for that
        // state. NOT the pool refcount, which counts ALL caps. Shares endpoint_refs' uint8_t
        // ceiling and refusal, because obj_ref_inc tests both before moving either.
        uint8_t recv_holders = 0;
        // Live caps carrying CAP_HANDOUT: holders that may seat a receiver without being one.
        uint8_t handout_holders = 0;
        // Link in `server`'s served-endpoint chain; non-sentinel only while `server` is set.
        uint16_t next_served = EP_SERVED_NONE;
        // EP_CONSOLE_*: whether this is the published console, and whether its task lives.
        uint8_t console = 0;
        // The holdings epoch that last counted this slot (cap.cc).
        uint16_t hold_mark = 0;
#if KICKOS_AMP_NODE
        // The node whose kernel holds the receiver, PLUS ONE: 0 is local, so a zeroed slot
        // is already local and nothing has to be seated. THE WHOLE ANSWER to "is this
        // endpoint far": no flag sits beside it to disagree with.
        uint8_t far_node = 0;
        uint8_t far_port = 0;
#endif
        // The conventional single receiver, re-set at every recv. One server per endpoint
        // is documented, not enforced. Also the boost target when a caller parks on
        // send_waiters. MUST be cleared when its task drops a WAIT cap, when no WAIT cap is
        // left, and at the server's death, else this raw pointer dangles onto a reused TCB.
        // Write it ONLY through endpoint_server_set/endpoint_server_clear (sync.h) once the
        // endpoint is live; the chain above indexes this field, and a bare store leaves that
        // chain stale. The slot claim in kernel/syscall/syscall_ipc.cc is the one bare store,
        // and it seats next_served too.
        Thread* server = nullptr;
    };

#if KICKOS_AMP_NODE
    inline bool endpoint_is_far(Endpoint const* e)
    {
        return e != nullptr and e->far_node != 0;
    }

    // The far node UNBIASED. 0 for a local endpoint too: ask endpoint_is_far first.
    inline uint32_t endpoint_far_node(Endpoint const* e)
    {
        if (not endpoint_is_far(e))
        {
            return 0;
        }
        return static_cast<uint32_t>(e->far_node) - 1u;
    }

    // Hand one far CALL to a thread parked on the endpoint its port is bound to. True where a
    // receiver took it: the call slot is then a record the receiver holds, and it lands the
    // payload out of that slot in its own receive (endpoint_reply_recv), never in the masked
    // service that runs this.
    bool endpoint_far_call_deliver(uint32_t from, uint32_t port, amp::ReplyTag const& tag,
                                   uint32_t badge, uint32_t len, uint32_t slot, Held held);

    // Keep one far send or call that found no receiver parked on the endpoint its port is bound
    // to, in the slot it arrived in, until a receive of that endpoint takes it. False where the
    // endpoint is dead for good, and dispatch_call refuses it.
    bool endpoint_far_hold(uint32_t from, uint32_t port, amp::ReplyTag const& tag,
                           uint32_t badge, uint32_t len, uint32_t slot, Held held);

    // Refuse and give back every far send and call held for `e`, now dead for good.
    void endpoint_far_held_refuse(Endpoint const* e, Held held);

    // Every far send and call held for `from` is held for `to` instead, its order kept. Caller
    // holds IrqLock.
    void endpoint_far_held_move(Endpoint const* from, Endpoint const* to, Held held);

    // Give back every far call held on this node whose caller withdrew it. Run by the doorbell
    // service.
    void endpoint_far_held_withdrawn(Held held);

    // Hand one far reply to whatever local thread `tag` names, and answer whether one took it.
    // `tag` is another node's writing: nothing in it may be spent before this validates it.
    // `from` is the RING the reply arrived on, which the validation tests the caller's own
    // far node against. True hands the caller `hold`, the reply's slot, which it lands and
    // releases in its own call or send; nothing is copied here. `word` is the reply's badge: a
    // REPLY_REFUSED answers -KOS_ECONNREFUSED, a REPLY_FAULTED -KOS_EFAULT and a REPLY_NO_CALLS
    // -KOS_ENOTSUP.
    bool endpoint_far_reply_deliver(uint32_t from, amp::ReplyTag const& tag, uint32_t hold,
                                    uint32_t len, uint32_t word, Held held);

    // This node's threads waiting in a blocking far send or call for a slot of a full lane of a
    // call ring, per node that ring leads to and per lane, and that lane's far tail at the last
    // park or wake pass, which every slot of it given back since has moved.
    struct FarSendWaits
    {
        uint16_t waiting[KICKOS_AMP_NODES][KOS_AMP_RING_SLOTS] = {};
        uint32_t seen[KICKOS_AMP_NODES][KOS_AMP_RING_SLOTS] = {};
        uint32_t ticket = 0;
        // Bit n: node n is stopped for good or was never loaded, and a far send or call to it fails.
        uint32_t stopped = 0;
        // Bit n: node n's parked callers and senders are still to be told.
        uint32_t stop_owed = 0;
        // Bit n: the line that says node n stopped is still to be printed.
        uint32_t stop_unsaid = 0;
        // Bit n: the console refused that line once.
        uint32_t stop_refused = 0;
    };

    // Wake this node's threads waiting in a blocking far send or call for a slot of a lane that
    // slots have come back to since the last pass: per lane, no more than it gave back or has
    // free, the highest priority first and in park order among equals. Each publishes again in
    // its own syscall. Run by the doorbell service.
    void endpoint_far_send_wake(Held held);
    // The same pass, waking at least one waiter of every lane with a free slot: run where a woken
    // waiter has left without taking the slot it was woken for.
    void endpoint_far_send_relay(Held held);
    // Count `t`, parked queue-less as WAIT_EP_FAR_SEND, among the waiters for a slot of lane
    // `lane` of the call ring toward `node`, which was full at far tail `tail`.
    void endpoint_far_send_seat(Thread* t, uint32_t node, uint32_t lane, uint32_t tail);
    // Take `t` out of that count, on any unpark.
    void endpoint_far_send_leave(Thread const* t);
    // `node` was never loaded: it is stopped for good, and node 0 has printed why.
    void endpoint_far_node_absent(uint32_t node);
    // Whether `node` is stopped for good.
    bool endpoint_far_node_stopped(uint32_t node);
    // Fail with -KOS_EPIPE every far call and send parked on a node stopped since the last pass,
    // withdraw the calls it made here that no receiver has taken, its sends staying for one, and raise
    // the watches on that node. Run by the node service after its drain, so a reply already in the
    // ring is delivered.
    void endpoint_far_stopped_abort(Held held);
    // Print the line of each node stopped since the last call, once a node. A line the console
    // refuses is offered again by the next doorbell, or once the console's ring has room for it.
    // Interrupt or kernel init, no lock held.
    void endpoint_far_stopped_say(void);
    // Withdraw the far send or call `t` published, as `t` leaves its WAIT_EP_FAR_REPLY park.
    void endpoint_far_call_withdraw(Thread const* t);

    // Create a LOCAL endpoint, bind `port` to it and install a capability in `c`. Caller holds
    // IrqLock.
    int amp_port_bind_local(Thread* c, uint32_t port, uint32_t* out_cap);

    // Seat this node's CONFIG_KICKOS_AMP_PORTS capabilities into `root`: local for an entry
    // naming this node, far for another. Before root's first instruction and before any other
    // dynamic install into its run. Panics rather than boot a node that could not be seated.
    void amp_ports_seat(Thread* root);
#else
    inline bool endpoint_is_far(Endpoint const*)
    {
        return false;
    }

    inline uint32_t endpoint_far_node(Endpoint const*)
    {
        return 0;
    }

    inline void endpoint_far_send_leave(Thread const*)
    {
    }

    inline void endpoint_far_call_withdraw(Thread const*)
    {
    }

#endif

    // Hand the work waiting on `e` to the receivers parked on it that may take it, each through
    // the take a receive runs, until either runs out: for where receivers parked while they could
    // take nothing. No switch: the highest thread readied, or null, for the caller to reschedule
    // for. Caller holds IrqLock.
    [[nodiscard]] Thread* endpoint_pair_waiting(Endpoint* e, Held held);

    // Endpoint::console, two bits: a sender waits though no holder can serve it, and no receiver
    // takes. SERVED from the start of the task it names to that task's end, ENDED outside it, HELD
    // where that task has ended and the kernel has not the device back, a hand-over to another
    // endpoint included.
    constexpr uint8_t EP_CONSOLE_WAITS = 1;
    constexpr uint8_t EP_CONSOLE_SHUT = 2;
    constexpr uint8_t EP_CONSOLE_NONE = 0;
    constexpr uint8_t EP_CONSOLE_SERVED = EP_CONSOLE_WAITS;
    constexpr uint8_t EP_CONSOLE_ENDED = EP_CONSOLE_SHUT;
    constexpr uint8_t EP_CONSOLE_HELD = EP_CONSOLE_WAITS | EP_CONSOLE_SHUT;

    // Whether a sender or caller waits for a receiver rather than being refused: one holds WAIT
    // or HANDOUT, or it is the published console until its task has ended and the kernel has the
    // device back. False is the endpoint dead for good. always_inline: -Os otherwise emits it out of
    // line on every send and call.
    __attribute__((always_inline)) inline bool endpoint_servable(Endpoint const* e)
    {
        if ((e->console & EP_CONSOLE_WAITS) != 0)
        {
            return true;
        }
        return e->recv_holders != 0 or e->handout_holders != 0;
    }
}

#endif
