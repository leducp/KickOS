// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A task create refused at an object's reference ceiling takes back every reference it took before
// it, bumps none at or past the refused one, and hands back its thread slot and kernel stack.
// Two grants on one slot are refused with nothing taken, and the handout right alone lets a create
// hand out the right to receive. A standard output of the new task's own is one more grant, at index 0.

#include <string.h>

#include <kickos/cap.h>
#include <kickos/endpoint.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/sched.h>
#include <kickos/task.h>
#include <kickos/thread.h>

#include "create_args.h"
#include "kseam_test.h"
#include "region_seam.h"
#include "syscall_internal.h"

namespace
{
    constexpr int GRANTS = 3;

    struct alignas(kickos::testfix::REGION_MIN) GrantBlock
    {
        kos_task_params p;
        kos_cap_grant grants[GRANTS];
        uintptr_t args[2];
        uint16_t dest[GRANTS];
        kos_task_t out;
    };
    GrantBlock g_refs;

    constexpr kos_task_t UNWRITTEN = 0x5A5A5A5Au;

// A fixture declaration's last fields, its budget of endpoints 1.
#define ONE_ENDPOINT                                                                              \
    0u,                                                                                           \
    {                                                                                             \
        KICKOS_SEAM_BUDGET_THREADS, KICKOS_SEAM_BUDGET_RAM_BYTES, KICKOS_SEAM_BUDGET_RAM_BLOCKS,  \
            KICKOS_SEAM_BUDGET_PAGES, 1u, KICKOS_SEAM_BUDGET_NOTIFICATIONS,                       \
            KICKOS_SEAM_BUDGET_IRQ_BINDINGS, KICKOS_SEAM_BUDGET_FRAME_RUNS,                       \
            KICKOS_SEAM_BUDGET_CAP_SLOTS                                                          \
    }

    // Three on-request tasks holding nothing of their own, the last with a budget of one endpoint.
    struct Decls
    {
        kos_task_decl decl[3];
        char names[12];
    };
    constexpr uint32_t name_at(uint32_t at)
    {
        return static_cast<uint32_t>(offsetof(Decls, names)) + at;
    }
    Decls const g_decls = {
        {
            {name_at(0), 0u, 0u, 0u, 0u, 0u, KOS_DECL_ON_REQUEST, 1u, 1u, 0u, KICKOS_SEAM_DECL_BUDGETS},
            {name_at(3), 0u, 0u, 0u, 0u, 0u, KOS_DECL_ON_REQUEST, 1u, 1u, 0u, KICKOS_SEAM_DECL_BUDGETS},
            {name_at(6), 0u, 0u, 0u, 0u, 0u, KOS_DECL_ON_REQUEST, 1u, 1u, 0u, ONE_ENDPOINT},
        },
        "p0\0p1\0p2",
    };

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
                    declare(g_decls.decl, 3);
                    decl_start(reinterpret_cast<uintptr_t>(&entry));
                }

                // The creator, holding one SIGNAL|TRANSFER capability on each of GRANTS endpoints, every
                // endpoint at one reference.
                Thread* spawner_with_grants()
                {
                    Kernel& k = kernel();
                    Thread* const spawner = seat_pool(2, 5);
                    join_task(spawner, task(0));
                    attach_caps(spawner, KICKOS_SEAM_CAP_WIDTH);
                    testfix::seat_authority(spawner, KOS_AUTH_TASKS);
                    k.current(kickos_kernel_core()) = spawner;
                    EXPECT_TRUE(spawner->task->set.add(reinterpret_cast<uintptr_t>(&g_refs),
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
                            &spawner->task->caps, at, obj, CapType::CAP_ENDPOINT, CAP_SIGNAL | CAP_TRANSFER,
                            KCAP_BADGE_NONE);
                        EXPECT_NE(e, nullptr);
                        g_refs.grants[g].source_cap =
                            (static_cast<uint32_t>(e->gen) << KCAP_INDEX_BITS)
                            | static_cast<uint32_t>(at);
                        g_refs.grants[g].rights_mask = KOS_CAP_SIGNAL;
                    }
                    return spawner;
                }

                // The create g_refs states, of declaration `decl`.
                int create(uint32_t decl = 0)
                {
                    char const* const none[] = {nullptr};
                    uint32_t const lens = pack_argv(none, g_refs.args);
                    g_refs.out = UNWRITTEN;
                    return task_create_call(decl, reinterpret_cast<uintptr_t>(&g_refs.p),
                                            reinterpret_cast<uintptr_t>(&g_refs.out),
                                            reinterpret_cast<uintptr_t>(g_refs.args), lens);
                }

                // `dest` null leaves every grant at its default index.
                int spawn(int grants = GRANTS, uint16_t const* dest = nullptr, uint32_t decl = 0)
                {
                    kos_task_params& p = g_refs.p;
                    p = {};
                    p.caps = g_refs.grants;
                    p.cap_count = static_cast<uint8_t>(grants);
                    p.cap_dest = dest;
                    return create(decl);
                }

                // The same create with the endpoint of grant `out` as the new task's standard output.
                int spawn_with_stdout(uint32_t out, int grants = 0, uint32_t decl = 0)
                {
                    kos_task_params& p = g_refs.p;
                    p = {};
                    p.caps = g_refs.grants;
                    p.cap_count = static_cast<uint8_t>(grants);
                    p.stdout_cap = out;
                    return create(decl);
                }

                // The entry thread of the task the last create made.
                Thread* child_entry()
                {
                    IrqLock lock;
                    Task const* const t = task_resolve(g_refs.out);
                    for (Thread& th : kernel().threads.all())
                    {
                        if (t != nullptr and th.task == t)
                        {
                            return &th;
                        }
                    }
                    return nullptr;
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

                // Every thread slot as snapshot() saw it, and the refused create's kernel stack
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
                EXPECT_EQ(refs(g), 1u) << "grant " << g << " kept the refused create's reference";
            }
            EXPECT_EQ(refs(GRANTS - 1), UINT8_MAX) << "the refused grant was dropped";
            expect_handed_back();

            kernel().endpoints.refs()[idx_[GRANTS - 1]] = 1;
            ASSERT_EQ(spawn(), 0) << "the refusal left something the next create needs";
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
            cap_slot(spawner->task->caps.chunks, KICKOS_CAP_FIRST_DYNAMIC + 2)->rights = CAP_SIGNAL;
            EXPECT_EQ(spawn(GRANTS, g_refs.dest), -KOS_EACCES);
            g_refs.grants[2].source_cap = KCAP_INVALID;
            EXPECT_EQ(spawn(GRANTS, g_refs.dest), -KOS_EBADF);
        }

        // The count, then the list, then the slots, all after the authority to create.
        TEST_F(SpawnRefs, a_grant_list_answers_in_its_order)
        {
            Thread* const spawner = spawner_with_grants();
            uintptr_t const outside = reinterpret_cast<uintptr_t>(&g_refs + 1);
            kos_task_params& p = g_refs.p;
            p = {};
            p.cap_count = GRANTS;
            p.caps = reinterpret_cast<kos_cap_grant const*>(outside);
            p.cap_dest = reinterpret_cast<uint16_t const*>(outside + 1u);
            EXPECT_EQ(create(), -KOS_EFAULT) << "the list, then the slots";
            p.caps = g_refs.grants;
            EXPECT_EQ(create(), -KOS_EINVAL) << "a misaligned slot list";
            p.cap_dest = reinterpret_cast<uint16_t const*>(outside);
            EXPECT_EQ(create(), -KOS_EFAULT);
            p.caps = nullptr;
            EXPECT_EQ(create(), -KOS_EINVAL);
            p.caps = reinterpret_cast<kos_cap_grant const*>(outside);
            p.cap_count = KICKOS_MAX_SPAWN_GRANTS + 1;
            EXPECT_EQ(create(), -KOS_EINVAL) << "the count, then the list";
            testfix::seat_authority(spawner, 0);
            EXPECT_EQ(create(), -KOS_EPERM) << "the authority to create goes first";
        }

        TEST_F(SpawnRefs, a_grant_past_the_table_is_refused_and_takes_nothing)
        {
            (void)spawner_with_grants();
            g_refs.dest[0] = KICKOS_SEAM_CAP_WIDTH;
            snapshot();
            EXPECT_EQ(spawn(1, g_refs.dest), -KOS_EINVAL);
            EXPECT_EQ(refs(0), 1u);
            expect_handed_back();
            g_refs.dest[0] = KICKOS_SEAM_CAP_WIDTH - 1;
            EXPECT_EQ(spawn(1, g_refs.dest), 0) << "the table's last slot";
        }

        TEST_F(SpawnRefs, a_delegated_endpoint_copy_carries_the_whole_badge)
        {
            // Bits in every byte, so a narrowed stager keeps a value a reader could mistake for a
            // badge of its own.
            constexpr uint32_t BADGE = 0xA5C3E10Fu;
            Thread* const spawner = spawner_with_grants();
            cap_badge_seat(cap_slot(spawner->task->caps.chunks, KICKOS_CAP_FIRST_DYNAMIC), BADGE);
            ASSERT_EQ(spawn(1), 0);
            Task* child = nullptr;
            {
                IrqLock lock;
                child = task_resolve(g_refs.out);
            }
            ASSERT_NE(child, nullptr);
            CapEntry const* const ce = cap_slot(child->caps.chunks, KOS_SPAWN_DELEGATED_CAP0);
            ASSERT_EQ(ce->type, static_cast<uint8_t>(CapType::CAP_ENDPOINT));
            EXPECT_EQ(ce->rights, static_cast<uint8_t>(CAP_SIGNAL));
            EXPECT_EQ(cap_badge(*ce), BADGE) << "the stager narrowed the delegated badge";
        }

        TEST_F(SpawnRefs, only_the_handout_right_hands_out_the_right_to_receive)
        {
            Thread* const spawner = spawner_with_grants();
            Kernel& k = kernel();
            Endpoint* const ep = k.endpoints.at(idx_[0]);
            CapEntry* const source = cap_slot(spawner->task->caps.chunks, KICKOS_CAP_FIRST_DYNAMIC);
            ep->recv_holders = 0;
            g_refs.grants[0].rights_mask = KOS_CAP_WAIT;
            EXPECT_EQ(spawn(1), -KOS_EACCES) << "a right its source lacks";
            EXPECT_EQ(ep->recv_holders, 0u);

            source->rights = CAP_SIGNAL | CAP_TRANSFER | CAP_HANDOUT;
            ep->handout_holders = 1;
            ASSERT_EQ(spawn(1), 0) << "the handout right seats a receiver";
            Task* child = nullptr;
            {
                IrqLock lock;
                child = task_resolve(g_refs.out);
            }
            ASSERT_NE(child, nullptr);
            EXPECT_EQ(cap_slot(child->caps.chunks, KOS_SPAWN_DELEGATED_CAP0)->rights,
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
            EXPECT_EQ(spawn(1, nullptr, 1), -KOS_EACCES) << "the right is the capability's, not the endpoint's";
        }

        // The new task's KOS_CAP_STDOUT is what its creator gave, whatever the system's names, send-only
        // under its badge, and its other indices are what they were.
        TEST_F(SpawnRefs, a_task_given_a_standard_output_writes_there)
        {
            constexpr uint32_t BADGE = 0x10002u;
            Thread* const spawner = spawner_with_grants();
            cap_badge_seat(cap_slot(spawner->task->caps.chunks, KICKOS_CAP_FIRST_DYNAMIC + 1), BADGE);
            {
                IrqLock lock;
                ASSERT_TRUE(cap_stdout_far_seat(kernel().endpoints.handle_for(idx_[2]), lock));
            }
            ASSERT_EQ(spawn_with_stdout(g_refs.grants[1].source_cap, 1), 0);
            Thread* const child = child_entry();
            ASSERT_NE(child, nullptr);
            CapEntry const* const out = cap_lookup(child, KOS_CAP_STDOUT);
            ASSERT_NE(out, nullptr);
            EXPECT_EQ(cap_obj(*out), kernel().endpoints.handle_for(idx_[1]));
            EXPECT_EQ(out->rights, static_cast<uint8_t>(CAP_SIGNAL));
            EXPECT_EQ(cap_badge(*out), BADGE);
            EXPECT_EQ(refs(1), 2u) << "the copy counts in the endpoint's references";
            CapEntry const* const first = cap_lookup(child, KOS_SPAWN_DELEGATED_CAP0);
            ASSERT_NE(first, nullptr) << "a grant lost its default index";
            EXPECT_EQ(cap_obj(*first), kernel().endpoints.handle_for(idx_[0]));
            EXPECT_EQ(cap_obj(*cap_lookup(spawner, KOS_CAP_STDOUT)), kernel().endpoints.handle_for(idx_[2]))
                << "its creator's standard output moved";

            // None given: the system's.
            ASSERT_EQ(spawn_with_stdout(0u, 0, 1), 0);
            Thread* const plain = child_entry();
            ASSERT_NE(plain, nullptr);
            EXPECT_EQ(cap_obj(*cap_lookup(plain, KOS_CAP_STDOUT)), kernel().endpoints.handle_for(idx_[2]));
        }

        TEST_F(SpawnRefs, a_standard_output_its_creator_may_not_pass_is_refused_and_takes_nothing)
        {
            Thread* const spawner = spawner_with_grants();
            CapEntry* const source = cap_slot(spawner->task->caps.chunks, KICKOS_CAP_FIRST_DYNAMIC + 1);
            uint32_t const out = g_refs.grants[1].source_cap;
            snapshot();
            source->rights = CAP_SIGNAL;
            EXPECT_EQ(spawn_with_stdout(out, 1), -KOS_EACCES) << "a capability it may not pass on";
            source->rights = CAP_WAIT | CAP_TRANSFER;
            EXPECT_EQ(spawn_with_stdout(out, 1), -KOS_EACCES) << "one it may not send on";
            source->rights = CAP_SIGNAL | CAP_TRANSFER;
            EXPECT_EQ(spawn_with_stdout(out ^ 0xFFFF0000u, 1), -KOS_EBADF) << "a stale handle";
            source->type = static_cast<uint8_t>(CapType::CAP_NOTIFY);
            EXPECT_EQ(spawn_with_stdout(out, 1), -KOS_EBADF) << "no endpoint";
            source->type = static_cast<uint8_t>(CapType::CAP_ENDPOINT);
            kernel().endpoints.refs()[idx_[1]] = UINT8_MAX;
            EXPECT_EQ(spawn_with_stdout(out, 1), -KOS_EOVERFLOW);
            EXPECT_EQ(refs(0), 1u) << "the grant before it kept the refused create's reference";
            kernel().endpoints.refs()[idx_[1]] = 1;
            EXPECT_EQ(g_refs.out, UNWRITTEN);
            expect_handed_back();
        }

        // The new task's own budget pays, once for an endpoint it reaches twice.
        TEST_F(SpawnRefs, a_standard_output_draws_on_the_new_task_s_endpoints)
        {
            (void)spawner_with_grants();
            EXPECT_EQ(spawn_with_stdout(g_refs.grants[1].source_cap, 1, 2), -KOS_EAGAIN);
            EXPECT_EQ(refs(1), 1u);
            ASSERT_EQ(spawn_with_stdout(g_refs.grants[0].source_cap, 1, 2), 0) << "one endpoint under two names";
            EXPECT_EQ(refs(0), 3u);
        }
    }
}
