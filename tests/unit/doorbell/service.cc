// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The service body answers exactly the requests its snapshot read, and runs the route drain
// between the two: an answer means the line op asked before it has been performed.

#include <kickos/arch/doorbell_protocol.h>

#include <gtest/gtest.h>

#include <stdlib.h>

#include <string>

using namespace kickos::doorbell;

namespace
{
    constexpr uint32_t ME = 1u;
    constexpr uint32_t PEER = 0u;
    std::string g_steps;
    uint32_t g_answer_at_drain = 0;
}

kickos::doorbell::Fenced kickos::doorbell::service_fence(Observed)
{
    g_steps.push_back('F');
    return Fenced();
}

extern "C"
{
    uint64_t arch_clock_now(void)
    {
        return 0u;
    }
    void kickos_doorbell_poll(void)
    {
    }
    void kickos_doorbell_raise(uint32_t)
    {
    }
    [[noreturn]] void kpanic_refuse_unlocked_hex(char const*, unsigned)
    {
        abort();
    }

    void kickos_irq_route_service(void)
    {
        g_steps.push_back('D');
        g_answer_at_drain = g_answer[ME].seq[PEER].load();
        g_request[PEER].seq[ME] = g_request[PEER].seq[ME].load() + 1u; // an ask this drain misses
    }
}

TEST(DoorbellService, DrainsBetweenTheSnapshotAndTheAnswer)
{
    g_request[PEER].seq[ME] = 1u;
    kickos_doorbell_service();
    EXPECT_EQ(g_steps, "FD");
    EXPECT_EQ(g_answer_at_drain, 0u) << "answered before the drain ran";
    EXPECT_EQ(g_answer[ME].seq[PEER].load(), 1u) << "answered an ask raised behind the snapshot";
}
