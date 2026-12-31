// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// kos_ram_alloc over the REAL kernel/syscall/syscall.cc at the region posture: the block a task's
// range hands out still holds what was there, and the call clears every byte of the extent a
// region grants over it, not only the bytes asked for.

#include <kickos/cap.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/ramown.h>
#include <kickos/sched.h>
#include <kickos/sync.h>
#include <kickos/task.h>
#include <kickos/thread.h>

#include <kickos/sys/abi.h>

#include <string.h>

#include "kseam_test.h"
#include "region_seam.h"

#if KICKOS_HAVE_ASPACE or not KICKOS_HAVE_MPU
#error "this gate's posture is a region backend"
#endif

extern "C" uint64_t syscall_dispatch(uintptr_t nr, uintptr_t a0, uintptr_t a1, uintptr_t a2,
                                     uintptr_t a3, uintptr_t a4);

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            constexpr unsigned char DIRTY = 0xEE;

            class SysRamClear : public KSeam
            {
              protected:
                void SetUp() override
                {
                    KSeam::SetUp();
                    g_arena_carved = 0;
                    memset(g_arena, DIRTY, sizeof(g_arena));
                    decl_ = kos_task_decl{0u, 0u, 0u, 0u, 1024u, 0u, 0u, 10u, 10u, 0u,
                                          KICKOS_SEAM_DECL_BUDGETS};
                    decl_.budgets[KOS_BUDGET_RAM_BYTES] = 2u * REGION_MIN;
                    declare(&decl_, 1);
                    ASSERT_TRUE(ram_ranges_carve());
                    Thread* const c = seat_pool(1, 10);
                    join_task(c, task(KICKOS_SEAM_TASKS - 1));
                    testfix::seat_authority(c, AUTH_MEMORY);
                    kernel().current(kickos_kernel_core()) = c;
                }

                kos_task_decl decl_ = {};
            };

            TEST_F(SysRamClear, a_block_is_cleared_over_the_extent_its_region_grants)
            {
                constexpr size_t ASKED = 100;
                static_assert(ASKED < REGION_MIN, "the extent passes the bytes asked for");
                uintptr_t const range = *task_ram_base(kernel().current(kickos_kernel_core())->task);
                size_t const at = range + REGION_MIN - reinterpret_cast<uintptr_t>(g_arena);
                uintptr_t const block = syscall_dispatch(KOS_SYS_RAM_ALLOC, ASKED, 0, 0, 0, 0);
                ASSERT_EQ(block, reinterpret_cast<uintptr_t>(g_arena + at));
                size_t dirty = 0;
                for (size_t i = at; i < at + REGION_MIN; i++)
                {
                    if (g_arena[i] != 0)
                    {
                        dirty++;
                    }
                }
                EXPECT_EQ(dirty, 0u) << "the extent past the bytes asked for kept old bytes";
                EXPECT_EQ(g_arena[at - 1], DIRTY) << "the clear ran past the block";
            }

            TEST_F(SysRamClear, a_caller_with_no_authority_takes_its_budget_and_no_more)
            {
                Thread* const c = kernel().current(kickos_kernel_core());
                testfix::seat_authority(c, 0);
                uintptr_t const first = syscall_dispatch(KOS_SYS_RAM_ALLOC, REGION_MIN, 0, 0, 0, 0);
                ASSERT_NE(first, 0u);
                EXPECT_EQ(syscall_dispatch(KOS_SYS_MEM_SELF_GRANT, first, REGION_MIN, 0, 0, 0), 0u);
                EXPECT_NE(syscall_dispatch(KOS_SYS_RAM_ALLOC, REGION_MIN, 0, 0, 0, 0), 0u);
                EXPECT_EQ(syscall_dispatch(KOS_SYS_RAM_ALLOC, REGION_MIN, 0, 0, 0, 0), 0u)
                    << "past its budget";
                IrqLock lock;
                EXPECT_EQ(task_usage(c->task, BudgetKind::RAM_BLOCKS), 2u);
            }
        }
    }
}
