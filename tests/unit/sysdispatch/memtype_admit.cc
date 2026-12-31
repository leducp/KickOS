// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A create's window admission of a memory type, over the REAL system-call and address-space
// layers at the translating posture: where a page entry carries no type, the frames' own address
// decides it, and a type the backend cannot give is refused as unsupported, apart from a window
// the kernel holds or one mapped with another type.

#include "../common/seam_pools.h"

#include <stdint.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>

#include <gtest/gtest.h>

#include "host_aspace.h"
#include "stub_seam.h"
#include "sys_fixture.h"
#include "syscall_internal.h"

extern "C"
{
    alignas(4096) unsigned char g_sys_image[SYS_IMAGE_BYTES];
}

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            class MemtypeAdmit : public SysFixture
            {
              protected:
                void TearDown() override
                {
                    g_device_reserved = false;
                    SysFixture::TearDown();
                }

                int32_t create_with_device(Thread** entry = nullptr)
                {
                    // Main's user pages handed over: the entry's calls write them.
                    kos_task_params* const p = task_params(MAIN_PARAMS, user_, USER_PAGES * G, 0);
                    *host<kos_window>(uva(MAIN_PARAMS, WINDOWS_AT)) = {reinterpret_cast<void*>(
                        STUB_DEVICE_BASE), static_cast<uint32_t>(STUB_DEVICE_SIZE), 0u, KOS_WINDOW_DEVICE, 0u};
                    p->windows = reinterpret_cast<kos_window const*>(uva(MAIN_PARAMS, WINDOWS_AT));
                    p->window_count = 1;
                    kos_task_t t = KOS_TASK_NONE;
                    int32_t const rc = create_staged(main_, MAIN_PARAMS, MAIN_OUT, &t);
                    if (entry != nullptr)
                    {
                        *entry = entry_of(t);
                    }
                    return rc;
                }
            };

            TEST_F(MemtypeAdmit, uncached_ram_an_untyped_entry_cannot_take_is_unsupported)
            {
                uintptr_t const blk = reserve(main_, G, 0);
                ASSERT_NE(blk, 0u);
                untyped_entries(true);
                kos_task_t t = KOS_TASK_NONE;
                EXPECT_EQ(window_task(main_, blk, G, KOS_WINDOW_UNCACHED, &t), -KOS_ENOTSUP);
                EXPECT_EQ(t, KOS_TASK_NONE);
            }

            TEST_F(MemtypeAdmit, uncached_window_over_cached_ram_is_busy_where_entries_type_it)
            {
                uintptr_t const blk = reserve(main_, G, 0);
                ASSERT_NE(blk, 0u);
                kos_task_t t = KOS_TASK_NONE;
                EXPECT_EQ(window_task(main_, blk, G, KOS_WINDOW_UNCACHED, &t), -KOS_EBUSY);
            }

            // The ABI's refusal order puts the declaration's rights, its ceiling included, before the
            // windows.
            TEST_F(MemtypeAdmit, a_ceiling_past_the_creators_answers_before_the_window)
            {
                uintptr_t const blk = reserve(main_, G, 0);
                ASSERT_NE(blk, 0u);
                task_->prio_ceiling = 1;
                kos_task_t t = KOS_TASK_NONE;
                EXPECT_EQ(window_task(main_, blk, G, KOS_WINDOW_UNCACHED, &t), -KOS_EPERM);
                EXPECT_EQ(t, KOS_TASK_NONE);
            }

            TEST_F(MemtypeAdmit, a_device_window_is_admitted_where_the_backend_maps_device_memory)
            {
                EXPECT_EQ(create_with_device(), 0);
            }

            TEST_F(MemtypeAdmit, a_create_refused_at_a_later_window_holds_none_of_the_earlier_ones)
            {
                uintptr_t const blk = reserve(main_, G, 0);
                ASSERT_NE(blk, 0u);
                Domain* const own = thread_domain(main_);
                uint16_t const refs = domain_refcount(own);
                kos_window const device = {reinterpret_cast<void*>(STUB_DEVICE_BASE), static_cast<uint32_t>(STUB_DEVICE_SIZE), 0u, KOS_WINDOW_DEVICE, 0u};
                kos_task_params* const p = task_params(MAIN_PARAMS, 0, 0, 0);
                kos_window* const list = host<kos_window>(uva(MAIN_PARAMS, WINDOWS_AT));
                list[0] = {reinterpret_cast<void*>(blk), static_cast<uint32_t>(G), 0u, KOS_WINDOW_MEMORY, 0u};
                list[1] = device;
                list[2] = device;
                p->windows = reinterpret_cast<kos_window const*>(uva(MAIN_PARAMS, WINDOWS_AT));
                p->window_count = 3;
                kos_task_t t = KOS_TASK_NONE;
                EXPECT_EQ(create_staged(main_, MAIN_PARAMS, MAIN_OUT, &t), -KOS_EBUSY)
                    << "one list named a device twice";
                EXPECT_TRUE(dev_window_free(STUB_DEVICE_BASE, STUB_DEVICE_SIZE))
                    << "a task that never was holds the device";
                EXPECT_EQ(domain_ranges(own)->at_base(blk)->lends, 0u);
                EXPECT_EQ(domain_refcount(own), refs) << "the refused task's space holds its creator's";
            }

            TEST_F(MemtypeAdmit, a_device_window_needs_a_creator_with_the_memory_authority)
            {
                testfix::seat_authority(main_, AUTH_TASKS);
                EXPECT_EQ(create_with_device(), -KOS_EPERM);
            }

            TEST_F(MemtypeAdmit, a_device_window_the_backend_cannot_type_is_unsupported)
            {
                refuse_device_type(true);
                EXPECT_EQ(create_with_device(), -KOS_ENOTSUP);
            }

            TEST_F(MemtypeAdmit, a_device_window_over_the_kernels_own_device_is_not_permitted)
            {
                g_device_reserved = true;
                EXPECT_EQ(create_with_device(), -KOS_EPERM);
            }

            // The window is reached at an address the kernel chose, and the seams are handed
            // the block's physical base, which is neither that address nor the place.
            TEST_F(MemtypeAdmit, a_peripheral_call_hands_the_seam_the_physical_base)
            {
                Thread* child = nullptr;
                ASSERT_EQ(create_with_device(&child), 0);
                ASSERT_NE(child, nullptr);
                ASSERT_EQ(err(call_as(child, KOS_SYS_WINDOW_GET, 0, uva(EDIT_OUT))), 0);
                uintptr_t const win = reinterpret_cast<uintptr_t>(host<kos_window>(uva(EDIT_OUT))->address);
                ASSERT_NE(win, STUB_DEVICE_BASE) << "the fixture stopped translating the window";

                g_periph = {};
                uint32_t const disables = g_periph_disables;
                EXPECT_EQ(err(call_as(child, KOS_SYS_PERIPH_DISABLE, 0)), 0);
                ASSERT_EQ(g_periph_disables, disables + 1u);
                EXPECT_EQ(g_periph_disabled[disables], STUB_DEVICE_BASE);

                EXPECT_EQ(err(call_as(child, KOS_SYS_PERIPH_ENABLE, 0)), 0);
                EXPECT_EQ(g_periph.enables, 1u);
                EXPECT_EQ(g_periph.base, STUB_DEVICE_BASE);

                g_periph.base = 0;
                EXPECT_EQ(call_as(child, KOS_SYS_PERIPH_CLOCK_HZ, 0), STUB_PERIPH_CLOCK_HZ);
                EXPECT_EQ(g_periph.base, STUB_DEVICE_BASE);

                g_periph.base = 0;
                EXPECT_EQ(err(call_as(child, KOS_SYS_PERIPH_REG_WRITE, 0,
                                      STUB_DEVICE_SIZE - 4u, 0x5Au)), 0);
                EXPECT_EQ(g_periph.base, STUB_DEVICE_BASE);
                EXPECT_EQ(g_periph.offset, STUB_DEVICE_SIZE - 4u);
                EXPECT_EQ(err(call_as(child, KOS_SYS_PERIPH_REG_WRITE, 0, STUB_DEVICE_SIZE)),
                          -KOS_EINVAL);

                // The device's base names nothing: a place is an index.
                EXPECT_EQ(err(call_as(child, KOS_SYS_PERIPH_ENABLE, STUB_DEVICE_BASE)), -KOS_EBADF);
                EXPECT_EQ(err(call_as(child, KOS_SYS_PERIPH_ENABLE, 1)), -KOS_EBADF);
                EXPECT_EQ(err(call_as(main_, KOS_SYS_PERIPH_ENABLE, 0)), -KOS_EBADF)
                    << "the creator's task holds no window";
                EXPECT_EQ(g_periph.enables, 1u);
            }

            TEST_F(MemtypeAdmit, a_window_get_tells_an_empty_place_from_a_bad_out_pointer)
            {
                Thread* child = nullptr;
                ASSERT_EQ(create_with_device(&child), 0);
                ASSERT_NE(child, nullptr);
                EXPECT_EQ(err(call_as(child, KOS_SYS_WINDOW_GET, 0, uva(EDIT_OUT))), 0);
                EXPECT_EQ(err(call_as(child, KOS_SYS_WINDOW_GET, 1, uva(EDIT_OUT))), -KOS_EBADF);
                EXPECT_EQ(err(call_as(child, KOS_SYS_WINDOW_GET, KICKOS_MAX_THREAD_WINDOWS,
                                      uva(EDIT_OUT))), -KOS_EBADF);
                EXPECT_EQ(err(call_as(main_, KOS_SYS_WINDOW_GET, 0, uva(EDIT_OUT))), -KOS_EBADF);
                // The pointer answers first, whatever the place.
                EXPECT_EQ(err(call_as(child, KOS_SYS_WINDOW_GET, 0, 0)), -KOS_EFAULT);
                EXPECT_EQ(err(call_as(child, KOS_SYS_WINDOW_GET, 1, 0)), -KOS_EFAULT);
                EXPECT_EQ(err(call_as(child, KOS_SYS_WINDOW_GET, 0, uva(EDIT_OUT) + 1u)),
                          -KOS_EFAULT);
                EXPECT_EQ(err(call_as(child, KOS_SYS_WINDOW_GET, 1, uva(EDIT_OUT) + 1u)),
                          -KOS_EFAULT);
                EXPECT_EQ(err(call_as(child, KOS_SYS_WINDOW_GET, 0, STUB_DEVICE_BASE)),
                          -KOS_EFAULT) << "an address no range of the caller covers";
            }

            TEST_F(MemtypeAdmit, a_device_window_answers_no_kernel_access)
            {
                Thread* child = nullptr;
                ASSERT_EQ(create_with_device(&child), 0);
                ASSERT_NE(child, nullptr);
                ASSERT_EQ(err(call_as(child, KOS_SYS_WINDOW_GET, 0, uva(EDIT_OUT))), 0);
                uintptr_t const win = reinterpret_cast<uintptr_t>(host<kos_window>(uva(EDIT_OUT))->address);
                ASSERT_NE(win, 0u);
                EXPECT_EQ(err(call_as(child, KOS_SYS_KCONSOLE_WRITE, win, 4)), -KOS_EFAULT)
                    << "a console write read the device";
                EXPECT_EQ(err(call_as(child, KOS_SYS_WINDOW_GET, 0, win)), -KOS_EFAULT)
                    << "an out word was written to the device";
                // The acquire's own refusal answers the calls above alike, so ask admission direct.
                running() = child;
                bool const readable = user_readable_ok(win, 4);
                bool const writable = user_writable_ok(win, 4);
                // The receive buffer's check; IPC itself is a stub here.
                bool const both = user_readable_and_writable_ok(win, 4, 4);
                running() = main_;
                EXPECT_FALSE(readable) << "a read was admitted on the device";
                EXPECT_FALSE(writable) << "a write was admitted on the device";
                EXPECT_FALSE(both) << "a receive buffer was admitted on the device";
            }
        }
    }
}
