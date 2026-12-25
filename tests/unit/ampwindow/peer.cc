// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A shared image runs ONE kernel, on node 0, and every other node only services its doorbell:
// it never runs window_init or calls_open. Its own executable, because window.cc's fixture
// seats every node and an arm run after it would no longer see a node in that state.

#include "amp_seam.h"

#include <kickos/ampwindow.h>
#include <kickos/irqlock.h>

#include <gtest/gtest.h>

namespace
{
    namespace amp = kickos::amp;
    namespace fix = kickos::ampfix;

    constexpr uint32_t NODE_KERNEL = 0;
    constexpr uint32_t NODE_PEER = 3;
    // Minted on NODE_PEER by the posture's port list, and bound by nothing.
    constexpr uint32_t PORT_PEER = 2u;
    constexpr amp::ReplyTag TAG_CARRIED = {0x11112222u, 0x33334444u};
    constexpr uint32_t BADGE_CARRIED = 0x5A5A0001u;

    TEST(AmpWindowPeer, a_node_that_runs_no_kernel_refuses_a_call_to_a_port_it_never_binds)
    {
        fix::g_node = NODE_KERNEL;
        amp::window_init();
        amp::calls_open();

        amp::Ring const& answer = amp::ring_for(amp::Class::REPLY, NODE_KERNEL, NODE_PEER);
        uint32_t const answered = answer.head.v[0].load();
        uint32_t const took = amp::counts(NODE_PEER).of[KOS_AMP_COUNT_TOOK];
        uint8_t const payload[2] = {0x51u, 0x52u};
        ASSERT_EQ(amp::Sent::OK,
                  amp::send(NODE_PEER, PORT_PEER, TAG_CARRIED, BADGE_CARRIED, payload, 2u));

        fix::g_node = NODE_PEER;
        amp::node_service(kickos::IrqLock());
        fix::g_node = NODE_KERNEL;

        EXPECT_EQ(took + 1u, amp::counts(NODE_PEER).of[KOS_AMP_COUNT_TOOK]) << "the call was left unread";
        ASSERT_EQ(answered + 1u, answer.head.v[0].load()) << "the call was never answered";
        amp::Slot const& s = answer.slot[answered % amp::RING_SLOTS];
        EXPECT_EQ(amp::REPLY_REFUSED, s.badge);
        EXPECT_EQ(TAG_CARRIED.seq, s.tag.seq);
    }
}
