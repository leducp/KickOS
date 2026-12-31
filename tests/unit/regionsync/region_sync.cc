// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A region chip's seats of a block, over the real seat code: a self-grant (task_self_grant), a
// task's window (task_window_seat) and a new thread's stack (thread_create), each syncing the block
// through grant_sync and the arena's ownership record of what a non-cacheable region left owed. And
// the refusals: a cacheable stack over a block a task holds non-cacheable, a block that a stack
// lies in taken non-cacheable, and a boot thread's stack its task may not write.

#include <kickos/aspace.h>
#include <kickos/domain.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/ramown.h>
#include <kickos/sync.h>
#include <kickos/task.h>
#include <kickos/thread.h>

#include <gtest/gtest.h>

#include "region_seam.h"

#include <stddef.h>
#include <stdint.h>
#include "ram_seam.h"

#if not KICKOS_ARCH_ARENA_DCACHE or KICKOS_HAVE_ASPACE
#error "this gate compiles the region seats with a data cache over the arena"
#endif

namespace
{
    constexpr size_t BLOCK = 0x400u;
    constexpr uint32_t RW = ARCH_MPU_R | ARCH_MPU_W;
    constexpr uint32_t RW_NC = RW | ARCH_MPU_NOCACHE;

    // The arena, bump-allocated and never reset: the ownership table has no reset either, so
    // each case takes blocks no earlier case named.
    alignas(BLOCK) unsigned char g_arena[32 * BLOCK];
    size_t g_arena_used = 0;

    // The ranges arch_dcache_invalidate was handed, in order.
    struct Op
    {
        uintptr_t base;
        size_t size;
    };
    Op g_ops[16];
    size_t g_op_count = 0;

    kickos::Domain g_domain;
    kickos::Task g_task;
    uintptr_t g_reach_lost = 0;
}

RegionSeam g_region_seam = {.ram_base = reinterpret_cast<uintptr_t>(g_arena),
                            .ram_size = sizeof(g_arena),
                            .pow2 = 1,
                            .nocache = ARCH_MPU_NOCACHE_PROGRAMMED};

extern "C"
{
    void arch_dcache_invalidate(void* p, size_t n)
    {
        if (g_op_count < 16)
        {
            g_ops[g_op_count] = {reinterpret_cast<uintptr_t>(p), n};
        }
        g_op_count++;
    }

    void* arch_ram_alloc(size_t size)
    {
        if (g_arena_used + size > sizeof(g_arena))
        {
            return nullptr;
        }
        void* const p = &g_arena[g_arena_used];
        g_arena_used += size;
        return p;
    }

    uint32_t arch_mpu_encode(struct arch_mpu_region const*, size_t n, struct arch_mpu_encoded* out)
    {
        out->seated = 0xFFFFFFFFu;
        if (n < 32u)
        {
            out->seated = (1u << n) - 1u;
        }
        return out->seated;
    }

    void arch_mpu_encode_stack(uintptr_t base, size_t size, struct arch_mpu_slot* out)
    {
        out->base = base;
        out->size = size;
    }

    void arch_mpu_apply(struct arch_mpu_region const*, size_t, struct arch_mpu_encoded const*,
                        struct arch_mpu_slot const*)
    {
    }

    arch_irq_state_t arch_irq_save(void)
    {
        return arch_irq_state_t{};
    }

    void arch_irq_restore(arch_irq_state_t)
    {
    }

    void arch_mpu_apply_now(struct arch_mpu_region const*, size_t,
                            struct arch_mpu_encoded const*, struct arch_mpu_slot const*)
    {
    }

    size_t arch_domain_static_regions(struct arch_mpu_region*, size_t, size_t)
    {
        return 0;
    }

    void arch_context_init(struct arch_context*, void (*)(void*), void*, void*, size_t, int) {}

#if defined(KICKOS_TELEMETRY) && KICKOS_TELEMETRY
    void arch_trace_stamp_id(struct arch_context*, uint16_t) {}
#endif
}

namespace kickos
{
    constinit MpuSet const task_no_regions;

    void word_reach_lost(Task const*, uintptr_t base, size_t, Held)
    {
        g_reach_lost = base;
    }

    kos_task_t task_handle(Task const* t)
    {
        return static_cast<kos_task_t>(reinterpret_cast<uintptr_t>(t) & 0xFFFFu);
    }

    Task* task_for(uint32_t, int*)
    {
        return nullptr;
    }

    void task_ref(Task*) {}

    void task_member_join(Task* t, Thread* th, int)
    {
        th->task = t;
    }

    size_t task_image(Task const*)
    {
        return 0;
    }

    void image_thread_return_select(size_t)
    {
    }

    Domain* task_domain(Task const*)
    {
        return &g_domain;
    }

    Domain* domain_kernel(void)
    {
        return nullptr;
    }

    size_t domain_region_count(Domain const*)
    {
        return 0;
    }

    arch_mpu_region const* domain_region_at(Domain const*, size_t)
    {
        return nullptr;
    }
}

namespace
{
    kickos::Task* task()
    {
        return &g_task;
    }

    int self_grant(kickos::Thread* t, uintptr_t base, uint32_t attr)
    {
        kickos::IrqLock lock;
        return kickos::task_self_grant(t, base, BLOCK, attr, lock);
    }

    class RegionSync : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            g_op_count = 0;
            g_reach_lost = 0;
            blk_[0] = take();
            blk_[1] = take();
            g_task.set.clear();
            g_task.members = kickos::HeadList{};
            t_.task = task();
            g_task.members.push(&t_.member);
            t_.state.to<kickos::ThreadState::RUNNING>();
        }

        uintptr_t take()
        {
            void* const p = kickos::ram_owner_take(task(), BLOCK);
            EXPECT_NE(p, nullptr);
            return reinterpret_cast<uintptr_t>(p);
        }

        size_t synced()
        {
            size_t const n = g_op_count;
            g_op_count = 0;
            return n;
        }

        static void seat_window(uintptr_t base, uint8_t flags, uint8_t place)
        {
            kos_window const w = {reinterpret_cast<void*>(base), BLOCK, 0u, KOS_WINDOW_MEMORY, flags};
            kickos::task_window_seat(task(), w, place);
        }

        uintptr_t blk_[2] = {};
        kickos::Thread t_{};
    };

    void entry(void*) {}

    void create(kickos::Thread* child, uintptr_t stack)
    {
        kickos::ThreadAttr attr;
        attr.task = task();
        kickos::thread_create(child, entry, nullptr, reinterpret_cast<void*>(stack), BLOCK, attr);
    }

    TEST_F(RegionSync, a_self_grant_pays_and_leaves_the_debt_by_type)
    {
        EXPECT_EQ(self_grant(&t_, blk_[0], RW_NC), 0);
        EXPECT_EQ(synced(), 1u);
        EXPECT_TRUE(kickos::ram_owner_sync_owed(blk_[0], BLOCK));
        EXPECT_EQ(self_grant(&t_, blk_[0], RW), 0);
        EXPECT_EQ(synced(), 1u);
        EXPECT_FALSE(kickos::ram_owner_sync_owed(blk_[0], BLOCK));
        EXPECT_EQ(self_grant(&t_, blk_[1], RW), 0);
        EXPECT_EQ(synced(), 0u);
    }

    TEST_F(RegionSync, a_cacheable_self_grant_over_an_owed_block_pays_it_once)
    {
        kickos::ram_owner_set_sync_owed(blk_[1], BLOCK, true);
        EXPECT_EQ(self_grant(&t_, blk_[1], RW), 0);
        EXPECT_EQ(synced(), 1u);
        EXPECT_FALSE(kickos::ram_owner_sync_owed(blk_[1], BLOCK));
    }

    // A word in a non-cacheable block cannot be waited on.
    TEST_F(RegionSync, only_a_non_cacheable_self_grant_ends_the_waits_in_its_block)
    {
        EXPECT_EQ(self_grant(&t_, blk_[1], RW), 0);
        EXPECT_EQ(g_reach_lost, 0u);
        EXPECT_EQ(self_grant(&t_, blk_[1], RW_NC), 0);
        EXPECT_EQ(g_reach_lost, blk_[1]);
    }

    TEST_F(RegionSync, a_self_grant_of_a_full_set_changes_nothing)
    {
        for (uintptr_t k = 0; k < kickos::KICKOS_TASK_REGIONS; k++)
        {
            ASSERT_TRUE(g_task.set.add(0x1000u + k * BLOCK, BLOCK, RW));
        }
        EXPECT_EQ(self_grant(&t_, blk_[0], RW_NC), -KOS_ENOMEM);
        EXPECT_EQ(synced(), 0u);
        EXPECT_FALSE(kickos::ram_owner_sync_owed(blk_[0], BLOCK));
        EXPECT_EQ(g_reach_lost, 0u);
    }

    TEST_F(RegionSync, a_new_threads_stack_over_an_owed_block_pays_the_debt)
    {
        kickos::ram_owner_set_sync_owed(blk_[1], BLOCK, true);
        kickos::Thread child{};
        create(&child, blk_[1]);
        ASSERT_EQ(synced(), 1u);
        EXPECT_EQ(g_ops[0].base, blk_[1]);
        EXPECT_EQ(g_ops[0].size, BLOCK);
        EXPECT_FALSE(kickos::ram_owner_sync_owed(blk_[1], BLOCK));
        kickos::Thread next{};
        create(&next, blk_[1]);
        EXPECT_EQ(synced(), 0u);
    }

    TEST_F(RegionSync, a_new_thread_syncs_nothing_of_its_task)
    {
        seat_window(blk_[0], KOS_WINDOW_UNCACHED, 0);
        ASSERT_EQ(synced(), 1u);
        kickos::Thread child{};
        create(&child, blk_[1]);
        EXPECT_EQ(synced(), 0u);
        EXPECT_TRUE(kickos::ram_owner_sync_owed(blk_[0], BLOCK));
    }

    TEST_F(RegionSync, a_window_syncs_by_type_and_records_the_debt)
    {
        seat_window(blk_[0], KOS_WINDOW_UNCACHED, 0);
        seat_window(blk_[1], 0, 1);
        EXPECT_EQ(synced(), 1u);
        EXPECT_TRUE(kickos::ram_owner_sync_owed(blk_[0], BLOCK));
        EXPECT_FALSE(kickos::ram_owner_sync_owed(blk_[1], BLOCK));
    }

    // The posture's other seats of a type, over the kernel's own pools, are memtype's to test: here
    // the set is asked as a stack's admission and a self-grant ask it.
    TEST_F(RegionSync, a_stack_and_a_block_of_another_type_never_share_a_byte)
    {
        seat_window(blk_[1], KOS_WINDOW_UNCACHED, 0);
        EXPECT_FALSE(g_task.set.admits_stack(blk_[1], BLOCK));
        EXPECT_TRUE(g_task.set.admits_stack(blk_[0], BLOCK));
        EXPECT_FALSE(g_task.set.admits_stack_beside(blk_[0], BLOCK, {blk_[0], BLOCK, RW_NC}));
    }

    // Every member's own descriptor follows the grant, not the caller's alone.
    TEST_F(RegionSync, a_grant_over_a_live_stack_empties_that_threads_descriptor)
    {
        kickos::Thread sibling{};
        create(&sibling, blk_[1]);
        g_task.members.push(&sibling.member);
        EXPECT_EQ(sibling.stack_slot.base, blk_[1]);
        EXPECT_EQ(sibling.stack_slot.size, BLOCK);
        EXPECT_EQ(self_grant(&t_, blk_[1], RW), 0);
        EXPECT_EQ(sibling.stack_slot.size, 0u);
        kickos::Thread later{};
        create(&later, blk_[1]);
        EXPECT_EQ(later.stack_slot.size, 0u);
    }

    // No spawn judges idle's or root's stack: one its thread may not write stops the boot.
    TEST_F(RegionSync, a_boot_thread_whose_stack_its_task_holds_read_only_panics)
    {
        seat_window(blk_[1], KOS_WINDOW_RO, 0);
        uintptr_t const stack = blk_[1];
        EXPECT_DEATH(
            {
                kickos::Thread child{};
                create(&child, stack);
            },
            "regions overlap where the MPU decides");
    }
}
