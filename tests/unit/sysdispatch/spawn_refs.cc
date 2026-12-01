// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A spawn refused at an object's reference ceiling takes back every reference it took before
// it, bumps none at or past the refused one, and hands back its thread slot and kernel stack.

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
    constexpr int GRANTS = 3;

    struct alignas(kickos::testfix::REGION_MIN) GrantBlock
    {
        kos_thread_params p;
        kos_cap_grant grants[GRANTS];
        kos_thread_t out;
    };
    GrantBlock g_refs;

    constexpr kos_thread_t UNWRITTEN = 0x5A5A5A5Au;

    void entry(void*) {}
}

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            struct SlotState
            {
                ThreadState state;
                uint16_t gen;
                uint16_t gen_hi;
            };

            class SpawnRefs : public KSeam
            {
              protected:
                void SetUp() override
                {
                    KSeam::SetUp();
                    g_arena_used = 0;
                }

                // The spawner, holding one SIGNAL|TRANSFER capability on each of GRANTS endpoints, every
                // endpoint at one reference.
                Thread* spawner_with_grants()
                {
                    Kernel& k = kernel();
                    Thread* const spawner = seat_pool(2, 5);
                    join_task(spawner, task(0));
                    attach_caps(spawner, KICKOS_SEAM_CAP_WIDTH);
                    k.current(kickos_kernel_core()) = spawner;
                    EXPECT_TRUE(spawner->mpu.add(reinterpret_cast<uintptr_t>(&g_refs),
                                                 sizeof(g_refs), ARCH_MPU_R | ARCH_MPU_W));
                    IrqLock lock;
                    for (int g = 0; g < GRANTS; g++)
                    {
                        Endpoint* const ep = endpoint();
                        idx_[g] = k.endpoints.index_of(ep);
                        int const obj = k.endpoints.handle_for(idx_[g]);
                        k.endpoints.refs()[idx_[g]] = 1;
                        int const at = KICKOS_CAP_FIRST_DYNAMIC + g;
                        CapEntry const* const e = cap_install_at(
                            spawner, at, obj, CapType::CAP_ENDPOINT, CAP_SIGNAL | CAP_TRANSFER,
                            KCAP_BADGE_NONE);
                        EXPECT_NE(e, nullptr);
                        g_refs.grants[g].source_cap =
                            (static_cast<uint32_t>(e->gen) << KCAP_INDEX_BITS)
                            | static_cast<uint32_t>(at);
                        g_refs.grants[g].rights_mask = KOS_CAP_SIGNAL;
                    }
                    return spawner;
                }

                int spawn(int grants = GRANTS)
                {
                    kos_thread_params& p = g_refs.p;
                    p = {};
                    p.entry = entry;
                    p.name = "refs";
                    p.prio = 1;
                    p.caps = g_refs.grants;
                    p.cap_count = static_cast<uint8_t>(grants);
                    g_refs.out = UNWRITTEN;
                    return thread_create_call(&p, reinterpret_cast<uintptr_t>(&g_refs.out));
                }

                uint8_t refs(int g) const { return kernel().endpoints.refs()[idx_[g]]; }

                void snapshot()
                {
                    Kernel& k = kernel();
                    for (int i = 0; i < KICKOS_SEAM_THREAD_SLOTS; i++)
                    {
                        slots_[i] = {k.threads.slots()[i].state, k.threads.gen()[i],
                                     k.threads.gen_hi()[i]};
                    }
                    stack_ = &g_arena[g_arena_used];
                }

                // Every thread slot as snapshot() saw it, and the refused spawn's kernel stack
                // the next one the pool hands out.
                void expect_handed_back()
                {
                    Kernel& k = kernel();
                    for (int i = 0; i < KICKOS_SEAM_THREAD_SLOTS; i++)
                    {
                        EXPECT_EQ(k.threads.slots()[i].state, slots_[i].state) << "slot " << i;
                        EXPECT_EQ(k.threads.gen()[i], slots_[i].gen) << "slot " << i;
                        EXPECT_EQ(k.threads.gen_hi()[i], slots_[i].gen_hi) << "slot " << i;
                    }
                    EXPECT_EQ(k.threads.stack_pop(), stack_) << "the kernel stack was kept";
                    EXPECT_EQ(k.threads.stack_pop(), nullptr);
                    k.threads.stack_push(stack_);
                }

                int idx_[GRANTS] = {};
                SlotState slots_[KICKOS_SEAM_THREAD_SLOTS] = {};
                void* stack_ = nullptr;
            };
        }

        TEST_F(SpawnRefs, the_last_grant_at_its_ceiling_undoes_the_grants_before_it)
        {
            (void)spawner_with_grants();
            kernel().endpoints.refs()[idx_[GRANTS - 1]] = UINT8_MAX;
            snapshot();
            EXPECT_EQ(spawn(), -KOS_EOVERFLOW);
            EXPECT_EQ(g_refs.out, UNWRITTEN);
            for (int g = 0; g < GRANTS - 1; g++)
            {
                EXPECT_EQ(refs(g), 1u) << "grant " << g << " kept the refused spawn's reference";
            }
            EXPECT_EQ(refs(GRANTS - 1), UINT8_MAX) << "the refused grant was dropped";
            expect_handed_back();

            kernel().endpoints.refs()[idx_[GRANTS - 1]] = 1;
            ASSERT_EQ(spawn(), 0) << "the refusal left something the next spawn needs";
            for (int g = 0; g < GRANTS; g++)
            {
                EXPECT_EQ(refs(g), 2u) << "grant " << g;
            }
        }

        TEST_F(SpawnRefs, a_middle_grant_at_its_ceiling_leaves_the_later_grant_untouched)
        {
            (void)spawner_with_grants();
            kernel().endpoints.refs()[idx_[1]] = UINT8_MAX;
            snapshot();
            EXPECT_EQ(spawn(), -KOS_EOVERFLOW);
            EXPECT_EQ(refs(0), 1u);
            EXPECT_EQ(refs(1), UINT8_MAX);
            EXPECT_EQ(refs(2), 1u);
            expect_handed_back();
        }

        TEST_F(SpawnRefs, a_standard_output_at_its_ceiling_undoes_every_grant)
        {
            Thread* const spawner = spawner_with_grants();
            Kernel& k = kernel();
            Endpoint* const ep = endpoint();
            int const idx = k.endpoints.index_of(ep);
            int const obj = k.endpoints.handle_for(idx);
            {
                IrqLock lock;
                k.endpoints.refs()[idx] = 1;
                ASSERT_TRUE(cap_stdout_far_seat(spawner, obj, lock));
                k.endpoints.refs()[idx] = UINT8_MAX;
            }
            snapshot();
            // One grant short of the grants: the standard output's endpoint fills the task's budget.
            EXPECT_EQ(spawn(GRANTS - 1), -KOS_EOVERFLOW);
            EXPECT_EQ(g_refs.out, UNWRITTEN);
            for (int g = 0; g < GRANTS - 1; g++)
            {
                EXPECT_EQ(refs(g), 1u) << "grant " << g << " kept the refused spawn's reference";
            }
            EXPECT_EQ(k.endpoints.refs()[idx], UINT8_MAX);
            expect_handed_back();
        }
    }
}
