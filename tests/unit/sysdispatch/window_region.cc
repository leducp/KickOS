// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// kos_window_take and kos_window_release where a region unit holds a task's windows: the unit is
// loaded before either returns, the places of the other windows stand, a full region set refuses,
// and a device whose DMA memory the task has stays.

#include <kickos/dma.h>
#include <kickos/instance.h>
#include <kickos/kernel.h>
#include <kickos/ramown.h>
#include <kickos/task.h>

#include "kseam_test.h"
#include "region_seam.h"
#include "stub_seam.h"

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
            struct Block
            {
                kos_window window;
                kos_window got;
                kos_dma_block dma;
            };
            alignas(256) Block g_block;

            constexpr uint32_t UNIT = 0x100u;
            kos_window const DMA_DEVICE = {reinterpret_cast<void*>(STUB_DEVICE_BASE), STUB_DEVICE_SIZE, 0u, KOS_WINDOW_DEVICE, 0};

            kos_window device(uint32_t i)
            {
                return {reinterpret_cast<void*>(STUB_WIDE_DEVICE_BASE + i * UNIT), UNIT, 0u, KOS_WINDOW_DEVICE, 0};
            }

            class WindowRegion : public KSeam
            {
              protected:
                void SetUp() override
                {
                    KSeam::SetUp();
                    g_periph = {};
                    g_arena_used = 0;
                    g_arena_carved = 0;
                    g_block = {};
                    c_ = seat_pool(1, 10);
                    join_task(c_, task(0));
                    seat_authority(c_, KOS_AUTH_MEMORY);
                    kernel().current(kickos_kernel_core()) = c_;
                    ASSERT_TRUE(set().add(reinterpret_cast<uintptr_t>(&g_block), sizeof(g_block),
                                          ARCH_MPU_R | ARCH_MPU_W));
                    g_loaded_devices = 0;
                    g_loads = 0;
                }

                MpuSet& set()
                {
                    return c_->task->set;
                }

                static uint64_t call(uintptr_t nr, uintptr_t a0, uintptr_t a1 = 0, uintptr_t a2 = 0)
                {
                    return syscall_dispatch(nr, a0, a1, a2, 0, 0);
                }

                static int take(kos_window const& w, uint32_t* place)
                {
                    g_block.window = w;
                    uint64_t const r =
                        call(KOS_SYS_WINDOW_TAKE, reinterpret_cast<uintptr_t>(&g_block.window));
                    *place = kos_u64_hi(r);
                    return static_cast<int>(kos_u64_lo(r));
                }

                static int release(uint32_t place)
                {
                    return static_cast<int>(call(KOS_SYS_WINDOW_RELEASE, place));
                }

                static uintptr_t base_at(uint32_t place)
                {
                    g_block.got = {};
                    (void)call(KOS_SYS_WINDOW_GET, place,
                               reinterpret_cast<uintptr_t>(&g_block.got));
                    return reinterpret_cast<uintptr_t>(g_block.got.address);
                }

                Thread* c_ = nullptr;
            };

            TEST_F(WindowRegion, each_release_leaves_the_other_places_and_the_regions_their_order)
            {
                for (uint32_t gone = 0; gone < KICKOS_MAX_THREAD_WINDOWS; gone++)
                {
                    uint32_t place = 9;
                    for (uint32_t i = 0; i < KICKOS_MAX_THREAD_WINDOWS; i++)
                    {
                        ASSERT_EQ(take(device(i), &place), 0);
                        ASSERT_EQ(place, i);
                    }
                    ASSERT_EQ(take(device(4), &place), -KOS_ENOMEM);
                    ASSERT_EQ(g_loaded_devices, KICKOS_MAX_THREAD_WINDOWS);
                    ASSERT_EQ(release(gone), 0);
                    EXPECT_EQ(g_loaded_devices, KICKOS_MAX_THREAD_WINDOWS - 1u)
                        << "the unit is loaded before the call returns";
                    ASSERT_EQ(g_periph_disables, 1u);
                    EXPECT_EQ(g_periph_disabled[0], reinterpret_cast<uintptr_t>(device(gone).address));
                    uintptr_t last = 0;
                    for (arch_mpu_region const& r : set())
                    {
                        if ((r.attr & ARCH_MPU_DEV) != 0)
                        {
                            EXPECT_GT(r.base, last);
                            EXPECT_NE(r.base, reinterpret_cast<uintptr_t>(device(gone).address));
                            last = r.base;
                        }
                    }
                    for (uint32_t i = 0; i < KICKOS_MAX_THREAD_WINDOWS; i++)
                    {
                        if (i == gone)
                        {
                            EXPECT_EQ(base_at(i), 0u);
                            continue;
                        }
                        EXPECT_EQ(base_at(i), reinterpret_cast<uintptr_t>(device(i).address)) << "after place " << gone;
                    }
                    ASSERT_EQ(take(device(5), &place), 0);
                    EXPECT_EQ(place, gone);
                    EXPECT_EQ(base_at(gone), reinterpret_cast<uintptr_t>(device(5).address));
                    for (uint32_t i = 0; i < KICKOS_MAX_THREAD_WINDOWS; i++)
                    {
                        ASSERT_EQ(release(i), 0);
                    }
                    EXPECT_EQ(g_loaded_devices, 0u);
                    g_periph_disables = 0;
                }
            }

            TEST_F(WindowRegion, a_full_region_set_refuses_and_loads_nothing)
            {
                uint32_t i = 0;
                while (set().add(0x20000000u + i * UNIT, UNIT, ARCH_MPU_R | ARCH_MPU_W))
                {
                    i++;
                }
                uint32_t place = 9;
                EXPECT_EQ(take(device(0), &place), -KOS_ENOMEM);
                EXPECT_EQ(g_loads, 0u);
                EXPECT_TRUE(dev_window_free(reinterpret_cast<uintptr_t>(device(0).address), UNIT));
            }

            TEST_F(WindowRegion, a_window_needs_the_memory_authority)
            {
                seat_authority(c_, KOS_AUTH_ALL & ~KOS_AUTH_MEMORY);
                uint32_t place = 9;
                EXPECT_EQ(take(device(0), &place), -KOS_EPERM);
                EXPECT_EQ(g_loads, 0u);
            }

            TEST_F(WindowRegion, a_memory_window_is_neither_taken_nor_given_back)
            {
                uint32_t place = 9;
                EXPECT_EQ(take({reinterpret_cast<void*>(0x20000000u), UNIT, 0u, KOS_WINDOW_MEMORY, 0}, &place), -KOS_EINVAL);
                ASSERT_TRUE(set().add_window(0x20000000u, UNIT, ARCH_MPU_R, 0, KOS_WINDOW_RO));
                EXPECT_EQ(release(0), -KOS_EINVAL);
                EXPECT_EQ(base_at(0), 0x20000000u);
                ASSERT_EQ(take(device(0), &place), 0);
                EXPECT_EQ(place, 1u);
                EXPECT_EQ(release(1), 0);
                EXPECT_EQ(base_at(0), 0x20000000u);
                EXPECT_EQ(g_block.got.flags, KOS_WINDOW_RO);
            }

            TEST_F(WindowRegion, a_device_whose_dma_memory_the_task_has_stays)
            {
                declare(nullptr, 0);
                ASSERT_TRUE(ram_ranges_carve());
                uint32_t place = 9;
                ASSERT_EQ(take(DMA_DEVICE, &place), 0);
                EXPECT_EQ(release(place), 0) << "it never asked for the memory";
                ASSERT_EQ(take(DMA_DEVICE, &place), 0);
                ASSERT_EQ(static_cast<int>(call(KOS_SYS_DMA_GET, place, 1,
                                                reinterpret_cast<uintptr_t>(&g_block.dma))), 0);
                EXPECT_EQ(release(place), -KOS_EBUSY);
                EXPECT_EQ(base_at(place), STUB_DEVICE_BASE);
            }
        }
    }
}
