// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The staging of a hosted driver over the REAL system/init/compose/driver_task.cc and a table
// written by hand: each window is seated at the place its grant states, and the instance names
// the first window grant's place. The kos_* names below answer the staging.

#include <kickos/board_config.h>
#include <kickos/sys.h>
#include <kickos/sys/driver_service.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/table.h>
#include <kickos/sys/task_enter.h>

#include <gtest/gtest.h>

#include <stddef.h>
#include <string.h>

extern "C" void kickos_driver_hosted(kos_task_args const* args);

namespace
{
    constexpr uint64_t FIRST_BASE = 0x40001000u;
    constexpr uint64_t SECOND_BASE = 0x40002000u;
    constexpr char STRINGS[] = "host\0drv\0/raw/a\0/raw/b";
    constexpr uint32_t NAME_HOST = 0u;
    constexpr uint32_t NAME_DRV = 5u;
    constexpr uint32_t PATH_A = 9u;
    constexpr uint32_t PATH_B = 16u;

    // The table as the tool lays it out: the arrays follow the header with no gap.
    struct Image
    {
        kos_table_header header;
        kos_table_task task[2];
        kos_table_grant grant[2];
        char strings[sizeof(STRINGS)];
    };
    Image g_image;

    struct Seen
    {
        uint32_t starts;
        uint16_t window;
        char const* device;
        uint8_t window_count;
        kos_window windows[KICKOS_MAX_THREAD_WINDOWS];
    };
    Seen g_seen;

    struct Exit
    {
        int code;
    };

    int start(struct kos_driver_instance* in)
    {
        g_seen.starts++;
        g_seen.window = in->window;
        g_seen.device = in->device;
        g_seen.window_count = in->window_count;
        for (uint8_t i = 0; i < in->window_count; i++)
        {
            g_seen.windows[i] = in->windows[i];
        }
        return 0;
    }

    kos_table_grant window_grant(uint32_t path, uint16_t place, uint64_t base)
    {
        kos_table_grant g = {};
        g.kind = KOS_GRANT_WINDOW;
        g.cap_slot = KOS_TABLE_NONE;
        g.name = path;
        g.path = path;
        g.window = place;
        g.base = base;
        g.size = 0x100u;
        return g;
    }

    class HostedStage : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            g_image = {};
            g_seen = {};
            g_image.header.task_count = 2;
            g_image.header.grant_count = 2;
            g_image.task[0].name = NAME_HOST;
            g_image.task[0].host = KOS_TABLE_NONE;
            g_image.task[1].name = NAME_DRV;
            g_image.task[1].entry.driver = start;
            g_image.task[1].flags = KOS_TABLE_TASK_HOSTED;
            g_image.task[1].host = 0;
            g_image.task[1].first_grant = 0;
            g_image.task[1].grant_count = 2;
            // The first window role is placed after the second.
            g_image.grant[0] = window_grant(PATH_A, 1, FIRST_BASE);
            g_image.grant[1] = window_grant(PATH_B, 0, SECOND_BASE);
            memcpy(g_image.strings, STRINGS, sizeof(STRINGS));
        }

        void run()
        {
            kos_task_args args = {};
            args.decl = 0;
            kickos_driver_hosted(&args);
        }
    };

    TEST_F(HostedStage, each_window_is_seated_at_the_place_its_grant_states)
    {
        run();
        ASSERT_EQ(g_seen.starts, 1u);
        EXPECT_EQ(g_seen.window, 1u) << "the instance names the first window role's place";
        EXPECT_STREQ(g_seen.device, "/raw/a");
        ASSERT_EQ(g_seen.window_count, 2u);
        EXPECT_EQ(g_seen.windows[1].base, FIRST_BASE);
        EXPECT_EQ(g_seen.windows[0].base, SECOND_BASE);
        EXPECT_EQ(g_seen.windows[1].kind, KOS_WINDOW_DEVICE);
        EXPECT_EQ(g_seen.windows[1].size, 0x100u);
    }

}

extern "C"
{
    struct kos_table_header const* const kickos_table = &g_image.header;

    int32_t kos_send(kos_cap_t, void const*, size_t, kos_monotonic_t)
    {
        return 0;
    }

    int kos_handle_close(kos_cap_t)
    {
        return 0;
    }

    int kos_notify_create(kos_cap_t*)
    {
        return -KOS_ENOSYS;
    }

    int kos_notify_badge(kos_cap_t, uint32_t, kos_cap_t*)
    {
        return -KOS_ENOSYS;
    }

    int kos_irq_claim(int, uint32_t, kos_cap_t*)
    {
        return -KOS_ENOSYS;
    }

    int kos_watch(enum kos_watch_kind, uint32_t, uintptr_t, kos_cap_t, uintptr_t, kos_cap_t*)
    {
        return -KOS_ENOSYS;
    }

    int64_t kickos_monotonic_now(void)
    {
        return 0;
    }

    int32_t kos_kconsole_write(void const*, size_t len, uint32_t)
    {
        return static_cast<int32_t>(len);
    }

    void kos_panic(char const*)
    {
        throw Exit{-1};
    }

    void kos_exit(int code)
    {
        throw Exit{code};
    }
}
