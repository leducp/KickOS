// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A device window on a build that enforces no memory protection, over the REAL
// kernel/syscall/syscall.cc and kernel/thread/thread.cc: a task's create records the window at its
// place, kos_window_get answers it there in each thread of the task, and a peripheral call names it
// by that place. An open by window rests on this on every such board.

#include <kickos/cap.h>
#include <kickos/instance.h>
#include <kickos/kernel.h>
#include <kickos/sched.h>
#include <kickos/task.h>
#include <kickos/thread.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>

#include "create_args.h"
#include "kseam_test.h"
#include "region_seam.h"
#include "stub_seam.h"
#include "syscall_internal.h"

#if KICKOS_MEMORY_ENFORCED
#error "this gate's posture enforces no memory protection"
#endif

extern "C" uint64_t syscall_dispatch(uintptr_t nr, uintptr_t a0, uintptr_t a1, uintptr_t a2,
                                     uintptr_t a3, uintptr_t a4);

namespace
{
    constexpr uint8_t PRIO = 8;
    constexpr uint16_t PLACE = 1;

    void entry(void*) {}

    struct Decls
    {
        kos_task_decl decl[1];
        char names[8];
    };
    constexpr Decls DECLS = {
        {{static_cast<uint32_t>(offsetof(Decls, names)), 0u, 0u, 0u, 1024u, 0u, KOS_DECL_ON_REQUEST,
          PRIO, PRIO, 0u, KICKOS_SEAM_DECL_BUDGETS}},
        "driver"};

    struct Block
    {
        kos_task_params p;
        kos_window windows[2];
        kos_window got;
        uintptr_t args[4];
        kos_task_t out;
    };
    Block g_block;
}

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            class WindowFlat : public KSeam
            {
              protected:
                void SetUp() override
                {
                    KSeam::SetUp();
                    g_arena_used = 0;
                    g_periph = {};
                    g_block = {};
                    Thread* const c = seat_pool(1, PRIO);
                    join_task(c, task(0));
                    attach_caps(c, KICKOS_SEAM_CAP_WIDTH);
                    testfix::seat_authority(c, KOS_AUTH_MEMORY | KOS_AUTH_TASKS);
                    declare(DECLS.decl, 1);
                    decl_start(reinterpret_cast<uintptr_t>(&entry));
                    kernel().current(kickos_kernel_core()) = c;
                    hold_block(c);
                }

                void hold_block(Thread* t)
                {
                    ASSERT_TRUE(t->task->set.add(reinterpret_cast<uintptr_t>(&g_block), sizeof(g_block),
                                           ARCH_MPU_R | ARCH_MPU_W));
                }

                int call(uintptr_t nr, uintptr_t a0, uintptr_t a1 = 0)
                {
                    return static_cast<int>(syscall_dispatch(nr, a0, a1, 0, 0, 0));
                }
            };

            TEST_F(WindowFlat, a_tasks_device_window_is_recorded_at_its_place_for_each_thread)
            {
                g_block.windows[0] = {reinterpret_cast<void*>(STUB_WIDE_DEVICE_BASE), 0x100u, 0u, KOS_WINDOW_DEVICE, 0u};
                g_block.windows[PLACE] = {reinterpret_cast<void*>(STUB_DEVICE_BASE), 0x100u, 0u, KOS_WINDOW_DEVICE, 0u};
                g_block.p.windows = g_block.windows;
                g_block.p.window_count = 2;
                char const* const argv[] = {"d", nullptr};
                ASSERT_EQ(task_create_call(0, reinterpret_cast<uintptr_t>(&g_block.p),
                                           reinterpret_cast<uintptr_t>(&g_block.out),
                                           reinterpret_cast<uintptr_t>(g_block.args),
                                           pack_argv(argv, g_block.args)),
                          0);
                Task* t = nullptr;
                {
                    IrqLock lock;
                    t = task_resolve(g_block.out);
                }
                ASSERT_NE(t, nullptr);
                EXPECT_TRUE(dev_window_held_by(STUB_DEVICE_BASE, 1u, t))
                    << "a pin's function would be refused the driver here";
                Thread* const entry = KICKOS_CONTAINER_OF(t->members.head, Thread, member);
                Thread* const worker = seat_pool(KICKOS_SEAM_THREAD_SLOTS - 1, PRIO);
                join_task(worker, t);
                hold_block(worker);

                uintptr_t const got = reinterpret_cast<uintptr_t>(&g_block.got);
                for (Thread* const c : {entry, worker})
                {
                    kernel().current(kickos_kernel_core()) = c;
                    g_periph = {};
                    ASSERT_EQ(call(KOS_SYS_WINDOW_GET, PLACE, got), 0);
                    EXPECT_EQ(g_block.got.kind, KOS_WINDOW_DEVICE);
                    EXPECT_EQ(reinterpret_cast<uintptr_t>(g_block.got.address), STUB_DEVICE_BASE);
                    EXPECT_EQ(g_block.got.size, 0x100u);

                    EXPECT_EQ(call(KOS_SYS_PERIPH_ENABLE, PLACE), 0);
                    EXPECT_EQ(g_periph.enables, 1u);
                    EXPECT_EQ(g_periph.base, STUB_DEVICE_BASE);
                    EXPECT_EQ(call(KOS_SYS_PERIPH_ENABLE, 0), 0);
                    EXPECT_EQ(g_periph.base, STUB_WIDE_DEVICE_BASE);
                    EXPECT_EQ(call(KOS_SYS_WINDOW_GET, 2, got), -KOS_EBADF);
                }
            }

            TEST_F(WindowFlat, a_chip_with_no_device_that_masters_the_bus_has_no_dma_memory)
            {
                EXPECT_EQ(call(KOS_SYS_DMA_GET, PLACE, 1), -KOS_ENOSYS);
            }

            TEST_F(WindowFlat, a_chip_that_numbers_no_pin_muxes_none)
            {
                EXPECT_EQ(call(KOS_SYS_PINMUX_SET, 0, 0), -KOS_ENOSYS);
            }

            TEST_F(WindowFlat, a_window_is_taken_and_given_back_on_its_record_alone)
            {
                g_block.windows[0] = {reinterpret_cast<void*>(STUB_DEVICE_BASE), 0x100u, 0u, KOS_WINDOW_DEVICE, 0u};
                uintptr_t const from = reinterpret_cast<uintptr_t>(&g_block.windows[0]);
                for (uint32_t round = 1; round < 20; round++)
                {
                    EXPECT_EQ(syscall_dispatch(KOS_SYS_WINDOW_TAKE, from, 0, 0, 0, 0),
                              kos_u64_join(0, 0));
                    EXPECT_EQ(call(KOS_SYS_WINDOW_TAKE, from), -KOS_EBUSY);
                    EXPECT_EQ(call(KOS_SYS_PERIPH_ENABLE, 0), 0);
                    EXPECT_EQ(call(KOS_SYS_WINDOW_RELEASE, 0), 0);
                    EXPECT_EQ(g_periph_disables, round);
                    EXPECT_EQ(call(KOS_SYS_PERIPH_ENABLE, 0), -KOS_EBADF);
                    EXPECT_TRUE(dev_window_free(STUB_DEVICE_BASE, 0x100u));
                }
            }
        }
    }
}
