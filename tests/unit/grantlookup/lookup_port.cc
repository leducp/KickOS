// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The use of a path another node serves, over a table written by hand: one task serves /amp/0 and uses
// /amp/1, the other holds neither and watches the first, then AMP node 1.

#include "lookup_seam.h"

#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <gtest/gtest.h>

namespace
{
    constexpr kos_cap_t CAP0 = KOS_SPAWN_DELEGATED_CAP0;

    struct alignas(8) Table
    {
        kos_table_header header;
        kos_table_task task[2];
        kos_table_grant grant[2];
        kos_table_ref ref[2];
        char strings[40];
    };

    constexpr char STRINGS[] = "app\0other\0/amp/0\0/amp/1\0/amp/node1";
    constexpr uint32_t OTHER = 4u;
    constexpr uint32_t SERVED = 10u;
    constexpr uint32_t USED = 17u;
    constexpr uint32_t NODE = 24u;

    Table table_of()
    {
        Table t = {};
        t.header.task_count = 2u;
        t.header.grant_count = 2u;
        t.header.ref_count = 2u;
        t.header.strings_size = sizeof(STRINGS);
        t.task[0].grant_count = 2u;
        t.task[1].name = OTHER;
        t.task[1].first_grant = 2u;
        t.task[1].watch_count = 2u;
        t.ref[1].name = NODE;
        t.ref[1].task = KOS_TABLE_NONE;
        t.ref[1].node = 1u;
        for (uint32_t i = 0u; i < 2u; i++)
        {
            t.grant[i].kind = KOS_GRANT_PORT;
            t.grant[i].cap_slot = static_cast<uint16_t>(CAP0 + i);
        }
        t.grant[0].flags = KOS_CAP_WAIT;
        t.grant[0].name = SERVED;
        t.grant[1].flags = KOS_CAP_SIGNAL;
        t.grant[1].name = USED;
        for (uint32_t i = 0u; i < sizeof(STRINGS); i++)
        {
            t.strings[i] = STRINGS[i];
        }
        return t;
    }

    Table const g_table = table_of();
}

extern "C" struct kos_table_header const* const kickos_table = &g_table.header;

TEST(LookupPort, a_port_the_task_may_signal_is_a_use)
{
    EXPECT_EQ(seam::served_endpoint(seam::task("app"), "/amp/1"), static_cast<int32_t>(CAP0 + 1u));
    EXPECT_EQ(seam::served_endpoint(seam::task("other"), "/amp/1"), -KOS_EACCES);
}

TEST(LookupPort, a_port_the_task_serves_is_none)
{
    EXPECT_EQ(seam::served_endpoint(seam::task("app"), "/amp/0"), -KOS_EACCES);
    EXPECT_EQ(seam::served_endpoint(seam::task("app"), "/amp/2"), -KOS_ENOENT);
}

TEST(LookupPort, a_watched_node_is_a_bit_and_no_task)
{
    EXPECT_EQ(seam::grant_watch(seam::task("other"), "/amp/node1"), 1u << 1);
    EXPECT_EQ(seam::grant_watch(seam::task("other"), "/amp/node2"), 0u);
    EXPECT_EQ(seam::grant_watch(seam::task("app"), "/amp/node1"), 0u);

    struct kos_task_status status = {};
    status.deaths = 7u;
    EXPECT_EQ(seam::task_status(seam::task("other"), 1u, &status), -KOS_ENOTSUP);
    EXPECT_EQ(status.deaths, 7u);
    EXPECT_EQ(seam::task_status(seam::task("other"), 2u, &status), -KOS_EINVAL);
}
