// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The driver witness's serve loop (tests/integration/driver_witness/serve.h) against a caller whose timed call
// expires after its request is taken: the reply answers -KOS_ESRCH, which ends that one call and
// not the driver, so the instance still answers SERVED calls, counted 1 to SERVED.

#include "../../integration/driver_witness/serve.h"

#include <kickos/sys/errno.h>

#include <gtest/gtest.h>

#include <stdint.h>

namespace
{
    constexpr kos_reply_t REPLY_TO = 40u;

    // How many replies answer -KOS_ESRCH before the callers wait for theirs.
    uint32_t g_gone = 0u;
    // How many plain sends come before the calls.
    uint32_t g_sends = 0u;
    uint32_t g_answered[16] = {};
    uint32_t g_answer_count = 0u;
    uint32_t g_receives = 0u;
}

extern "C"
{
    int kos_find_served(char const* path, kos_cap_t* out)
    {
        EXPECT_STREQ(path, "/svc/thing");
        *out = 7u;
        return 0;
    }

    int kos_reply_recv(kos_reply_t, void*, uintptr_t, struct kos_reply_recv_opts* opts)
    {
        g_receives++;
        if (g_receives > 32u)
        {
            return -KOS_EBADF;
        }
        opts->info.reply_to = REPLY_TO;
        if (g_sends != 0u)
        {
            g_sends--;
            opts->info.reply_to = KOS_REPLY_NONE;
        }
        return 0;
    }

    int kos_reply(kos_reply_t reply_to, void const* buf, size_t len)
    {
        EXPECT_EQ(reply_to, REPLY_TO);
        EXPECT_EQ(len, sizeof(uint32_t));
        if (g_gone != 0u)
        {
            g_gone--;
            return -KOS_ESRCH;
        }
        if (g_answer_count < 16u)
        {
            g_answered[g_answer_count] = *static_cast<uint32_t const*>(buf);
        }
        g_answer_count++;
        return 0;
    }
}

namespace
{
    TEST(DriverWitnessServe, a_caller_gone_before_its_reply_does_not_end_the_instance)
    {
        g_gone = 2u;
        EXPECT_EQ(driver_witness::serve("/svc/thing"), 0);
        ASSERT_EQ(g_answer_count, driver_witness::SERVED);
        for (uint32_t i = 0; i < driver_witness::SERVED; i++)
        {
            EXPECT_EQ(g_answered[i], i + 1u);
        }
        EXPECT_EQ(g_receives, driver_witness::SERVED + 2u);
    }

    TEST(DriverWitnessServe, a_plain_send_is_neither_answered_nor_counted)
    {
        g_receives = 0u;
        g_answer_count = 0u;
        g_sends = 2u;
        EXPECT_EQ(driver_witness::serve("/svc/thing"), 0);
        EXPECT_EQ(g_answer_count, driver_witness::SERVED);
        EXPECT_EQ(g_receives, driver_witness::SERVED + 2u);
    }
}
