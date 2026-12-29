// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// An own-image AMP node's doorbell: a send is the raise alone, and a raise that no cell announces
// still runs the node's payload service.

#include <kickos/arch/arch.h>
#include <kickos/arch/doorbell_protocol.h>

#include <gtest/gtest.h>

#include <vector>

namespace
{
    constexpr uint32_t SELF_BIT = 1u << 0;
    constexpr uint32_t PEER_BIT = 1u << 1;

    std::vector<uint32_t> g_raised;
    uint32_t g_services = 0;

    struct DoorbellOwnImage : public ::testing::Test
    {
        void SetUp() override
        {
            g_raised.clear();
            g_services = 0;
        }
    };
}

extern "C"
{
    void kickos_doorbell_raise(uint32_t cores)
    {
        g_raised.push_back(cores);
    }

    void kickos_amp_node_service(void)
    {
        g_services++;
    }
}

TEST_F(DoorbellOwnImage, a_send_is_one_raise_and_runs_nothing_here)
{
    arch_ipi_send(PEER_BIT);
    EXPECT_EQ(g_raised, std::vector<uint32_t>{PEER_BIT});
    EXPECT_EQ(0u, g_services);
}

// Serviced in place, a send made by the service itself would recurse.
TEST_F(DoorbellOwnImage, a_send_to_its_own_core_is_raised_and_not_serviced_in_place)
{
    arch_ipi_send(SELF_BIT);
    EXPECT_EQ(g_raised, std::vector<uint32_t>{SELF_BIT});
    EXPECT_EQ(0u, g_services);
}

TEST_F(DoorbellOwnImage, every_raise_runs_the_payload_service)
{
    kickos_doorbell_service();
    EXPECT_EQ(1u, g_services);
    kickos_doorbell_service();
    EXPECT_EQ(2u, g_services);
    EXPECT_TRUE(g_raised.empty()) << "the service answered a raise";
}
