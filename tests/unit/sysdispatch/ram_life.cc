// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A task's range of the arena over its incarnations, through the REAL kos_ram_alloc, create and
// exit at the region posture: a restart finds the whole range again, no thread of any incarnation
// names a byte the last one left, and the range stays as it was while a thread that could reach it
// is still there. And a device's DMA block, which is in no task's range: every life of every task
// that holds the device's window gets the same one, cleared.

#include <kickos/cap.h>
#include <kickos/dma.h>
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
#include "stub_seam.h"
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
        kos_dma_block dma;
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
                    testfix::seat_authority(t, AUTH_TASKS | AUTH_MEMORY);
                    ASSERT_TRUE(t->task->set.add(reinterpret_cast<uintptr_t>(&g_params),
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
                        g_params.window = {reinterpret_cast<void*>(lent), BLOCK, 0u, KOS_WINDOW_MEMORY, 0};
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
                        testfix::seat_authority(*made, AUTH_TASKS | AUTH_MEMORY);
                        (void)(*made)->task->set.add(reinterpret_cast<uintptr_t>(&g_params),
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

                static bool clear(uintptr_t at, size_t bytes = BLOCK)
                {
                    unsigned char const* const b = reinterpret_cast<unsigned char const*>(at);
                    for (size_t i = 0; i < bytes; i++)
                    {
                        if (b[i] != 0)
                        {
                            return false;
                        }
                    }
                    return true;
                }

                static void hold_device(Thread* t)
                {
                    ASSERT_TRUE(t->task->set.add_window(STUB_DEVICE_BASE, STUB_DEVICE_SIZE,
                                                  ARCH_MPU_R | ARCH_MPU_W | ARCH_MPU_DEV, PLACE, 0));
                }

                static int dma_get(Thread* t, size_t size = 1, uintptr_t place = PLACE,
                                   uintptr_t out = reinterpret_cast<uintptr_t>(&g_params.dma))
                {
                    current(t);
                    return static_cast<int>(syscall_dispatch(KOS_SYS_DMA_GET, place, size, out, 0, 0));
                }

                static arch_mpu_region const* region_at(Thread const* t, uintptr_t base)
                {
                    for (arch_mpu_region const& r : t->task->set)
                    {
                        if (r.base == base)
                        {
                            return &r;
                        }
                    }
                    return nullptr;
                }

                static constexpr uintptr_t PLACE = 3;
                static constexpr size_t DMA_BYTES = 2u * BLOCK;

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

            // Every stack is cacheable: a block one lies in is not taken uncached, whichever thread of
            // the task asks. Taken cacheable, it covers the stack.
            TEST_F(RamLife, a_block_a_live_stack_lies_in_keeps_its_memory_type)
            {
                Thread* t = nullptr;
                ASSERT_EQ(create(creator_, 0, &t), 0);
                uintptr_t const blk = reserve(t, 2u * BLOCK);
                ASSERT_NE(blk, 0u);
                Thread* const mate = seat_pool(KICKOS_SEAM_THREAD_SLOTS - 1, PRIO_TASK);
                join_task(mate, t->task);
                mate->stack_base = reinterpret_cast<void*>(blk + BLOCK);
                mate->stack_size = BLOCK;
                {
                    IrqLock lock;
                    thread_stack_seat(mate);
                }
                ASSERT_EQ(mate->stack_slot.size, BLOCK);
                for (Thread* const c : {t, mate})
                {
                    current(c);
                    EXPECT_EQ(static_cast<int>(syscall_dispatch(KOS_SYS_MEM_SELF_GRANT, blk, 2u * BLOCK,
                                                                KOS_MEM_NOCACHE, 0, 0)),
                              -KOS_EBUSY);
                    EXPECT_EQ(region_at(c, blk), nullptr) << "a refused grant left a region";
                    EXPECT_EQ(mate->stack_slot.size, BLOCK);
                }
                current(t);
                EXPECT_EQ(syscall_dispatch(KOS_SYS_MEM_SELF_GRANT, blk, 2u * BLOCK, 0, 0, 0), 0u);
                EXPECT_NE(region_at(mate, blk), nullptr) << "a sibling is left without the grant";
                EXPECT_EQ(mate->stack_slot.size, 0u);
            }

            // This chip's descriptors carry no memory type: the kernel's record alone tells it.
            TEST_F(RamLife, a_grant_of_another_type_changes_the_record_of_its_own_block)
            {
                Thread* t = nullptr;
                ASSERT_EQ(create(creator_, 0, &t), 0);
                uintptr_t const blk = reserve(t);
                ASSERT_NE(blk, 0u);
                uint32_t const types[] = {0u, KOS_MEM_NOCACHE, 0u};
                for (uint32_t const type : types)
                {
                    current(t);
                    ASSERT_EQ(syscall_dispatch(KOS_SYS_MEM_SELF_GRANT, blk, BLOCK, type, 0, 0), 0u);
                    arch_mpu_region const* const r = region_at(t, blk);
                    ASSERT_NE(r, nullptr);
                    EXPECT_EQ((r->attr & ARCH_MPU_NOCACHE) != 0, type == KOS_MEM_NOCACHE);
                    IrqLock lock;
                    int const stack = ram_stack_admit(t, blk, BLOCK);
                    if (type == KOS_MEM_NOCACHE)
                    {
                        EXPECT_EQ(stack, -KOS_EBUSY);
                    }
                    else
                    {
                        EXPECT_EQ(stack, 0);
                    }
                }
                // A part of a block held whole is reached as it is.
                uintptr_t const wide = reserve(t, 2u * BLOCK);
                ASSERT_NE(wide, 0u);
                current(t);
                ASSERT_EQ(syscall_dispatch(KOS_SYS_MEM_SELF_GRANT, wide, 2u * BLOCK, 0, 0, 0), 0u);
                EXPECT_EQ(syscall_dispatch(KOS_SYS_MEM_SELF_GRANT, wide, BLOCK, KOS_MEM_NOCACHE, 0, 0),
                          0u);
                EXPECT_EQ(region_at(t, wide)->attr, ARCH_MPU_R | ARCH_MPU_W);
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
                for (arch_mpu_region const& r : borrower->task->set)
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

            TEST_F(RamLife, a_device_s_block_is_one_uncached_region_outside_every_range)
            {
                Thread* t = nullptr;
                ASSERT_EQ(create(creator_, 0, &t), 0);
                hold_device(t);
                ASSERT_EQ(dma_get(t), 0);
                uintptr_t const at = reinterpret_cast<uintptr_t>(g_params.dma.at);
                EXPECT_EQ(g_params.dma.size, DMA_BYTES);
                EXPECT_EQ(g_params.dma.device, at);
                EXPECT_TRUE(clear(at, DMA_BYTES));
                arch_mpu_region const* const r = region_at(t, at);
                ASSERT_NE(r, nullptr);
                EXPECT_EQ(r->size, DMA_BYTES);
                EXPECT_EQ(r->attr, ARCH_MPU_R | ARCH_MPU_W | ARCH_MPU_NOCACHE);
                uintptr_t const range = *task_ram_base(t->task);
                EXPECT_TRUE(at + DMA_BYTES <= range or range + BLOCKS * BLOCK <= at);
                IrqLock lock;
                EXPECT_FALSE(ram_owner_nameable(t->task, at, DMA_BYTES))
                    << "a grant could give the block another memory type, or another task";
            }

            TEST_F(RamLife, a_device_s_block_is_cleared_for_each_new_task_and_not_again)
            {
                uintptr_t at = 0;
                for (uint32_t life = 0; life < 6; life++)
                {
                    // Two lives of one declaration, then two of the other.
                    Thread* t = nullptr;
                    ASSERT_EQ(create(creator_, (life / 2u) % 2u, &t), 0) << "life " << life;
                    hold_device(t);
                    ASSERT_EQ(dma_get(t), 0) << "life " << life;
                    if (at == 0)
                    {
                        at = reinterpret_cast<uintptr_t>(g_params.dma.at);
                    }
                    EXPECT_EQ(reinterpret_cast<uintptr_t>(g_params.dma.at), at) << "life " << life;
                    EXPECT_TRUE(clear(at, DMA_BYTES)) << "life " << life << " read what the last one left";
                    memset(reinterpret_cast<void*>(at), 0xA5, DMA_BYTES);
                    ASSERT_EQ(dma_get(t, DMA_BYTES), 0);
                    EXPECT_EQ(*reinterpret_cast<unsigned char const*>(at), 0xA5) << "a later call cleared";
                    end(t);
                    EXPECT_EQ(*reinterpret_cast<unsigned char const*>(at), 0xA5)
                        << "cleared at the death, when the device may still run";
                }
            }

            TEST_F(RamLife, a_block_with_no_region_left_is_enomem_and_still_owes_its_clear)
            {
                Thread* t = nullptr;
                ASSERT_EQ(create(creator_, 1, &t), 0);
                hold_device(t);
                MpuSet const held = t->task->set;
                while (t->task->set.add(reinterpret_cast<uintptr_t>(&g_params), sizeof(g_params),
                                        ARCH_MPU_R | ARCH_MPU_W))
                {
                }
                EXPECT_EQ(dma_get(t), -KOS_ENOMEM);
                t->task->set = held;
                uintptr_t const at = dma_block(0).at;
                memset(reinterpret_cast<void*>(at), 0xA5, DMA_BYTES);
                ASSERT_EQ(dma_get(t), 0);
                EXPECT_TRUE(clear(at, DMA_BYTES));
            }

            // The clear runs with interrupts open: a sibling may ask in the middle of it.
            TEST_F(RamLife, a_block_a_live_sibling_clears_is_eagain_and_a_dying_one_s_is_not)
            {
                Thread* t = nullptr;
                ASSERT_EQ(create(creator_, 1, &t), 0);
                hold_device(t);
                Thread* const mate = seat_pool(KICKOS_SEAM_THREAD_SLOTS - 1, PRIO_TASK);
                join_task(mate, t->task);
                {
                    IrqLock lock;
                    dma_block(0).clearing =
                        kernel().threads.handle_for(kernel().threads.index_of(mate)) + 1u;
                }
                memset(reinterpret_cast<void*>(dma_block(0).at), 0xA5, DMA_BYTES);
                EXPECT_EQ(dma_get(t), -KOS_EAGAIN);
                EXPECT_EQ(region_at(t, dma_block(0).at), nullptr);
                mate->dying = true;
                EXPECT_EQ(dma_get(t), 0);
                EXPECT_TRUE(clear(dma_block(0).at, DMA_BYTES));
                EXPECT_EQ(dma_block(0).clearing, 0u);
                mate->dying = false;
                EXPECT_EQ(dma_get(mate), 0) << "a sibling's later call answers the same block";
            }

            TEST_F(RamLife, a_dma_call_s_refusals_answer_in_the_order_the_header_gives)
            {
                Thread* t = nullptr;
                ASSERT_EQ(create(creator_, 1, &t), 0);
                uintptr_t const out = reinterpret_cast<uintptr_t>(&g_params.dma);
                EXPECT_EQ(dma_get(t, 0, PLACE, 0), -KOS_EFAULT);
                EXPECT_EQ(dma_get(t, 0, PLACE, out + 1u), -KOS_EFAULT);
                EXPECT_EQ(dma_get(t, 0, PLACE, STUB_DEVICE_BASE), -KOS_EFAULT);
                EXPECT_EQ(dma_get(t, 0), -KOS_EBADF);
                ASSERT_TRUE(t->task->set.add_window(STUB_DEVICE_BASE, STUB_DEVICE_SIZE / 2u,
                                              ARCH_MPU_R | ARCH_MPU_W | ARCH_MPU_DEV, 0, 0));
                EXPECT_EQ(dma_get(t, 0, 0), -KOS_ENOENT) << "a part of the window is another window";
                hold_device(t);
                EXPECT_EQ(dma_get(t, 0), -KOS_EINVAL);
                EXPECT_EQ(dma_get(t, DMA_BYTES + 1u), -KOS_EINVAL);
            }
        }
    }
}
