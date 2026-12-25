// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The kernel's frame pool over a host array: a run for a user stack hands over nothing a previous
// holder wrote.

#include <kickos/arch/arch.h>
#include <kickos/frame_pool.h>

#include <gtest/gtest.h>

#include <cstring>

namespace
{
    constexpr size_t GRANULE = 4096;
    constexpr size_t FRAMES = 16;
    alignas(GRANULE) unsigned char g_pool[FRAMES * GRANULE];
}

// The pool's kernel view is its physical address here.
__asm__(".globl __kickos_frame_pool_delta\n.set __kickos_frame_pool_delta, 0\n");

extern "C"
{
    void arch_frame_pool_bounds(uintptr_t* base, uintptr_t* top)
    {
        *base = reinterpret_cast<uintptr_t>(g_pool);
        *top = *base + sizeof(g_pool);
    }

    size_t arch_aspace_granule(void)
    {
        return GRANULE;
    }

    arch_irq_state_t arch_irq_save(void)
    {
        return 0;
    }

    void arch_irq_restore(arch_irq_state_t)
    {
    }

    void* kmemset(void* dst, int value, size_t n)
    {
        return memset(dst, value, n);
    }
}

TEST(FramePool, a_run_for_a_user_stack_is_clear_in_every_frame)
{
    constexpr size_t PAGES = 3;
    ASSERT_TRUE(kickos::frame_pool_init());
    arch_phys_addr_t const first = kickos::frame_pool_alloc_user_run(PAGES);
    ASSERT_NE(first, 0u);
    memset(kickos::frame_pool_alias(first), 0xA5, PAGES * GRANULE);
    kickos::frame_pool_free_run(first, PAGES);

    arch_phys_addr_t const again = kickos::frame_pool_alloc_user_run(PAGES);
    ASSERT_EQ(again, first) << "the run is not the one written, so it shows nothing";
    unsigned char const* const bytes
        = static_cast<unsigned char const*>(kickos::frame_pool_alias(again));
    for (size_t i = 0; i < PAGES * GRANULE; i++)
    {
        ASSERT_EQ(bytes[i], 0u) << "frame " << i / GRANULE;
    }
}
