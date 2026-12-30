// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The peripheral calls over the REAL kernel/syscall/syscall.cc at the region posture: a call
// names a device window by its place in the task's window list, the seam is handed the base
// recorded with that window, and the seam's answer is the caller's, refusals included. The
// recorders stand in for the seams: the generated defaults cannot link beside them.

#include <kickos/cap.h>
#include <kickos/instance.h>
#include <kickos/kernel.h>
#include <kickos/sched.h>
#include <kickos/sync.h>
#include <kickos/task.h>
#include <kickos/thread.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>

#include "kseam_test.h"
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
            constexpr uintptr_t WINDOW = 0x4002C000u;
            constexpr size_t SIZE = 0x40u;
            constexpr uint32_t DEVICE = ARCH_MPU_R | ARCH_MPU_W | ARCH_MPU_DEV;
            constexpr uint32_t MEMORY = ARCH_MPU_R | ARCH_MPU_W;
            constexpr uintptr_t PLACE = 2;

            class SysPeriphPlace : public KSeam
            {
              protected:
                void SetUp() override
                {
                    KSeam::SetUp();
                    g_periph = {};
                    caller_ = seat_pool(1, 10);
                    join_task(caller_, task(0));
                    kernel().current(kickos_kernel_core()) = caller_;
                }

                int call(uintptr_t nr, uintptr_t a0, uintptr_t a1 = 0, uintptr_t a2 = 0)
                {
                    return static_cast<int>(syscall_dispatch(nr, a0, a1, a2, 0, 0));
                }

                int disable(uintptr_t place)
                {
                    return call(KOS_SYS_PERIPH_DISABLE, place);
                }

                int enable(uintptr_t place)
                {
                    return call(KOS_SYS_PERIPH_ENABLE, place);
                }

                uint32_t clock(uintptr_t place)
                {
                    return static_cast<uint32_t>(
                        syscall_dispatch(KOS_SYS_PERIPH_CLOCK_HZ, place, 0, 0, 0, 0));
                }

                int write(uintptr_t place, uintptr_t offset, uintptr_t value = 0)
                {
                    return call(KOS_SYS_PERIPH_REG_WRITE, place, offset, value);
                }

                void hold_device()
                {
                    ASSERT_TRUE(caller_->task->set.add_window(WINDOW, SIZE, DEVICE, PLACE, 0));
                }

                uint32_t seam_calls() const
                {
                    return g_periph_disables + g_periph.enables + g_periph.clocks
                           + g_periph.writes;
                }

                Thread* caller_ = nullptr;
            };

            // The place is never the base, so a dispatch handing the seam its own argument
            // fails every comparison below.
            TEST_F(SysPeriphPlace, a_holder_reaches_each_seam_with_the_recorded_base)
            {
                hold_device();
                EXPECT_EQ(disable(PLACE), 0);
                ASSERT_EQ(g_periph_disables, 1u);
                EXPECT_EQ(g_periph_disabled[0], WINDOW);

                g_periph_disable_rc = -KOS_EBUSY;
                EXPECT_EQ(disable(PLACE), -KOS_EBUSY) << "the seam's refusal is the caller's";
                EXPECT_EQ(g_periph_disables, 2u);

                EXPECT_EQ(enable(PLACE), 0);
                EXPECT_EQ(g_periph.enables, 1u);
                EXPECT_EQ(g_periph.base, WINDOW);

                g_periph.base = 0;
                EXPECT_EQ(clock(PLACE), STUB_PERIPH_CLOCK_HZ);
                EXPECT_EQ(g_periph.clocks, 1u);
                EXPECT_EQ(g_periph.base, WINDOW);

                g_periph.base = 0;
                EXPECT_EQ(write(PLACE, 0x10u, 0xA5u), 0);
                EXPECT_EQ(g_periph.writes, 1u);
                EXPECT_EQ(g_periph.base, WINDOW);
                EXPECT_EQ(g_periph.offset, 0x10u);
                EXPECT_EQ(g_periph.value, 0xA5u);
            }

            TEST_F(SysPeriphPlace, a_place_with_no_device_window_is_a_bad_handle)
            {
                EXPECT_EQ(disable(PLACE), -KOS_EBADF) << "no window at all";
                EXPECT_EQ(enable(PLACE), -KOS_EBADF);
                EXPECT_EQ(write(PLACE, 0), -KOS_EBADF);
                EXPECT_EQ(clock(PLACE), 0u);

                ASSERT_TRUE(caller_->task->set.add_window(WINDOW, SIZE, MEMORY, PLACE, 0));
                EXPECT_EQ(disable(PLACE), -KOS_EBADF) << "a memory window at the place";
                EXPECT_EQ(enable(PLACE), -KOS_EBADF);
                EXPECT_EQ(write(PLACE, 0), -KOS_EBADF);
                EXPECT_EQ(clock(PLACE), 0u);

                ASSERT_TRUE(caller_->task->set.add_window(WINDOW + SIZE, SIZE, DEVICE, 0, 0));
                EXPECT_EQ(disable(1), -KOS_EBADF) << "the place beside a device window";
                EXPECT_EQ(disable(KICKOS_MAX_THREAD_WINDOWS), -KOS_EBADF) << "past every list";
                EXPECT_EQ(disable(WINDOW + SIZE), -KOS_EBADF) << "a held base is no place";
                EXPECT_EQ(enable(WINDOW + SIZE), -KOS_EBADF);
                EXPECT_EQ(write(WINDOW + SIZE, 0), -KOS_EBADF);
                EXPECT_EQ(clock(WINDOW + SIZE), 0u);
#if UINTPTR_MAX > 0xFFFFFFFFu
                uintptr_t const past = (static_cast<uintptr_t>(1) << 32) | KICKOS_MAX_THREAD_WINDOWS;
                EXPECT_EQ(disable(past), -KOS_EBADF) << "past every list by its low half";
                EXPECT_EQ(clock(past), 0u);
#endif
                EXPECT_EQ(seam_calls(), 0u) << "a refusal reaches no seam";
            }

            TEST_F(SysPeriphPlace, a_register_is_whole_inside_the_window_or_invalid)
            {
                hold_device();
                EXPECT_EQ(write(PLACE, SIZE - 4u), 0) << "the window's last word";
                EXPECT_EQ(g_periph.writes, 1u);
                EXPECT_EQ(g_periph.offset, SIZE - 4u);

                EXPECT_EQ(write(PLACE, SIZE), -KOS_EINVAL) << "the first word past it";
                EXPECT_EQ(write(PLACE, SIZE + 0x1000u), -KOS_EINVAL);
                // offset + 4 wraps to 0 in 32 bits, which a bound written as a sum admits.
                EXPECT_EQ(write(PLACE, 0xFFFFFFFCu), -KOS_EINVAL);
                EXPECT_EQ(g_periph.writes, 1u) << "a refusal reaches no seam";
            }

#if UINTPTR_MAX > 0xFFFFFFFFu
            // The low half of each argument is what the call checks, and what the chip is given.
            TEST_F(SysPeriphPlace, a_register_write_is_the_low_half_of_its_arguments)
            {
                uintptr_t const high = static_cast<uintptr_t>(1) << 32;
                hold_device();
                EXPECT_EQ(write(high | PLACE, high | 0x10u, high | 0xA5u), 0);
                EXPECT_EQ(g_periph.writes, 1u);
                EXPECT_EQ(g_periph.offset, 0x10u);
                EXPECT_EQ(g_periph.value, 0xA5u);
                EXPECT_EQ(write(high | PLACE, high | SIZE), -KOS_EINVAL) << "past the window";
                EXPECT_EQ(static_cast<int>(syscall_dispatch(KOS_SYS_PERIPH_REG_WRITE, PLACE, 0, 0xA5u,
                                                            high | KOS_WINDOW_DEVICE, 0)),
                          0);
                EXPECT_EQ(g_periph.writes, 2u);
                EXPECT_EQ(disable(high | PLACE), 0);
            }
#endif

            // The place holds a device window: the call says which kind of window it means, so a
            // byte meant for a port never lands in a register.
            TEST_F(SysPeriphPlace, a_port_write_reaches_no_device_window)
            {
                hold_device();
                EXPECT_EQ(static_cast<int>(syscall_dispatch(KOS_SYS_PERIPH_REG_WRITE, PLACE, 0,
                                                            0xA5u, KOS_WINDOW_PORTS, 0)),
                          -KOS_ENOSYS);
                EXPECT_EQ(static_cast<int>(syscall_dispatch(KOS_SYS_PERIPH_REG_WRITE, PLACE, 0,
                                                            0xA5u, KOS_WINDOW_MEMORY, 0)),
                          -KOS_EINVAL)
                    << "nor does a write of a kind the call does not take";
                EXPECT_EQ(g_periph.writes, 0u);
            }

            TEST_F(SysPeriphPlace, a_misaligned_offset_is_invalid_whatever_the_place)
            {
                EXPECT_EQ(write(PLACE, 0x2u), -KOS_EINVAL) << "no window at the place";
                EXPECT_EQ(write(KICKOS_MAX_THREAD_WINDOWS, 0x1u), -KOS_EINVAL);
                hold_device();
                EXPECT_EQ(write(PLACE, 0x2u), -KOS_EINVAL) << "a held window";
                EXPECT_EQ(write(PLACE, SIZE + 0x3u), -KOS_EINVAL) << "and outside it";
                EXPECT_EQ(g_periph.writes, 0u);
            }
        }
    }
}
