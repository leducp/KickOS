// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The WHOLE seam between kernel/amp/ampwindow.cc and the rest of the image, re-derived with
//
//   nm --undefined-only <the object> | comm -23 - <its defined symbols>
//
// which is arch_cpu_id, arch_ipi_send, arch_ipi_fence, endpoint_far_call_deliver,
// endpoint_far_hold, endpoint_far_reply_deliver, endpoint_far_send_wake,
// endpoint_far_node_absent, endpoint_far_node_stopped, endpoint_far_stopped_abort, endpoint_far_stopped_say and
// kickos_amp_node_stopped at four nodes;
// kmemcpy folds to memcpy where no address space is enforced. One thread of execution runs the
// arms, so the doorbell only records: servicing it here would take a call an arm has not yet
// inspected.

#include "amp_seam.h"

#include <gtest/gtest.h>

#include <kickos/ampwindow.h>
#include <kickos/irqlock.h>
#include <kickos/arch/arch.h>

static_assert(KICKOS_AMP_NODE,
              "this seam answers the AMP arm of the window; below it the whole translation "
              "unit compiles to nothing and no arm here is expressible");

namespace kickos
{
    namespace ampfix
    {
        uint32_t g_node = 0;
        uint32_t g_mask_depth = 0;
        uint32_t g_unmasked_ids = 0;
        uint32_t g_init_unmasked = 0;
        uint32_t g_sends = 0;
        uint32_t g_sent_mask = 0;
        void (*g_on_raise)() = nullptr;
        bool g_deliver_answers = false;
        bool g_deliver_echoes = false;
        uint32_t g_hold_port = amp::PORT_MAX;
        uint32_t g_held[HELD_MAX] = {};
        uint32_t g_held_count = 0;
        uint32_t g_replies = 0;
        bool g_reply_answer = false;
        uint32_t g_reply_from = 0;
        uint32_t g_reply_thread = 0;
        uint32_t g_reply_seq = 0;
        uint32_t g_reply_len = 0;
        bool g_reply_refused = false;
        uint8_t g_reply_first = 0;
        uint32_t g_reply_hold = 0;
        uint32_t g_stopped = 0;
        uint32_t g_absent = 0;
        uint32_t g_replies_at_stop = 0;
        uint32_t g_says = 0;

        void reset()
        {
            for (uint32_t i = 0; i < g_held_count; i++)
            {
                amp::inbound_forget(g_held[i]);
            }
            // THE WINDOW AND THE MINT LIVE IN THE REAL ampwindow.cc, so this reseats those:
            // an arm that left a slot outstanding would hand it to the next, whose verdict
            // would then depend on the order GoogleTest ran them in.
            for (unsigned cls = 0; cls < static_cast<unsigned>(amp::Class::CLASS_MAX); cls++)
            {
              for (uint32_t to = 0; to < amp::NODE_MAX; to++)
              {
                for (uint32_t from = 0; from < amp::NODE_MAX; from++)
                {
                    if (from == to)
                    {
                        continue;
                    }
                    amp::Ring& r = amp::ring_for(static_cast<amp::Class>(cls), to, from);
                    for (uint32_t lane = 0; lane < amp::LANE_MAX; lane++)
                    {
                        r.head.v[lane].store(0u);
                        r.tail.v[lane].store(0u);
                    }
                    r.head.stopped.store(0u);
                    for (uint32_t i = 0; i < amp::RING_SLOTS; i++)
                    {
                        r.slot[i].len.store(0u);
                        r.slot[i].port.store(amp::PORT_MAX);
                        r.slot[i].tag = amp::ReplyTag{};
                        r.slot[i].badge = 0u;
                        r.slot[i].withdrawn.store(0u);
                        for (uint32_t b = 0; b < amp::SLOT_BYTES; b++)
                        {
                            r.slot[i].payload[b] = 0u;
                        }
                    }
                }
              }
            }
            // ONCE PER NODE IDENTITY: window_init seats THIS node's own rows and no other's,
            // and the arms below consume at more than one.
            uint32_t const unmasked = g_unmasked_ids;
            for (uint32_t n = 0; n < amp::NODE_MAX; n++)
            {
                g_node = n;
                amp::window_init();
                amp::calls_open();
            }
            g_init_unmasked = g_unmasked_ids - unmasked;
            g_node = 0;
            g_sends = 0;
            g_sent_mask = 0;
            g_on_raise = nullptr;
            g_deliver_answers = false;
            g_deliver_echoes = false;
            g_hold_port = amp::PORT_MAX;
            g_held_count = 0;
            g_replies = 0;
            g_reply_answer = false;
            g_reply_from = 0;
            g_reply_thread = 0;
            g_reply_seq = 0;
            g_reply_len = 0;
            g_reply_refused = false;
            g_reply_first = 0;
            g_reply_hold = 0;
            g_stopped = 0;
            g_absent = 0;
            g_replies_at_stop = 0;
            g_says = 0;
        }
    }

    // No endpoint layer here: unless an arm asks for the answer, this refuses as an unbound
    // port does.
    bool endpoint_far_call_deliver(uint32_t from, uint32_t, amp::ReplyTag const& tag,
                                   uint32_t badge, uint32_t len, uint32_t slot, Held)
    {
        if (not ampfix::g_deliver_answers and not ampfix::g_deliver_echoes)
        {
            return false;
        }
        uint32_t const record = amp::inbound_seat(from, slot, tag, badge);
        if (record == amp::FAR_RECORD_NONE)
        {
            return false;
        }
        if (ampfix::g_deliver_echoes)
        {
            amp::inbound_reply(record, amp::hold_payload(record), len);
        }
        else
        {
            amp::inbound_reply(record, nullptr, 0u);
        }
        return true;
    }

    bool endpoint_far_hold(uint32_t from, uint32_t port, amp::ReplyTag const& tag,
                           uint32_t badge, uint32_t, uint32_t slot, Held)
    {
        if (port != ampfix::g_hold_port or ampfix::g_held_count == ampfix::HELD_MAX)
        {
            return false;
        }
        uint32_t const record = amp::inbound_seat(from, slot, tag, badge);
        if (record == amp::FAR_RECORD_NONE)
        {
            return false;
        }
        ampfix::g_held[ampfix::g_held_count] = record;
        ampfix::g_held_count++;
        return true;
    }

    void endpoint_far_send_wake(Held)
    {
    }

    void endpoint_far_held_withdrawn(Held)
    {
    }

    void endpoint_far_node_absent(uint32_t node)
    {
        ampfix::g_absent |= 1u << node;
    }

    bool endpoint_far_node_stopped(uint32_t node)
    {
        return (ampfix::g_stopped & (1u << node)) != 0u;
    }

    void endpoint_far_stopped_abort(Held)
    {
    }

    void endpoint_far_stopped_say(void)
    {
        EXPECT_EQ(0u, ampfix::g_mask_depth) << "the line of a stopped node is printed under the lock";
        ampfix::g_says++;
    }

    // A caller that takes the reply HOLDS it: releasing it is the arm's, as landing it is a
    // resumed caller's.
    bool endpoint_far_reply_deliver(uint32_t from, amp::ReplyTag const& tag, uint32_t hold,
                                    uint32_t len, uint32_t word, Held)
    {
        ampfix::g_replies++;
        ampfix::g_reply_from = from;
        ampfix::g_reply_thread = tag.thread;
        ampfix::g_reply_seq = tag.seq;
        ampfix::g_reply_len = len;
        ampfix::g_reply_refused = word == amp::REPLY_REFUSED;
        ampfix::g_reply_first = 0;
        if (len != 0)
        {
            ampfix::g_reply_first = static_cast<uint8_t const*>(amp::hold_payload(hold))[0];
        }
        if (ampfix::g_reply_answer)
        {
            ampfix::g_reply_hold = hold;
        }
        return ampfix::g_reply_answer;
    }
}

extern "C"
{

void kickos_amp_node_stopped(uint32_t node)
{
    kickos::ampfix::g_stopped |= 1u << node;
    kickos::ampfix::g_replies_at_stop = kickos::ampfix::g_replies;
}

#if KICKOS_NUM_CORES > 1
uint32_t arch_cpu_id(void)
{
    if (kickos::ampfix::g_mask_depth == 0)
    {
        kickos::ampfix::g_unmasked_ids++;
    }
    return kickos::ampfix::g_node;
}

void arch_ipi_send(uint32_t cores)
{
    if (kickos::ampfix::g_on_raise != nullptr)
    {
        kickos::ampfix::g_on_raise();
    }
    kickos::ampfix::g_sends++;
    kickos::ampfix::g_sent_mask |= cores;
}

// The host fixture runs one thread, so the pairing this orders has no second side here.
void arch_ipi_fence(void)
{
}
#endif

arch_irq_state_t arch_irq_save(void)
{
    arch_irq_state_t const prior = kickos::ampfix::g_mask_depth;
    kickos::ampfix::g_mask_depth++;
    return prior;
}

void arch_irq_restore(arch_irq_state_t state)
{
    kickos::ampfix::g_mask_depth = static_cast<uint32_t>(state);
}

}
