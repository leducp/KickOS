// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A spawn refused at an object's reference ceiling takes back every reference it took before
// it, bumps none at or past the refused one, and hands back its thread slot and kernel stack.
// Two grants on one slot are refused with nothing taken, and the handout right alone lets a spawn
// hand out the right to receive.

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
    constexpr int GRANTS = 3;

    struct alignas(kickos::testfix::REGION_MIN) GrantBlock
    {
        kos_thread_params p;
        kos_cap_grant grants[GRANTS];
        uint16_t dest[GRANTS];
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

                // `dest` null leaves every grant at its default index.
                int spawn(int grants = GRANTS, uint16_t const* dest = nullptr)
                {
                    kos_thread_params& p = g_refs.p;
                    p = {};
                    p.entry = entry;
                    p.name = "refs";
                    p.prio = 1;
                    p.caps = g_refs.grants;
                    p.cap_count = static_cast<uint8_t>(grants);
                    p.cap_dest = dest;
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

        TEST_F(SpawnRefs, two_grants_on_one_slot_are_refused_and_take_nothing)
        {
            (void)spawner_with_grants();
            constexpr uint16_t FREE = KOS_SPAWN_DELEGATED_CAP0 + GRANTS;
            // The last names the default index of the grant before it.
            uint16_t const clashes[][GRANTS] = {
                {FREE, 0, FREE}, {0, FREE, FREE}, {0, 0, KOS_SPAWN_DELEGATED_CAP0 + 1}};
            for (auto const& clash : clashes)
            {
                memcpy(g_refs.dest, clash, sizeof(clash));
                snapshot();
                EXPECT_EQ(spawn(GRANTS, g_refs.dest), -KOS_EINVAL);
                EXPECT_EQ(g_refs.out, UNWRITTEN);
                for (int g = 0; g < GRANTS; g++)
                {
                    EXPECT_EQ(refs(g), 1u) << "grant " << g << " kept a reference";
                }
            }
            uint16_t const apart[GRANTS] = {FREE, 0, 0};
            memcpy(g_refs.dest, apart, sizeof(apart));
            EXPECT_EQ(spawn(GRANTS, g_refs.dest), 0) << "three slots, one of them named";
        }

        // Every entry is checked before the slots are compared.
        TEST_F(SpawnRefs, a_bad_grant_answers_ahead_of_two_on_one_slot)
        {
            Thread* const spawner = spawner_with_grants();
            g_refs.dest[0] = KOS_SPAWN_DELEGATED_CAP0;
            g_refs.dest[1] = KOS_SPAWN_DELEGATED_CAP0;
            g_refs.dest[2] = 0;
            cap_slot(spawner->caps, KICKOS_CAP_FIRST_DYNAMIC + 2)->rights = CAP_SIGNAL;
            EXPECT_EQ(spawn(GRANTS, g_refs.dest), -KOS_EACCES);
            g_refs.grants[2].source_cap = KCAP_INVALID;
            EXPECT_EQ(spawn(GRANTS, g_refs.dest), -KOS_EBADF);
        }

        // The capabilities are the last argument asked, and their list is asked before their slots.
        TEST_F(SpawnRefs, the_capabilities_answer_after_every_other_argument)
        {
            Thread* const spawner = spawner_with_grants();
            uintptr_t const outside = reinterpret_cast<uintptr_t>(&g_refs + 1);
            uintptr_t const out = reinterpret_cast<uintptr_t>(&g_refs.out);
            kos_thread_params& p = g_refs.p;
            ASSERT_EQ(spawn(), 0) << "fixture: every argument is good";
            p.caps = reinterpret_cast<kos_cap_grant const*>(outside);
            p.cap_dest = reinterpret_cast<uint16_t const*>(outside + 1u);
            EXPECT_EQ(thread_create_call(&p, out), -KOS_EFAULT) << "the list, then the slots";
            p.caps = g_refs.grants;
            EXPECT_EQ(thread_create_call(&p, out), -KOS_EINVAL) << "a misaligned slot list";
            p.cap_dest = reinterpret_cast<uint16_t const*>(outside);
            EXPECT_EQ(thread_create_call(&p, out), -KOS_EFAULT);
            p.caps = nullptr;
            EXPECT_EQ(thread_create_call(&p, out), -KOS_EINVAL);
            p.caps = reinterpret_cast<kos_cap_grant const*>(outside);
            p.cap_count = KICKOS_MAX_SPAWN_GRANTS + 1;
            EXPECT_EQ(thread_create_call(&p, out), -KOS_EINVAL) << "the count, then the list";

            p.cap_count = GRANTS;
            spawner->authority = 0;
            p.authority = KOS_AUTH_MEMORY;
            EXPECT_EQ(thread_create_call(&p, out), -KOS_EPERM) << "the authority word goes first";
            p.windows = reinterpret_cast<kos_window const*>(outside);
            p.window_count = 1;
            p.authority = ~0u;
            EXPECT_EQ(thread_create_call(&p, out), -KOS_EFAULT) << "and the windows before it";
            p.prio = 0;
            EXPECT_EQ(thread_create_call(&p, out), -KOS_EINVAL) << "and the priority before them";
        }

        TEST_F(SpawnRefs, only_the_handout_right_hands_out_the_right_to_receive)
        {
            Thread* const spawner = spawner_with_grants();
            Kernel& k = kernel();
            Endpoint* const ep = k.endpoints.at(idx_[0]);
            CapEntry* const source = cap_slot(spawner->caps, KICKOS_CAP_FIRST_DYNAMIC);
            ep->recv_holders = 0;
            g_refs.grants[0].rights_mask = KOS_CAP_WAIT;
            EXPECT_EQ(spawn(1), -KOS_EACCES) << "a right its source lacks";
            EXPECT_EQ(ep->recv_holders, 0u);

            source->rights = CAP_SIGNAL | CAP_TRANSFER | CAP_HANDOUT;
            ep->handout_holders = 1;
            ASSERT_EQ(spawn(1), 0) << "the handout right seats a receiver";
            Thread* child = nullptr;
            {
                IrqLock lock;
                child = k.threads.resolve(g_refs.out);
            }
            ASSERT_NE(child, nullptr);
            EXPECT_EQ(cap_slot(child->caps, KOS_SPAWN_DELEGATED_CAP0)->rights,
                      static_cast<uint8_t>(CAP_WAIT));
            EXPECT_EQ(ep->recv_holders, 1u) << "and the endpoint counts it";
            EXPECT_EQ(ep->handout_holders, 1u) << "the child hands out nothing";

            uint32_t plain = KCAP_INVALID;
            {
                IrqLock lock;
                ASSERT_EQ(cap_install(spawner, source->obj, CapType::CAP_ENDPOINT, CAP_TRANSFER,
                                      &plain),
                          0);
                k.endpoints.refs()[idx_[0]]++;
            }
            g_refs.grants[0].source_cap = plain;
            EXPECT_EQ(spawn(1), -KOS_EACCES) << "the right is the capability's, not the endpoint's";
        }
    }
}
