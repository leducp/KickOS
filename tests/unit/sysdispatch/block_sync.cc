// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The cache maintenance a create owes its task's data block on a region chip with a data cache over
// the arena, through the REAL create and exit: a block taken non-cacheable is synced and leaves a
// sync owed, which the next cacheable task over it pays once.

#include <kickos/domain.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/ramown.h>
#include <kickos/sched.h>
#include <kickos/task.h>
#include <kickos/thread.h>

#include <kickos/sys/abi.h>

#include <stddef.h>
#include <string.h>

#include "create_args.h"
#include "kseam_test.h"
#include "region_seam.h"
#include "stub_seam.h"
#include "syscall_internal.h"

#if KICKOS_HAVE_ASPACE or not KICKOS_ARCH_ARENA_DCACHE
#error "this gate's posture is a region backend with a data cache over the arena"
#endif

extern "C" uint64_t syscall_dispatch(uintptr_t nr, uintptr_t a0, uintptr_t a1, uintptr_t a2,
                                     uintptr_t a3, uintptr_t a4);

namespace
{
    constexpr uint8_t PRIO_CREATOR = 8;
    constexpr uint8_t PRIO_TASK = 6;
    constexpr size_t BLOCK = kickos::testfix::REGION_MIN;

    struct Decls
    {
        kos_task_decl decl[2];
        char names[16];
    };

    constexpr uint32_t name_at(uint32_t at)
    {
        return static_cast<uint32_t>(offsetof(Decls, names)) + at;
    }

    // `owner` reserves the block, `child` is the task created over it.
    Decls decls()
    {
        Decls d = {
            {
                {name_at(0), 0u, 0u, 0u, 1024u, 0u, KOS_DECL_ON_REQUEST, PRIO_TASK, PRIO_TASK, 0u,
                 KICKOS_SEAM_DECL_BUDGETS},
                {name_at(6), 0u, 0u, 0u, 1024u, 0u, KOS_DECL_ON_REQUEST, PRIO_TASK, PRIO_TASK, 0u,
                 KICKOS_SEAM_DECL_BUDGETS},
            },
            "owner\0child",
        };
        d.decl[0].budgets[KOS_BUDGET_RAM_BYTES] = BLOCK;
        d.decl[1].budgets[KOS_BUDGET_RAM_BYTES] = 0u;
        return d;
    }

    void entry(void*) {}

    struct alignas(kickos::testfix::REGION_MIN) Params
    {
        kos_task_params p;
        uintptr_t args[4];
        kos_task_t out;
    };
    Params g_params;

    // The arch_dcache_invalidate calls over the block, and whether each spans it whole.
    uintptr_t g_block = 0;
    size_t g_syncs = 0;
    bool g_whole = true;
}

extern "C" void arch_dcache_invalidate(void* p, size_t n)
{
    uintptr_t const at = reinterpret_cast<uintptr_t>(p);
    if (at >= g_block + BLOCK or at + n <= g_block)
    {
        return;
    }
    g_syncs++;
    g_whole = g_whole and at == g_block and n == BLOCK;
}

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            class BlockSync : public KSeam
            {
              protected:
                void SetUp() override
                {
                    KSeam::SetUp();
                    {
                        IrqLock lock;
                        domain_init();
                    }
                    g_arena_used = 0;
                    g_arena_carved = 0;
                    decls_ = decls();
                    declare(decls_.decl, 2);
                    decl_start(reinterpret_cast<uintptr_t>(&entry));
                    ASSERT_TRUE(ram_ranges_carve());
                    root_ = seat_pool(2, PRIO_CREATOR);
                    int err = 0;
                    {
                        IrqLock lock;
                        Task* const own = task_for(0, &err);
                        ASSERT_NE(own, nullptr);
                        task_ref(own);
                        task_member_join(own, root_, 2);
                    }
                    attach_caps(root_, KICKOS_SEAM_CAP_WIDTH);
                    arm(root_);
                    owner_ = create(root_, 0, 0);
                    ASSERT_NE(owner_, nullptr);
                    arm(owner_);
                    current(owner_);
                    g_block = syscall_dispatch(KOS_SYS_RAM_ALLOC, BLOCK, 0, 0, 0, 0);
                    ASSERT_NE(g_block, 0u);
                    g_syncs = 0;
                    g_whole = true;
                }

                // `t` may create and reserve, and reaches the create's parameters.
                static void arm(Thread* t)
                {
                    testfix::seat_authority(t, AUTH_TASKS | AUTH_MEMORY);
                    ASSERT_TRUE(t->task->set.add(reinterpret_cast<uintptr_t>(&g_params),
                                                 sizeof(g_params), ARCH_MPU_R | ARCH_MPU_W));
                }

                static void current(Thread* t)
                {
                    kernel().current(kickos_kernel_core()) = t;
                }

                // The entry thread of declaration `decl` created by `by`, the child's over g_block with
                // `flags`; null where the create is refused.
                static Thread* create(Thread* by, uint32_t decl, uint32_t flags)
                {
                    g_params = {};
                    if (decl == 1)
                    {
                        g_params.p.block = reinterpret_cast<void*>(g_block);
                        g_params.p.size = BLOCK;
                        g_params.p.flags = flags;
                    }
                    char const* const argv[] = {"t", nullptr};
                    current(by);
                    int const rc = task_create_call(decl, reinterpret_cast<uintptr_t>(&g_params.p),
                                                    reinterpret_cast<uintptr_t>(&g_params.out),
                                                    reinterpret_cast<uintptr_t>(g_params.args),
                                                    pack_argv(argv, g_params.args));
                    current(by);
                    EXPECT_EQ(rc, 0);
                    if (rc != 0)
                    {
                        return nullptr;
                    }
                    IrqLock lock;
                    return KICKOS_CONTAINER_OF(task_resolve(g_params.out)->members.head, Thread,
                                               member);
                }

                // The syncs of the block one life of the child over it makes.
                size_t life(uint32_t flags)
                {
                    g_syncs = 0;
                    Thread* const t = create(owner_, 1, flags);
                    size_t const syncs = g_syncs;
                    if (t != nullptr)
                    {
                        current(t);
                        run_exit(0);
                        current(owner_);
                        // The dead task holds its block, and its type, until its creator lets go.
                        IrqLock lock;
                        task_drop_hold(task_resolve(g_params.out), lock);
                    }
                    return syncs;
                }

                Decls decls_ = {};
                Thread* root_ = nullptr;
                Thread* owner_ = nullptr;
            };

            TEST_F(BlockSync, a_task_syncs_its_block_by_type_and_pays_what_the_last_one_left)
            {
                EXPECT_EQ(life(0), 0u) << "a block that was never non-cacheable";
                EXPECT_EQ(life(KOS_MEM_NOCACHE), 1u);
                EXPECT_TRUE(ram_owner_sync_owed(g_block, BLOCK));
                EXPECT_EQ(life(0), 1u) << "the debt of the non-cacheable life";
                EXPECT_FALSE(ram_owner_sync_owed(g_block, BLOCK));
                EXPECT_EQ(life(0), 0u) << "paid once";
                EXPECT_TRUE(g_whole);
            }
        }
    }
}
