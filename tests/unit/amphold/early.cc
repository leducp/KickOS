// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A doorbell an own image takes before window_init, its interrupts being live from reset. Its own
// executable: every other arm of this directory has seated the node.

#include <kickos/ampwindow.h>
#include <kickos/arch/arch.h>

#include <gtest/gtest.h>

namespace
{
    namespace amp = kickos::amp;

    constexpr uint32_t ME = 0;
    constexpr uint32_t PEER = 1;
    constexpr uint32_t PORT_SERVED = 2;
    constexpr amp::Lane SERVED = amp::lane_of(amp::Class::CALL, ME, PORT_SERVED);

    TEST(AmpEarly, a_call_that_rings_before_the_window_is_seated_waits_for_the_ports)
    {
        amp::Ring& calls = amp::ring_for(amp::Class::CALL, ME, PEER);
        amp::Ring const& answers = amp::ring_for(amp::Class::REPLY, PEER, ME);
        amp::Slot& s = calls.slot[SERVED.base];
        s.port.store(PORT_SERVED);
        s.len.store(0u);
        calls.head.v[SERVED.index].store(1u);

        kickos_amp_node_service();
        EXPECT_EQ(0u, calls.tail.v[SERVED.index].load()) << "the call was taken";
        EXPECT_EQ(0u, answers.head.v[0].load()) << "the call was refused";

        amp::window_init();
        EXPECT_EQ(0u, answers.head.v[0].load()) << "the call was refused as the window was seated";
        amp::calls_open();
        EXPECT_EQ(1u, answers.head.v[0].load()) << "the call was never served";
    }
}
