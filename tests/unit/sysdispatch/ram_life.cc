// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A task's range of the arena over its incarnations, through the REAL kos_ram_alloc, create and
// exit at the region posture: a restart finds the whole range again, no thread of any incarnation
// names a byte the last one left, and the range stays as it was while a thread that could reach it
// is still there.

#include <kickos/cap.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/ramown.h>
#include <kickos/sched.h>
#include <kickos/task.h>
#include <kickos/thread.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>

#include <stddef.h>
#include <string.h>

#include "create_args.h"
#include "kseam_test.h"
#include "region_seam.h"
#include "syscall_internal.h"

#if KICKOS_HAVE_ASPACE or not KICKOS_HAVE_MPU
#error "this gate's posture is a region backend"
#endif

extern "C" uint64_t syscall_dispatch(uintptr_t nr, uintptr_t a0, uintptr_t a1, uintptr_t a2,
                                     uintptr_t a3, uintptr_t a4);

namespace
{
    constexpr uint8_t PRIO_CREATOR = 8;
    constexpr uint8_t PRIO_TASK = 6;
    constexpr size_t BLOCK = kickos::testfix::REGION_MIN;
    constexpr uint32_t BLOCKS = 4;

    struct Decls
    {
        kos_task_decl decl[2];
        char names[16];
    };

    constexpr uint32_t name_at(uint32_t at)
    {
        return static_cast<uint32_t>(offsetof(Decls, names)) + at;
    }

    // `owner` reserves, `child` is a task it creates and lends to.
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
        d.decl[0].budgets[KOS_BUDGET_RAM_BYTES] = BLOCKS * BLOCK;
        d.decl[1].budgets[KOS_BUDGET_RAM_BYTES] = 0u;
        return d;
    }

    void entry(void*) {}

    struct alignas(kickos::testfix::REGION_MIN) Params
    {
        kos_task_params p;
        kos_window window;
        uintptr_t args[4];
        kos_task_t out;
    };
    Params g_params;
}

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            class RamLife : public KSeam
            {
              protected:
                void SetUp() override
                {
                    KSeam::SetUp();
                    g_arena_used = 0;
                    g_arena_carved = 0;
                    memset(g_arena, 0xEE, sizeof(g_arena));
                    decls_ = decls();
                    declare(decls_.decl, 2);
                    decl_start(reinterpret_cast<uintptr_t>(&entry));
                    ASSERT_TRUE(ram_ranges_carve());
                    creator_ = seat_pool(2, PRIO_CREATOR);
                    int err = 0;
                    {
                        IrqLock lock;
                        Task* const own = task_for(0, &err);
                        ASSERT_NE(own, nullptr);
                        task_ref(own);
                        task_member_join(own, creator_, 2);
                    }
                    attach_caps(creator_, KICKOS_SEAM_CAP_WIDTH);
                    arm(creator_);
                    current(creator_);
                }

                // `t` may create and reserve, and reaches the create's parameters.
                static void arm(Thread* t)
                {
                    cap_seat_authority(t, AUTH_TASKS | AUTH_MEMORY);
                    ASSERT_TRUE(t->mpu.add(reinterpret_cast<uintptr_t>(&g_params),
                                           sizeof(g_params), ARCH_MPU_R | ARCH_MPU_W));
                }

                static void current(Thread* t)
                {
                    kernel().current(kickos_kernel_core()) = t;
                }

                // `by` creates `decl`, lent the window `lent` where it names one.
                int create(Thread* by, uint32_t decl, Thread** made, uintptr_t lent = 0)
                {
                    g_params = {};
                    if (lent != 0)
                    {
                        g_params.window = {lent, BLOCK, KOS_WINDOW_MEMORY, 0};
                        g_params.p.windows = &g_params.window;
                        g_params.p.window_count = 1;
                    }
                    char const* const argv[] = {"t", nullptr};
                    current(by);
                    int const rc = task_create_call(decl, reinterpret_cast<uintptr_t>(&g_params.p),
                                                    reinterpret_cast<uintptr_t>(&g_params.out),
                                                    reinterpret_cast<uintptr_t>(g_params.args),
                                                    pack_argv(argv, g_params.args));
                    current(by);
                    *made = nullptr;
                    if (rc == 0)
                    {
                        IrqLock lock;
                        Task* const t = task_resolve(g_params.out);
                        *made = KICKOS_CONTAINER_OF(t->members.head, Thread, member);
                        cap_seat_authority(*made, AUTH_TASKS | AUTH_MEMORY);
                        (void)(*made)->mpu.add(reinterpret_cast<uintptr_t>(&g_params),
                                               sizeof(g_params), ARCH_MPU_R | ARCH_MPU_W);
                    }
                    return rc;
                }

                static uintptr_t reserve(Thread* t, size_t size = BLOCK)
                {
                    current(t);
                    return syscall_dispatch(KOS_SYS_RAM_ALLOC, size, 0, 0, 0, 0);
                }

                void end(Thread* t)
                {
                    current(t);
                    run_exit(0);
                    current(creator_);
                }

                static bool clear(uintptr_t at)
                {
                    unsigned char const* const b = reinterpret_cast<unsigned char const*>(at);
                    for (size_t i = 0; i < BLOCK; i++)
                    {
                        if (b[i] != 0)
                        {
                            return false;
                        }
                    }
                    return true;
                }

                Decls decls_ = {};
                Thread* creator_ = nullptr;
            };

            TEST_F(RamLife, every_life_finds_the_whole_range_again_and_nothing_of_the_last)
            {
                uintptr_t first[BLOCKS] = {};
                for (int life = 0; life < 50; life++)
                {
                    Thread* t = nullptr;
                    ASSERT_EQ(create(creator_, 0, &t), 0) << "life " << life;
                    for (uint32_t i = 0; i < BLOCKS; i++)
                    {
                        uintptr_t const at = reserve(t);
                        ASSERT_NE(at, 0u) << "life " << life << " block " << i;
                        EXPECT_TRUE(clear(at)) << "life " << life << " read what the last one left";
                        if (life == 0)
                        {
                            first[i] = at;
                        }
                        EXPECT_EQ(at, first[i]) << "the range moved";
                        memset(reinterpret_cast<void*>(at), 0xA5, BLOCK);
                    }
                    EXPECT_EQ(reserve(t), 0u) << "a block past the budget";
                    end(t);
                }
                EXPECT_EQ(g_arena_used, KICKOS_USER_STACK_SIZE)
                    << "a life took more from the arena than the first one's stack";
            }

            // The last incarnation's block, by its address, is refused to the next one until it
            // reserves it: what is there is not its own yet.
            TEST_F(RamLife, a_block_of_the_last_life_is_nameable_by_nobody)
            {
                Thread* t = nullptr;
                ASSERT_EQ(create(creator_, 0, &t), 0);
                uintptr_t const at = reserve(t);
                ASSERT_NE(at, 0u);
                ASSERT_EQ(syscall_dispatch(KOS_SYS_MEM_SELF_GRANT, at, BLOCK, 0, 0, 0), 0u);
                end(t);
                ASSERT_EQ(create(creator_, 0, &t), 0);
                current(t);
                EXPECT_EQ(static_cast<int64_t>(
                              syscall_dispatch(KOS_SYS_MEM_SELF_GRANT, at, BLOCK, 0, 0, 0)),
                          -KOS_EPERM);
            }

            // A task ended while another of its threads is between the allocation and the clear:
            // the range is not reset before that thread is gone, and its block, never opened, is
            // nobody's meanwhile.
            TEST_F(RamLife, a_thread_reserving_as_its_task_ends_keeps_the_range_from_the_next_life)
            {
                Thread* t = nullptr;
                ASSERT_EQ(create(creator_, 0, &t), 0);
                Task* const owner = t->task;
                Thread* const worker = seat_pool(5, PRIO_TASK);
                attach_caps(worker, KICKOS_SEAM_CAP_WIDTH);
                join_task(worker, owner);
                void* half = nullptr;
                {
                    IrqLock lock;
                    half = ram_owner_alloc(owner, BLOCK);
                }
                ASSERT_NE(half, nullptr);
                end(t);
                EXPECT_EQ(worker->cancel_kind, CANCEL_SLAY);
                {
                    IrqLock lock;
                    EXPECT_FALSE(ram_owner_nameable(owner, reinterpret_cast<uintptr_t>(half), BLOCK));
                    EXPECT_EQ(task_usage(owner, BudgetKind::RAM_BLOCKS), 1u);
                }
                Thread* next = nullptr;
                EXPECT_EQ(create(creator_, 0, &next), -KOS_EAGAIN)
                    << "the next life started over a clear under way";
                end(worker);
                ASSERT_EQ(create(creator_, 0, &next), 0);
                {
                    IrqLock lock;
                    EXPECT_EQ(task_usage(next->task, BudgetKind::RAM_BLOCKS), 0u);
                }
                for (uint32_t i = 0; i < BLOCKS; i++)
                {
                    EXPECT_NE(reserve(next), 0u) << "block " << i;
                }
            }

            // A window lent from the range ends with its borrower, which ends with the lender: the
            // next life waits for the borrower, whatever order the two die in.
            TEST_F(RamLife, a_borrower_keeps_the_range_from_the_next_life_until_it_is_gone)
            {
                Thread* t = nullptr;
                ASSERT_EQ(create(creator_, 0, &t), 0);
                uintptr_t const lent = reserve(t);
                ASSERT_NE(lent, 0u);
                Thread* borrower = nullptr;
                ASSERT_EQ(create(t, 1, &borrower, lent), 0);
                bool reaches = false;
                for (arch_mpu_region const& r : borrower->mpu)
                {
                    reaches = reaches or r.base == lent;
                }
                ASSERT_TRUE(reaches) << "fixture: the window was not lent";
                end(t);
                EXPECT_EQ(borrower->cancel_kind, CANCEL_SLAY) << "a borrower outlived the owner";
                Thread* next = nullptr;
                EXPECT_EQ(create(creator_, 0, &next), -KOS_EAGAIN)
                    << "the range was reset under a borrower's window";
                end(borrower);
                EXPECT_EQ(create(creator_, 0, &next), 0);
            }

            // The init holds its blocks for the life of the system: they come from the arena, below
            // every range.
            TEST_F(RamLife, the_init_s_blocks_come_from_the_arena_itself)
            {
                uintptr_t const at = reserve(creator_);
                ASSERT_EQ(at, reinterpret_cast<uintptr_t>(g_arena));
                EXPECT_EQ(g_arena_used, BLOCK);
                EXPECT_GE(g_arena_carved, BLOCKS * BLOCK);
            }
        }
    }
}
