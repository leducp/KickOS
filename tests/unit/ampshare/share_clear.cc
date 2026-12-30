// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Node 0's clear of an uncached window, both parts, over the real arch_amp_shared_zero and
// kernel/amp/ampshare.cc. The seam's cache holds one dirty line per line of the window, as a loader
// may leave them, and a dirty line lands in memory when it is cleaned or, at the latest, after the
// clear.

#include <kickos/ampshare.h>
#include <kickos/arch/amp_shared.h>

#include <amp_partition.ld.h>

#include <gtest/gtest.h>

#include <stddef.h>
#include <stdint.h>
#include <string.h>

static_assert(KICKOS_AMP_SHARE, "this gate's posture states a share");
static_assert(KICKOS_AMP_WINDOW_UNCACHED, "this gate's posture states an uncached window");

namespace
{
    constexpr size_t LINE = 64u;
    constexpr size_t LINES = KICKOS_AMP_SHARED_SIZE / LINE;
    constexpr unsigned char STALE = 0x5Au;
    bool g_dirty[LINES];
}

extern "C"
{
    // The link puts __kickos_amp_shared_end inside it, at the end of the kernel's objects.
    alignas(64) unsigned char __kickos_amp_shared_start[KICKOS_AMP_SHARED_SIZE];

    void* kmemset(void* dst, int c, size_t n) { return memset(dst, c, n); }

    void arch_dcache_invalidate(void* addr, size_t bytes)
    {
        size_t const at = static_cast<size_t>(static_cast<unsigned char*>(addr) - __kickos_amp_shared_start);
        for (size_t line = at / LINE; line * LINE < at + bytes; line++)
        {
            if (g_dirty[line])
            {
                memset(__kickos_amp_shared_start + line * LINE, STALE, LINE);
            }
            g_dirty[line] = false;
        }
    }
}

namespace
{
    // What memory holds once every line still in the cache has been written back.
    size_t stale_bytes(size_t from, size_t to)
    {
        arch_dcache_invalidate(__kickos_amp_shared_start + from, to - from);
        size_t n = 0;
        for (size_t i = from; i < to; i++)
        {
            if (__kickos_amp_shared_start[i] != 0)
            {
                n++;
            }
        }
        return n;
    }

    class AmpWindowClear : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            memset(__kickos_amp_shared_start, STALE, KICKOS_AMP_SHARED_SIZE);
            memset(g_dirty, 1, sizeof(g_dirty));
        }
    };

    TEST_F(AmpWindowClear, no_line_from_before_the_kernel_lands_on_its_own_objects)
    {
        size_t const end = static_cast<size_t>(__kickos_amp_shared_end - __kickos_amp_shared_start);
        ASSERT_GT(end, LINE);
        arch_amp_shared_zero();
        EXPECT_EQ(stale_bytes(0, end), 0u);
    }

    TEST_F(AmpWindowClear, no_line_from_before_the_kernel_lands_on_the_tasks_share)
    {
        kickos::amp_share_clear();
        EXPECT_EQ(stale_bytes(KICKOS_AMP_KERNEL_SHARED_SIZE, KICKOS_AMP_SHARED_SIZE), 0u);
    }
}
