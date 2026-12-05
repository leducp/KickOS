// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A kernel copy at two kernel cores over the REAL kernel/syscall/syscall_mem.cc: one into or out
// of a space other than the running thread's own dies unless the kernel lock is held, and one of
// the running thread's own space stands without it.

#include <kickos/word.h>

#include <stdint.h>

#include "sys_fixture.h"

#if not KICKOS_HAVE_ASPACE or KICKOS_KERNEL_CORES != 2 or not KICKOS_DEBUG
#error "this gate's posture is a translating backend at two kernel cores with debug asserts"
#endif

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
            constexpr char const* UNLOCKED_FOREIGN =
                "debug assert: space == nullptr or arch_kernel_lock_held";

            // main's space is the foreign one: the running thread is the entry thread of a task
            // main created.
            class ForeignCopy : public SysFixture
            {
              protected:
                void SetUp() override
                {
                    SysFixture::SetUp();
                    kos_task_t const h = new_task(main_, 0, 0, 0);
                    ASSERT_NE(h, KOS_TASK_NONE);
                    other_ = entry_of(h);
                    ASSERT_NE(other_, nullptr);
                    ASSERT_NE(user_space_of(other_), user_space_of(main_));
                    va_ = uva(MAIN_OUT, VA_WORD_AT);
                    *host<uintptr_t>(va_) = 0;
                }

                // At two kernel cores a release reseats a space, which only the lock may do.
                void TearDown() override
                {
                    {
                        IrqLock lock;
                        for (Domain& d : kernel().domains())
                        {
                            if (d.space != nullptr)
                            {
                                aspace_release(d.space, &d.ranges);
                                d.space = nullptr;
                            }
                        }
                    }
                    SysFixture::TearDown();
                }

                bool word_as(Thread* t, uintptr_t value)
                {
                    Thread* const was = running();
                    running() = t;
                    bool const ok = kaccess_word_to_user(user_space_of(main_), va_, &value);
                    running() = was;
                    return ok;
                }

                bool to_as(Thread* t, uintptr_t value)
                {
                    Thread* const was = running();
                    running() = t;
                    bool const ok =
                        kaccess_to_user(user_space_of(main_), va_, &value, sizeof(value));
                    running() = was;
                    return ok;
                }

                bool from_as(Thread* t, uintptr_t* value)
                {
                    Thread* const was = running();
                    running() = t;
                    bool const ok =
                        kaccess_from_user(value, user_space_of(main_), va_, sizeof(*value));
                    running() = was;
                    return ok;
                }

                uint32_t* get_as(Thread* t, WordRef const& w)
                {
                    Thread* const was = running();
                    running() = t;
                    uint32_t* const p = kaccess_word_get(w);
                    running() = was;
                    return p;
                }

                uintptr_t read() const
                {
                    return *host<uintptr_t>(va_);
                }

                Thread* other_ = nullptr;
                uintptr_t va_ = 0;
            };
        }

        TEST_F(ForeignCopy, an_unlocked_copy_of_the_running_thread_s_own_space_stands)
        {
            ASSERT_TRUE(word_as(main_, 0x11u));
            EXPECT_EQ(read(), 0x11u);
            ASSERT_TRUE(to_as(main_, 0x12u));
            EXPECT_EQ(read(), 0x12u);
            uintptr_t got = 0;
            ASSERT_TRUE(from_as(main_, &got));
            EXPECT_EQ(got, 0x12u);
            WordRef w;
            w.space = user_space_of(main_);
            w.va = va_;
            uint32_t* const p = get_as(main_, w);
            ASSERT_NE(p, nullptr);
            kaccess_word_put(w);
        }

        TEST_F(ForeignCopy, a_locked_copy_of_a_foreign_space_stands)
        {
            {
                IrqLock lock;
                ASSERT_TRUE(word_as(other_, 0x21u));
            }
            EXPECT_EQ(read(), 0x21u)
                << "the copy did not land, so the death arms prove nothing about the lock: they "
                   "would die on any copy at all";
            uintptr_t got = 0;
            {
                IrqLock lock;
                ASSERT_TRUE(to_as(other_, 0x22u));
                ASSERT_TRUE(from_as(other_, &got));
            }
            EXPECT_EQ(got, 0x22u);
        }

        TEST_F(ForeignCopy, an_unlocked_word_store_into_a_foreign_space_dies)
        {
            KICKOS_EXPECT_PANIC((void)word_as(other_, 0x31u), UNLOCKED_FOREIGN);
        }

        TEST_F(ForeignCopy, an_unlocked_copy_into_a_foreign_space_dies)
        {
            KICKOS_EXPECT_PANIC((void)to_as(other_, 0x32u), UNLOCKED_FOREIGN);
        }

        TEST_F(ForeignCopy, an_unlocked_copy_out_of_a_foreign_space_dies)
        {
            uintptr_t got = 0;
            KICKOS_EXPECT_PANIC((void)from_as(other_, &got), UNLOCKED_FOREIGN);
        }

        TEST_F(ForeignCopy, an_unlocked_word_hold_of_a_foreign_space_dies)
        {
            WordRef w;
            w.space = user_space_of(main_);
            w.va = va_;
            KICKOS_EXPECT_PANIC((void)get_as(other_, w), UNLOCKED_FOREIGN);
        }
    }
}
