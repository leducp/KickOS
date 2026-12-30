// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A spawn's name: no control byte of it reaches a record, and one the caller cannot read whole is
// no name.

#include <string.h>

#include <kickos/cap.h>
#include <kickos/endpoint.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/sched.h>
#include <kickos/task.h>
#include <kickos/thread.h>

#include "kseam_test.h"
#include "region_seam.h"
#include "syscall_internal.h"

namespace
{
    // The params and the name a spawn names lie in a region the spawner holds.
    struct alignas(kickos::testfix::REGION_MIN) GrantBlock
    {
        kos_thread_params p;
        kos_thread_t out;
        char name[kickos::KICKOS_THREAD_NAME_MAX];
    };
    GrantBlock g_grants;

    void entry(void*) {}
}

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            // The arena is the seam's and outlives reset(), so an earlier case's stacks are given
            // back here.
            class SpawnBadge : public KSeam
            {
              protected:
                void SetUp() override
                {
                    KSeam::SetUp();
                    g_arena_used = 0;
                }
            };
        }

        // The name reaches fault and panic records, so a byte that would move the console's
        // cursor reaches them as '?'.
        TEST_F(SpawnBadge, a_spawned_thread_s_name_carries_no_control_byte)
        {
            Kernel& k = kernel();
            Thread* const spawner = seat_pool(2, 5);
            join_task(spawner, task(0));
            attach_caps(spawner, KICKOS_SEAM_CAP_WIDTH);
            k.current(kickos_kernel_core()) = spawner;
            ASSERT_TRUE(spawner->task->set.add(reinterpret_cast<uintptr_t>(&g_grants), sizeof(g_grants),
                                         ARCH_MPU_R | ARCH_MPU_W));
            static char const forged[] = "a\n=== PANIC\x1b\x7f";
            static_assert(sizeof(forged) <= KICKOS_THREAD_NAME_MAX);
            memcpy(g_grants.name, forged, sizeof(forged));
            kos_thread_params& p = g_grants.p;
            p = {};
            p.entry = entry;
            p.name = g_grants.name;
            p.prio = 1;
            ASSERT_EQ(thread_create_call(&p, reinterpret_cast<uintptr_t>(&g_grants.out)), 0);
            Thread* child = nullptr;
            {
                IrqLock lock;
                child = k.threads.resolve(g_grants.out);
            }
            ASSERT_NE(child, nullptr);
            EXPECT_STREQ(child->name, "a?=== PANIC??");
        }

        // The block's last bytes, with no NUL before what the caller cannot read.
        TEST_F(SpawnBadge, a_name_the_caller_cannot_read_whole_is_no_name)
        {
            Kernel& k = kernel();
            Thread* const spawner = seat_pool(2, 5);
            join_task(spawner, task(0));
            attach_caps(spawner, KICKOS_SEAM_CAP_WIDTH);
            k.current(kickos_kernel_core()) = spawner;
            ASSERT_TRUE(spawner->task->set.add(reinterpret_cast<uintptr_t>(&g_grants), sizeof(g_grants),
                                         ARCH_MPU_R | ARCH_MPU_W));
            char* const last = reinterpret_cast<char*>(&g_grants) + sizeof(g_grants) - 2u;
            memset(last, 'x', 2u);
            kos_thread_params& p = g_grants.p;
            p = {};
            p.entry = entry;
            p.name = last;
            p.prio = 1;
            ASSERT_EQ(thread_create_call(&p, reinterpret_cast<uintptr_t>(&g_grants.out)), 0)
                << "a bad name refuses nothing";
            Thread* child = nullptr;
            {
                IrqLock lock;
                child = k.threads.resolve(g_grants.out);
            }
            ASSERT_NE(child, nullptr);
            EXPECT_STREQ(child->name, "user");
        }
    }
}
