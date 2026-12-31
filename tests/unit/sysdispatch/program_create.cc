// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include <kickos/cap.h>
#include <kickos/instance.h>
#include <kickos/irq.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/notify.h>
#include <kickos/sched.h>
#include <kickos/sync.h>
#include <kickos/task.h>
#include <kickos/thread.h>
#include <kickos/time.h>
#include <kickos/watch.h>

#include <kickos/sys/image.h>

#include <stddef.h>
#include <string.h>

#include <type_traits>
#include <vector>

#include "create_args.h"
#include "kseam_test.h"
#include "../common/seam_pools.h"
#include "../common/watch_lists.h"
#include "pin_model.h"
#include "region_seam.h"
#include "stub_seam.h"
#include "syscall_internal.h"

extern "C" uint64_t syscall_dispatch(uintptr_t nr, uintptr_t a0, uintptr_t a1, uintptr_t a2,
                                     uintptr_t a3, uintptr_t a4);

namespace
{
    uint32_t watch_spec(uint32_t kind, uint32_t events)
    {
        return (kind << KOS_WATCH_KIND_SHIFT) | events;
    }

    template <typename T, typename = void>
    struct HasTask : std::false_type
    {
    };
    template <typename T>
    struct HasTask<T, std::void_t<decltype(&T::task)>> : std::true_type
    {
    };
    template <typename T, typename = void>
    struct HasMemBase : std::false_type
    {
    };
    template <typename T>
    struct HasMemBase<T, std::void_t<decltype(&T::mem_base)>> : std::true_type
    {
    };
    static_assert(not HasTask<kos_thread_params>::value,
                  "a thread joins its creator's task and names no other");
    static_assert(not HasMemBase<kos_thread_params>::value,
                  "a thread brings no data block of its own");

    constexpr uint8_t PRIO_CREATOR = 8;
    constexpr uint8_t PRIO_PEER = 6;

    // The declarations and their names, one object as the composer emits it.
    struct Decls
    {
        kos_task_decl decl[4];
        char names[24];
    };

    constexpr uint32_t name_at(uint32_t at)
    {
        return static_cast<uint32_t>(offsetof(Decls, names)) + at;
    }

    // main as the init starts it; peer0 on request, holding nothing; peer1 on request, holding
    // the line authority; back as the init starts it, declared `restart`.
    Decls const DECLS = {
        {
            {name_at(0), 0u, 0u, 0u, 1024u, 0u, 0u, PRIO_PEER, PRIO_PEER, 0u, KICKOS_SEAM_DECL_BUDGETS},
            {name_at(5), 0u, 0u, 0u, 1024u, 0u, KOS_DECL_ON_REQUEST, PRIO_PEER, PRIO_PEER, 0u, KICKOS_SEAM_DECL_BUDGETS},
            {name_at(11), 0u, 0u, KOS_AUTH_IRQ, 1024u, 0u, KOS_DECL_ON_REQUEST, PRIO_PEER, PRIO_PEER, 0u, KICKOS_SEAM_DECL_BUDGETS},
            {name_at(17), 0u, 0u, 0u, 1024u, 0u, KOS_DECL_RESTARTS, PRIO_PEER, PRIO_PEER, 0u, KICKOS_SEAM_DECL_BUDGETS},
        },
        "main\0peer0\0peer1\0back",
    };

    void decl_entry(void*) {}

    // The dying instance a waiter waits on, its last member, and the waiter.
    struct Dying
    {
        kickos::Task* record;
        kickos::Thread* member;
        kickos::Thread* creator;
    };
    Dying g_dying;

    // While the waiter waits: the member's exit and its sweep done, which report the death.
    void the_member_dies(kickos::Thread*)
    {
        using namespace kickos;
        {
            IrqLock lock;
            Task* const t = g_dying.record;
            uint16_t const gen = task_gen(t);
            (void)task_release(t, lock);
            task_member_leave(t, g_dying.member, kernel().threads.index_of(g_dying.member));
            if (task_sweep_done(t))
            {
                task_report_death(t, gen, lock);
            }
        }
        kernel().current(kickos_kernel_core()) = g_dying.creator;
    }

    // What the waiter's park lent, read where it switched to, and what the member kept once a
    // timeout or a cancel cut the wait, before the waiter resumed.
    struct Lent
    {
        kickos::Thread* ran;
        uint8_t member_prio;
        uint8_t owner_prio;
        uint8_t member_recomputed;
        uint8_t member_cut;
    };
    Lent g_lent;
    kickos::Thread* g_owner;

    void lent(kickos::Thread*)
    {
        using namespace kickos;
        g_lent.ran = sched::current();
        g_lent.member_prio = g_dying.member->prio;
        g_lent.member_recomputed = thread_effective_prio(g_dying.member);
        if (g_owner != nullptr)
        {
            g_lent.owner_prio = g_owner->prio;
        }
    }

    // The member runs the rest of its exit only where the switch chose it over the spinner;
    // otherwise the spinner keeps the CPU until the wait's deadline.
    void the_member_dies_if_it_runs(kickos::Thread* parked)
    {
        using namespace kickos;
        lent(parked);
        if (g_lent.ran == g_dying.member)
        {
            the_member_dies(parked);
            return;
        }
        {
            IrqLock lock;
            thread_abort_park(parked, -KOS_ETIMEDOUT, lock);
        }
        kernel().current(kickos_kernel_core()) = g_dying.creator;
    }

    void the_deadline_passes_lent(kickos::Thread* parked)
    {
        lent(parked);
        {
            kickos::IrqLock lock;
            kickos::thread_abort_park(parked, -KOS_ETIMEDOUT, lock);
            g_lent.member_cut = g_dying.member->prio;
        }
        kickos::kernel().current(kickos_kernel_core()) = g_dying.creator;
    }

    void the_creator_is_killed_lent(kickos::Thread* parked)
    {
        lent(parked);
        {
            kickos::IrqLock lock;
            kickos::thread_cancel_kind(parked, kickos::CANCEL_KILL, lock);
            g_lent.member_cut = g_dying.member->prio;
        }
        kickos::kernel().current(kickos_kernel_core()) = g_dying.creator;
    }

    // A second thread already waits on the same death when the creator parks; the two leave in
    // the order `second_first` names.
    struct TwoWaiters
    {
        kickos::Thread* second;
        bool second_first;
        uint8_t with_both;
        uint8_t with_one;
    };
    TwoWaiters g_two;

    void two_waiters_leave(kickos::Thread* parked)
    {
        using namespace kickos;
        IrqLock lock;
        g_two.with_both = g_dying.member->prio;
        Thread* first = parked;
        Thread* last = g_two.second;
        if (g_two.second_first)
        {
            first = g_two.second;
            last = parked;
        }
        thread_abort_park(first, -KOS_ETIMEDOUT, lock);
        g_two.with_one = g_dying.member->prio;
        thread_abort_park(last, -KOS_ETIMEDOUT, lock);
        kernel().current(kickos_kernel_core()) = g_dying.creator;
    }

    // As the_member_dies_if_it_runs, for a waiter the death's raise wakes: a raise leaves the
    // result its wait seated, which the fixture's park poisoned.
    void the_member_dies_watched(kickos::Thread* parked)
    {
        using namespace kickos;
        the_member_dies_if_it_runs(parked);
        if (parked->wait_kind == WAIT_NONE and parked->wait_result == testfix::WAIT_RESULT_POISON)
        {
            parked->wait_result = 0;
        }
    }

    // A watch closed while its waiter is parked, and the member's priority after it.
    uint32_t g_watch_cap = 0;
    uint8_t g_closed_prio = 0;
    kickos::Thread* g_mutex_waiter = nullptr;

    void the_watch_closes_lent(kickos::Thread* parked)
    {
        using namespace kickos;
        lent(parked);
        {
            IrqLock lock;
            (void)handle_close(g_dying.creator, g_watch_cap, lock);
            g_closed_prio = g_dying.member->prio;
            thread_abort_park(parked, -KOS_ETIMEDOUT, lock);
        }
        kernel().current(kickos_kernel_core()) = g_dying.creator;
    }

    // The thread whose mutex wait raised the parked waiter gives up.
    void the_waiter_falls_lent(kickos::Thread* parked)
    {
        using namespace kickos;
        lent(parked);
        {
            IrqLock lock;
            thread_abort_park(g_mutex_waiter, -KOS_ETIMEDOUT, lock);
            g_closed_prio = g_dying.member->prio;
            thread_abort_park(parked, -KOS_ETIMEDOUT, lock);
        }
        kernel().current(kickos_kernel_core()) = g_dying.creator;
    }

    // The member's priority read at the waiter's wake, before the waiter runs again.
    uint8_t g_woken_prio = 0;
    constexpr uint32_t OTHER_BIT = 10;

    // A bit the watch does not raise wakes the waiter: a raise leaves the result its wait seated,
    // which the fixture's park poisoned.
    void another_source_raises_lent(kickos::Thread* parked)
    {
        using namespace kickos;
        lent(parked);
        {
            IrqLock lock;
            (void)notify_raise(parked->notify_on, 1u << OTHER_BIT);
            g_woken_prio = g_dying.member->prio;
        }
        if (parked->wait_result == testfix::WAIT_RESULT_POISON)
        {
            parked->wait_result = 0;
        }
        kernel().current(kickos_kernel_core()) = g_dying.creator;
    }

    void the_deadline_passes_read(kickos::Thread* parked)
    {
        using namespace kickos;
        lent(parked);
        {
            IrqLock lock;
            thread_abort_park(parked, -KOS_ETIMEDOUT, lock);
            g_woken_prio = g_dying.member->prio;
        }
        kernel().current(kickos_kernel_core()) = g_dying.creator;
    }

    void the_waiter_is_slain_read(kickos::Thread* parked)
    {
        using namespace kickos;
        lent(parked);
        {
            IrqLock lock;
            thread_cancel_kind(parked, CANCEL_SLAY, lock);
            g_woken_prio = g_dying.member->prio;
        }
        kernel().current(kickos_kernel_core()) = g_dying.creator;
    }

    // The thread parked on a mutex the waiter holds raises the waiter, then gives up.
    void the_waiter_rises_lent(kickos::Thread* parked)
    {
        using namespace kickos;
        lent(parked);
        {
            IrqLock lock;
            pi_raise(parked, g_mutex_waiter->prio, lock);
            g_closed_prio = g_dying.member->prio;
            thread_abort_park(g_mutex_waiter, -KOS_ETIMEDOUT, lock);
            thread_abort_park(parked, -KOS_ETIMEDOUT, lock);
        }
        kernel().current(kickos_kernel_core()) = g_dying.creator;
    }

    // What a create names, in a region its caller holds.
    struct alignas(kickos::testfix::REGION_MIN) Block
    {
        kos_task_params p;
        kos_thread_params spawn;
        char const* argv[KICKOS_MAX_ARGC + 2];
        char strings[64];
        uintptr_t args[KICKOS_MAX_ARGC + 2 + 64 / sizeof(uintptr_t)];
        uint32_t lock_word;
        kos_task_t out;
        uint16_t pins[2];
    };
    Block g_block;

    // The number below KICKOS_CHIP_PIN_COUNT that names no pin.
    constexpr uint16_t NO_PIN = 6u;

    // The next create gives pins `first` and `second`, or `first` alone.
    void give(uint16_t first, int second = -1)
    {
        g_block.pins[0] = first;
        g_block.pins[1] = static_cast<uint16_t>(second);
        g_block.p.pins = g_block.pins;
        g_block.p.pin_count = 1u;
        if (second >= 0)
        {
            g_block.p.pin_count = 2u;
        }
    }

    char const* text(char const* s, size_t at)
    {
        strcpy(&g_block.strings[at], s);
        return &g_block.strings[at];
    }
}

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            class ProgramCreate : public KSeam
            {
              protected:
                void SetUp() override
                {
                    KSeam::SetUp();
                    g_arena_used = 0;
                    declare(DECLS.decl, 4);
                    decl_start(reinterpret_cast<uintptr_t>(&decl_entry));
                    g_block = {};
                }

                // A creator holding `authority`, a member of a task whose grant tops out at `ceiling` where it is not 0, in pool
                // slot `slot`, root's at 0.
                void creator(uint32_t authority, uint8_t ceiling = 0, int slot = 2)
                {
                    Kernel& k = kernel();
                    Task* const own = task(0);
                    if (ceiling != 0)
                    {
                        ASSERT_EQ(task_sched_narrow(own, ceiling, 0u), 0);
                    }
                    Thread* const c = seat_pool(slot, PRIO_CREATOR);
                    join_task(c, own);
                    attach_caps(c, KICKOS_SEAM_CAP_WIDTH);
                    testfix::seat_authority(c, authority);
                    k.current(kickos_kernel_core()) = c;
                    ASSERT_TRUE(c->task->set.add(reinterpret_cast<uintptr_t>(&g_block), sizeof(g_block),
                                                 ARCH_MPU_R | ARCH_MPU_W));
                }

                // The create of `instance` with argv g_block.argv, its name alone where that is empty.
                int create(char const* instance, kos_task_t* out)
                {
                    char const* const own[] = {instance, nullptr};
                    char const* const* argv = own;
                    if (g_block.argv[0] != nullptr)
                    {
                        argv = g_block.argv;
                    }
                    return create_packed(decl_named(instance), pack_argv(argv, g_block.args), out);
                }

                // The create of declaration `decl` with the argument bytes g_block.args.
                int create_packed(uint32_t decl, uint32_t lens, kos_task_t* out)
                {
                    g_block.out = KOS_TASK_NONE;
                    int const rc = task_create_call(decl, reinterpret_cast<uintptr_t>(&g_block.p),
                                                    reinterpret_cast<uintptr_t>(&g_block.out),
                                                    reinterpret_cast<uintptr_t>(g_block.args), lens);
                    *out = g_block.out;
                    return rc;
                }

                // `c`'s INSTANCE watch on `instance` raising notification capability `note`'s bit:
                // its handle, or the refusal.
                int64_t watch(Thread* c, char const* instance, uint32_t note)
                {
                    uint32_t h = KCAP_INVALID;
                    int const rc = watch_call(c, watch_spec(KOS_WATCH_INSTANCE, KOS_INSTANCE_STARTABLE),
                                              decl_named(instance), note, &h);
                    if (rc != 0)
                    {
                        return rc;
                    }
                    return h;
                }

                int64_t watch(char const* instance, uint32_t note)
                {
                    return watch(sched::current(), instance, note);
                }

                // A notification of `c`'s, a badged copy at `bit`, the capability itself in *base.
                uint32_t note_for(Thread* c, uint32_t bit, uint32_t* base = nullptr)
                {
                    uint32_t n = KCAP_INVALID;
                    uint32_t copy = KCAP_INVALID;
                    EXPECT_EQ(notify_create(c, &n), 0);
                    EXPECT_EQ(notify_badge(c, n, bit, &copy), 0);
                    if (base != nullptr)
                    {
                        *base = n;
                    }
                    return copy;
                }

                // The pending bits of the notification capability `cap` of `c` names.
                static uint32_t pending(Thread* c, uint32_t cap)
                {
                    IrqLock lock;
                    int err = 0;
                    Notification const* const n = static_cast<Notification*>(
                        cap_resolve_e(c, cap, CapType::CAP_NOTIFY, 0, &err));
                    if (n == nullptr)
                    {
                        return 0xDEADu;
                    }
                    return n->pending;
                }

                static bool none_armed()
                {
                    return not testfix::any_watch_armed();
                }

                // The entry thread of task `h`.
                Thread* entry_of(kos_task_t h)
                {
                    IrqLock lock;
                    Task* const t = task_resolve(h);
                    for (Thread& th : kernel().threads.all())
                    {
                        if (t != nullptr and th.task == t and th.task_role == kickos::TASK_ROLE_ENTRY)
                        {
                            return &th;
                        }
                    }
                    return nullptr;
                }

                // Runs task `h`'s entry thread to its exit, the creator current again after.
                void end(kos_task_t h)
                {
                    Thread* const c = sched::current();
                    Thread* const e = entry_of(h);
                    ASSERT_NE(e, nullptr);
                    kernel().current(kickos_kernel_core()) = e;
                    run_exit(0);
                    kernel().current(kickos_kernel_core()) = c;
                }

                // Creates peer0, whose entry is then the current thread and may create peer1.
                Thread* run_peer0()
                {
                    kos_task_t h = KOS_TASK_NONE;
                    EXPECT_EQ(create("peer0", &h), 0);
                    Thread* const e = entry_of(h);
                    if (e == nullptr)
                    {
                        return nullptr;
                    }
                    testfix::seat_authority(e, AUTH_TASKS | AUTH_IRQ);
                    EXPECT_TRUE(e->task->set.add(reinterpret_cast<uintptr_t>(&g_block), sizeof(g_block),
                                                 ARCH_MPU_R | ARCH_MPU_W));
                    kernel().current(kickos_kernel_core()) = e;
                    return e;
                }

                // `c` creates peer0, whose entry creates peer1 and exits: peer1's entry, not run
                // yet, and `c` current again.
                Thread* lent_and_ended(Thread* c)
                {
                    Thread* const e = run_peer0();
                    if (e == nullptr)
                    {
                        return nullptr;
                    }
                    kos_task_t borrower = KOS_TASK_NONE;
                    EXPECT_EQ(create("peer1", &borrower), 0);
                    Thread* const made = entry_of(borrower);
                    kernel().current(kickos_kernel_core()) = e;
                    run_exit(0);
                    kernel().current(kickos_kernel_core()) = c;
                    return made;
                }

                // Another creator in pool slot `slot`, in task slot `slot`, holding `authority`. The
                // current creator stays current.
                Thread* co_creator(int slot, uint32_t authority)
                {
                    Thread* const o = seat_pool(slot, PRIO_CREATOR);
                    join_task(o, task(slot));
                    attach_caps(o, KICKOS_SEAM_CAP_WIDTH);
                    testfix::seat_authority(o, authority);
                    EXPECT_TRUE(o->task->set.add(reinterpret_cast<uintptr_t>(&g_block), sizeof(g_block),
                                                 ARCH_MPU_R | ARCH_MPU_W));
                    return o;
                }

                // Another thread of the current creator's task, in pool slot `slot`.
                Thread* sibling(int slot)
                {
                    Thread* const o = seat_pool(slot, PRIO_CREATOR);
                    join_task(o, sched::current()->task);
                    return o;
                }

                // The notification references slot `cap` of `c` names.
                static uint8_t& refs_of(Thread* c, uint32_t cap)
                {
                    IrqLock lock;
                    int const obj = cap_lookup(c, cap)->obj;
                    return kernel().notifies.refs()[kernel().notifies.live_index(obj)];
                }
            };

            // String `i` of the argument block `a`, which holds its offset from the vector.
            char const* argument(uintptr_t const* a, size_t i)
            {
                return reinterpret_cast<char const*>(&a[3]) + a[3 + i];
            }

            // peer0's and peer1's declarations.
            constexpr size_t DECL_PEER0 = 1;
            constexpr size_t DECL_PEER1 = 2;

            // A link naming a task slot no fixture seats, which holds no table: a walk that follows
            // it faults.
            constexpr int POISON_SLOT = 9;
            constexpr uint16_t POISON_LINK = static_cast<uint16_t>((POISON_SLOT + 1) << 8);
        }

        TEST_F(ProgramCreate, the_named_instance_starts_at_its_declared_priority_with_its_name_as_argv)
        {
            creator(AUTH_TASKS);
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &h), 0);
            Thread* const e = entry_of(h);
            ASSERT_NE(e, nullptr);
            EXPECT_EQ(e->base_prio, PRIO_PEER);
            EXPECT_STREQ(e->name, "peer0");
            auto const top = static_cast<unsigned char*>(e->stack_base) + e->stack_size;
            auto const a = reinterpret_cast<uintptr_t const*>(top - 48u);
            EXPECT_EQ(a[0], 1u) << "argc";
            EXPECT_EQ(a[1], 1u) << "the declaration's index";
            EXPECT_EQ(a[2], 0u) << "the shared block, none named";
            EXPECT_STREQ(argument(a, 0), "peer0");
            EXPECT_EQ(a[4], 0u);
        }

        TEST_F(ProgramCreate, the_argv_a_creator_passes_is_copied_to_the_entry_stack)
        {
            creator(AUTH_TASKS);
            g_block.argv[0] = text("peer0", 0);
            g_block.argv[1] = text("role", 8);
            g_block.argv[2] = text("x", 16);
            g_block.argv[3] = nullptr;
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &h), 0);
            Thread* const e = entry_of(h);
            ASSERT_NE(e, nullptr);
            auto const top = static_cast<unsigned char*>(e->stack_base) + e->stack_size;
            // Three pointers and a NULL past the three words, then 6 + 5 + 2 bytes, rounded to 16.
            size_t const bytes = (7u * sizeof(uintptr_t) + 13u + 15u) & ~size_t{15u};
            auto const a = reinterpret_cast<uintptr_t const*>(top - bytes);
            ASSERT_EQ(a[0], 3u);
            EXPECT_STREQ(argument(a, 0), "peer0");
            EXPECT_STREQ(argument(a, 1), "role");
            EXPECT_STREQ(argument(a, 2), "x");
            EXPECT_EQ(a[6], 0u);
        }

        // Argument bytes the library would not make. Each refusal gives back the task, the thread
        // slot and the stack the create had taken.
        TEST_F(ProgramCreate, argument_bytes_that_do_not_hold_their_strings_are_refused)
        {
            creator(AUTH_TASKS);
            uint32_t const holds = kernel().task_holds;
            uint32_t const peer = decl_named("peer0");
            constexpr uint32_t WORD = sizeof(uintptr_t);
            char const* const argv[] = {"ab", "c", nullptr};
            uint32_t const good = pack_argv(argv, g_block.args);
            uint32_t const size = good & 0xFFFFu;
            kos_task_t h = KOS_TASK_NONE;

            EXPECT_EQ(create_packed(peer, kos_task_args_pack(2u, 3u * WORD - 1u), &h), -KOS_EINVAL)
                << "a vector longer than the bytes";
            EXPECT_EQ(create_packed(peer, kos_task_args_pack(KICKOS_MAX_ARGC + 1u, 0xFFFFu), &h),
                      -KOS_EINVAL)
                << "a string past the count";
            EXPECT_EQ(create_packed(peer, kos_task_args_pack(2u, 3u * WORD + KICKOS_ARGV_MAX + 1u), &h),
                      -KOS_EINVAL)
                << "a byte past the bound";
            EXPECT_EQ(create_packed(peer, kos_task_args_pack(2u, size - 1u), &h), -KOS_EINVAL)
                << "a last string with no NUL";
            g_block.args[1] = size;
            EXPECT_EQ(create_packed(peer, good, &h), -KOS_EINVAL) << "a string at the end of the bytes";
            g_block.args[0] = 0;
            g_block.args[1] = 0;
            EXPECT_EQ(create_packed(peer, kos_task_args_pack(2u, 2u * WORD), &h), -KOS_EINVAL)
                << "no room for the vector's last word";
            (void)pack_argv(argv, g_block.args);
            g_block.args[1] = ~static_cast<uintptr_t>(0);
            EXPECT_EQ(create_packed(peer, good, &h), -KOS_EINVAL) << "a string before the bytes";
            static uintptr_t const unheld[4] = {};
            EXPECT_EQ(task_create_call(peer, reinterpret_cast<uintptr_t>(&g_block.p),
                                       reinterpret_cast<uintptr_t>(&g_block.out),
                                       reinterpret_cast<uintptr_t>(unheld), kos_task_args_pack(0u, WORD)),
                      -KOS_EFAULT);

            EXPECT_EQ(h, KOS_TASK_NONE);
            EXPECT_EQ(kernel().task_holds, holds) << "a refused create spent a task";
            (void)pack_argv(argv, g_block.args);
            EXPECT_EQ(create_packed(peer, good, &h), 0) << "the same bytes, whole";
        }

        TEST_F(ProgramCreate, a_number_past_the_last_declaration_is_no_entry)
        {
            creator(AUTH_TASKS);
            uint32_t const lens = kos_task_args_pack(0u, sizeof(uintptr_t));
            kos_task_t h = KOS_TASK_NONE;
            uint32_t const past = static_cast<uint32_t>(image_decl_count());
            for (uint32_t const decl : {past, 0xFFFFu, 0x10001u, 0xFFFFFFFFu})
            {
                EXPECT_EQ(create_packed(decl, lens, &h), -KOS_ENOENT) << decl;
                EXPECT_EQ(watch_call(sched::current(), watch_spec(KOS_WATCH_INSTANCE, KOS_INSTANCE_STARTABLE),
                                     decl, 0u, nullptr),
                          -KOS_ENOENT)
                    << decl;
            }
        }

        TEST_F(ProgramCreate, a_task_holds_the_pins_its_create_gives_and_no_other)
        {
            creator(AUTH_TASKS | AUTH_PINS);
            give(1u, 5u);
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &h), 0);
            {
                IrqLock lock;
                Task const* const t = task_resolve(h);
                EXPECT_EQ(task_pin_check(t, 1u), 0);
                EXPECT_EQ(task_pin_check(t, 5u), 0);
                EXPECT_EQ(task_pin_check(t, 2u), -KOS_EACCES);
                EXPECT_EQ(task_pin_check(t, NO_PIN), -KOS_EINVAL);
                EXPECT_EQ(task_pin_check(t, KICKOS_CHIP_PIN_COUNT), -KOS_EINVAL);
            }
            g_pinmux_sets = 0u;
            EXPECT_EQ(static_cast<int>(syscall_dispatch(KOS_SYS_PINMUX_SET, 1u, 0u, 0u, 0u, 0u)),
                      -KOS_EACCES)
                << "the creator muxed a pin it gave away";
            EXPECT_EQ(g_pinmux_sets, 0u);
        }

        TEST_F(ProgramCreate, a_held_pin_takes_its_gpio_and_the_functions_of_devices_its_task_holds)
        {
            constexpr uint32_t ROUTED = 1u;
            constexpr uint32_t SELECT = 4u;
            constexpr uint32_t MATRIX = 0x80u;
            constexpr uint32_t SIGNAL = 8u;
            creator(AUTH_TASKS);
            Thread* const c = sched::current();
            {
                IrqLock lock;
                ASSERT_EQ(task_pin_claim(c->task, 1u, nullptr), 0);
            }
            auto mux = [](uint32_t word) {
                g_pinmux_sets = 0u;
                return static_cast<int>(syscall_dispatch(KOS_SYS_PINMUX_SET, 1u, word, 0u, 0u, 0u));
            };
            EXPECT_EQ(mux(ROUTED | (0u << SELECT)), 0) << "the GPIO selector";
            EXPECT_EQ(g_pinmux_sets, 1u);
            EXPECT_EQ(mux(2u << SELECT), 0) << "a selector the word does not route";
            EXPECT_EQ(mux(ROUTED | (2u << SELECT)), -KOS_EACCES) << "the function of a device no task holds";
            EXPECT_EQ(g_pinmux_sets, 0u);
            EXPECT_EQ(mux(ROUTED | (3u << SELECT)), -KOS_EINVAL) << "a function the pin has not";
            EXPECT_EQ(mux(MATRIX | (0u << SIGNAL)), 0) << "the GPIO's own signal";
            EXPECT_EQ(mux(MATRIX | (3u << SIGNAL)), -KOS_EACCES) << "a signal of a device no task holds";
            EXPECT_EQ(mux(ROUTED | (0u << SELECT) | MATRIX | (3u << SIGNAL)), -KOS_EACCES)
                << "a GPIO function beside a signal of a device no task holds";
            EXPECT_EQ(mux(MATRIX | (4u << SIGNAL)), -KOS_EINVAL) << "a signal the chip file does not name";
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &h), 0);
            arch_mpu_region const window = {STUB_DEVICE_BASE, STUB_DEVICE_SIZE, ARCH_MPU_R | ARCH_MPU_W | ARCH_MPU_DEV};
            ASSERT_TRUE(entry_of(h)->task->set.add(window.base, window.size, window.attr));
            EXPECT_EQ(mux(ROUTED | (2u << SELECT)), -KOS_EACCES) << "the function of a device another task holds";
            end(h);
            ASSERT_TRUE(c->task->set.add(window.base, window.size, window.attr));
            EXPECT_EQ(mux(ROUTED | (2u << SELECT)), 0) << "the same function once its task holds the device";
            EXPECT_EQ(g_pinmux_sets, 1u);
            EXPECT_EQ(mux(MATRIX | (3u << SIGNAL)), 0) << "and its signal";
            EXPECT_EQ(mux(ROUTED | (3u << SELECT)), -KOS_EINVAL);
        }

        TEST_F(ProgramCreate, a_pin_goes_to_one_live_task_and_to_the_next_once_that_one_is_dead)
        {
            creator(AUTH_TASKS | AUTH_PINS | AUTH_IRQ);
            give(1u);
            kos_task_t first = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &first), 0);
            uint32_t const holds = kernel().task_holds;
            give(2u, 1u);
            kos_task_t second = KOS_TASK_NONE;
            EXPECT_EQ(create("peer1", &second), -KOS_EBUSY);
            EXPECT_EQ(kernel().task_holds, holds) << "a refused create spent a task";
            end(first);
            EXPECT_EQ(create("peer1", &second), 0) << "the refused create kept pin 2, or the dead task pin 1";
        }

        // The pin's holder, as the kernel answers each of the three.
        std::vector<int> holders(uint32_t pin, std::initializer_list<Task const*> tasks)
        {
            IrqLock lock;
            std::vector<int> out;
            for (Task const* t : tasks)
            {
                out.push_back(task_pin_check(t, pin));
            }
            return out;
        }
        constexpr int HELD = 0;
        constexpr int NOT = -KOS_EACCES;

        TEST_F(ProgramCreate, a_creator_lends_a_pin_it_holds_and_has_it_back_at_each_end_of_the_task)
        {
            creator(AUTH_TASKS);
            Task* const own = sched::current()->task;
            give(1u);
            kos_task_t h = KOS_TASK_NONE;
            EXPECT_EQ(create("peer0", &h), -KOS_EACCES) << "a pin the creator does not hold";
            {
                IrqLock lock;
                ASSERT_EQ(task_pin_claim(own, 1u, nullptr), 0);
            }
            for (int start = 0; start < 2; start++)
            {
                ASSERT_EQ(create("peer0", &h), 0) << "start " << start;
                EXPECT_EQ(holders(1u, {own, task_resolve(h)}), (std::vector<int>{NOT, HELD}));
                end(h);
                EXPECT_EQ(holders(1u, {own}), (std::vector<int>{HELD}))
                    << "start " << start << ", whose create also freed the last one's slot";
            }
        }

        TEST_F(ProgramCreate, a_refused_create_gives_its_lender_back_every_pin_it_had_lent)
        {
            creator(AUTH_TASKS);
            Task* const own = sched::current()->task;
            {
                IrqLock lock;
                ASSERT_EQ(task_pin_claim(own, 1u, nullptr), 0);
            }
            give(1u, 2u);
            kos_task_t h = KOS_TASK_NONE;
            EXPECT_EQ(create("peer0", &h), -KOS_EACCES) << "pin 2 is not the creator's";
            EXPECT_EQ(holders(1u, {own}), (std::vector<int>{HELD}));
            EXPECT_EQ(holders(2u, {own}), (std::vector<int>{NOT}));
        }

        TEST_F(ProgramCreate, a_create_takes_the_trigger_of_a_pin_it_lends_only_once_it_cannot_be_refused)
        {
            creator(AUTH_TASKS | AUTH_IRQ);
            Thread* const c = sched::current();
            pinmodel::reset();
            {
                IrqLock lock;
                ASSERT_EQ(task_pin_claim(c->task, 1u, nullptr), 0);
            }
            uint32_t line = 0;
            ASSERT_EQ(irq_claim(c, KICKOS_MAX_IRQ + 1, 0, &line), 0);
            auto trigger = [](uint32_t pin, uint32_t what) {
                return static_cast<int>(syscall_dispatch(KOS_SYS_PIN_TRIGGER_SET, pin, what, 0u, 0u, 0u));
            };
            ASSERT_EQ(trigger(1u, KOS_PIN_TRIGGER_RISE), 0);

            kos_task_t h = KOS_TASK_NONE;
            give(1u, 2u);
            ASSERT_EQ(create("peer0", &h), -KOS_EACCES) << "pin 2 is not the creator's";
            EXPECT_EQ(pinmodel::g_channel[1].trigger, KOS_PIN_TRIGGER_RISE);
            give(1u);
            ASSERT_EQ(create("peer0", &h), 0);
            EXPECT_EQ(pinmodel::g_channel[1].trigger, KOS_PIN_TRIGGER_NONE);
            EXPECT_EQ(trigger(1u, KOS_PIN_TRIGGER_FALL), -KOS_EACCES);
            end(h);
            EXPECT_EQ(trigger(1u, KOS_PIN_TRIGGER_FALL), 0);
        }

        TEST_F(ProgramCreate, a_pin_lent_on_goes_back_one_lender_at_a_time)
        {
            creator(AUTH_TASKS | AUTH_IRQ);
            Task* const own = sched::current()->task;
            kos_task_t hb = KOS_TASK_NONE;
            kos_task_t hc = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &hb), 0);
            ASSERT_EQ(create("peer1", &hc), 0);
            Task* const b = task_resolve(hb);
            Task* const c = task_resolve(hc);
            {
                IrqLock lock;
                ASSERT_EQ(task_pin_claim(own, 1u, nullptr), 0);
                ASSERT_EQ(task_pin_claim(b, 1u, own), 0);
                ASSERT_EQ(task_pin_claim(c, 1u, b), 0);
            }
            end(hc);
            EXPECT_EQ(holders(1u, {own, b}), (std::vector<int>{NOT, HELD}));
            end(hb);
            EXPECT_EQ(holders(1u, {own}), (std::vector<int>{HELD}));
        }

        TEST_F(ProgramCreate, a_pin_lent_on_goes_back_past_the_middle_task_that_ends_first)
        {
            creator(AUTH_TASKS | AUTH_IRQ);
            Task* const own = sched::current()->task;
            kos_task_t hb = KOS_TASK_NONE;
            kos_task_t hc = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &hb), 0);
            ASSERT_EQ(create("peer1", &hc), 0);
            Task* const b = task_resolve(hb);
            Task* const c = task_resolve(hc);
            {
                IrqLock lock;
                ASSERT_EQ(task_pin_claim(own, 1u, nullptr), 0);
                ASSERT_EQ(task_pin_claim(own, 5u, nullptr), 0);
                ASSERT_EQ(task_pin_claim(b, 1u, own), 0);
                ASSERT_EQ(task_pin_claim(c, 1u, b), 0);
            }
            end(hb);
            EXPECT_EQ(holders(1u, {own, c}), (std::vector<int>{HELD, NOT}));
            EXPECT_EQ(holders(5u, {own}), (std::vector<int>{HELD})) << "a pin its holder never lent moved";
            // The middle task's slot seats a task again, with a pin of its own.
            ASSERT_EQ(create("peer0", &hb), 0);
            {
                IrqLock lock;
                ASSERT_EQ(task_pin_claim(task_resolve(hb), 2u, nullptr), 0);
            }
            end(hc);
            EXPECT_EQ(holders(1u, {own}), (std::vector<int>{HELD}));
            EXPECT_EQ(holders(2u, {task_resolve(hb)}), (std::vector<int>{HELD}))
                << "a borrower's end took a pin of the task in its dead lender's slot";
        }

        TEST_F(ProgramCreate, a_lender_that_ended_first_is_created_again_with_the_pins_it_had_lent)
        {
            creator(AUTH_TASKS | AUTH_PINS | AUTH_IRQ);
            kos_task_t hb = KOS_TASK_NONE;
            kos_task_t hc = KOS_TASK_NONE;
            ASSERT_EQ(create("peer1", &hc), 0);
            give(1u);
            ASSERT_EQ(create("peer0", &hb), 0);
            {
                IrqLock lock;
                ASSERT_EQ(task_pin_claim(task_resolve(hc), 1u, task_resolve(hb)), 0);
            }
            end(hb);
            EXPECT_EQ(create("peer0", &hb), 0) << "a pin the dead lender had lent is not free";
            EXPECT_EQ(holders(1u, {task_resolve(hc), task_resolve(hb)}), (std::vector<int>{NOT, HELD}));
            end(hc);
            EXPECT_EQ(holders(1u, {task_resolve(hb)}), (std::vector<int>{HELD}))
                << "the old borrower's end took the pin";
        }

        TEST_F(ProgramCreate, a_borrower_is_refused_the_pin_once_its_lender_ended)
        {
            creator(AUTH_TASKS);
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &h), 0);
            {
                IrqLock lock;
                ASSERT_EQ(task_pin_claim(task_resolve(h), 1u, nullptr), 0);
                ASSERT_EQ(task_pin_claim(sched::current()->task, 1u, task_resolve(h)), 0);
            }
            auto mux = [] {
                g_pinmux_sets = 0u;
                return static_cast<int>(syscall_dispatch(KOS_SYS_PINMUX_SET, 1u, 0u, 0u, 0u, 0u));
            };
            EXPECT_EQ(mux(), 0);
            EXPECT_EQ(g_pinmux_sets, 1u);
            end(h);
            EXPECT_EQ(mux(), -KOS_EACCES);
            EXPECT_EQ(g_pinmux_sets, 0u) << "the pad was written";
        }

        TEST_F(ProgramCreate, free_pins_are_given_under_their_authority_and_only_where_the_chip_has_them)
        {
            creator(AUTH_TASKS | AUTH_PINS);
            kos_task_t h = KOS_TASK_NONE;
            give(KICKOS_CHIP_PIN_COUNT);
            EXPECT_EQ(create("peer0", &h), -KOS_EINVAL);
            give(NO_PIN);
            EXPECT_EQ(create("peer0", &h), -KOS_EINVAL) << "a number below the count that no pin has";
            give(1u);
            EXPECT_EQ(create("peer0", &h), 0);
        }

        TEST_F(ProgramCreate, an_argv_of_more_strings_than_the_bound_is_refused)
        {
            creator(AUTH_TASKS);
            char const* const empty = text("", 0);
            for (size_t i = 0; i <= KICKOS_MAX_ARGC; i++)
            {
                g_block.argv[i] = empty;
            }
            g_block.argv[KICKOS_MAX_ARGC + 1] = nullptr;
            kos_task_t h = KOS_TASK_NONE;
            EXPECT_EQ(create("peer0", &h), -KOS_EINVAL);
            g_block.argv[KICKOS_MAX_ARGC] = nullptr;
            ASSERT_EQ(create("peer0", &h), 0) << "the bound itself is taken";
            Thread* const e = entry_of(h);
            ASSERT_NE(e, nullptr);
            auto const top = static_cast<unsigned char*>(e->stack_base) + e->stack_size;
            size_t const bytes = ((4u + KICKOS_MAX_ARGC) * sizeof(uintptr_t) + KICKOS_MAX_ARGC + 15u)
                                 & ~size_t{15u};
            auto const a = reinterpret_cast<uintptr_t const*>(top - bytes);
            EXPECT_EQ(a[0], static_cast<uintptr_t>(KICKOS_MAX_ARGC));
        }

        TEST_F(ProgramCreate, an_instance_takes_its_declared_ceiling)
        {
            creator(AUTH_TASKS);
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &h), 0);
            IrqLock lock;
            Task* const t = task_resolve(h);
            ASSERT_NE(t, nullptr);
            EXPECT_EQ(task_prio_ceiling(t), PRIO_PEER);
        }

        TEST_F(ProgramCreate, a_declared_ceiling_above_the_creator_s_own_is_refused)
        {
            creator(AUTH_TASKS, static_cast<uint8_t>(PRIO_PEER - 1u));
            uint32_t const holds = kernel().task_holds;
            kos_task_t h = KOS_TASK_NONE;
            EXPECT_EQ(create("peer0", &h), -KOS_EPERM);
            EXPECT_EQ(h, KOS_TASK_NONE);
            EXPECT_EQ(kernel().task_holds, holds) << "a refused create spent a task";
        }

        TEST_F(ProgramCreate, a_live_named_instance_is_busy)
        {
            creator(AUTH_TASKS | AUTH_IRQ);
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &h), 0);
            uint32_t const holds = kernel().task_holds;
            kos_task_t again = KOS_TASK_NONE;
            EXPECT_EQ(create("peer0", &again), -KOS_EBUSY);
            EXPECT_EQ(again, KOS_TASK_NONE);
            EXPECT_EQ(kernel().task_holds, holds) << "a refused create spent a task";
        }

        TEST_F(ProgramCreate, a_declared_authority_the_creator_lacks_is_refused)
        {
            creator(AUTH_TASKS);
            uint32_t const holds = kernel().task_holds;
            kos_task_t h = KOS_TASK_NONE;
            EXPECT_EQ(create("peer1", &h), -KOS_EPERM);
            EXPECT_EQ(kernel().task_holds, holds) << "a refused create spent a task";
            ASSERT_EQ(create("peer0", &h), 0);
        }

        TEST_F(ProgramCreate, an_instance_the_init_starts_is_refused_to_any_other_creator)
        {
            creator(AUTH_TASKS | AUTH_IRQ);
            kos_task_t h = KOS_TASK_NONE;
            EXPECT_EQ(create("main", &h), -KOS_EPERM);
        }

        TEST_F(ProgramCreate, an_instance_the_program_does_not_declare_is_no_entry)
        {
            creator(AUTH_TASKS);
            kos_task_t h = KOS_TASK_NONE;
            EXPECT_EQ(create("peer", &h), -KOS_ENOENT);
        }

        TEST_F(ProgramCreate, a_creator_without_the_task_authority_is_refused)
        {
            creator(AUTH_IRQ);
            kos_task_t h = KOS_TASK_NONE;
            EXPECT_EQ(create("peer0", &h), -KOS_EPERM);
        }

        TEST_F(ProgramCreate, an_instance_is_free_again_once_it_is_dead)
        {
            creator(AUTH_TASKS);
            Thread* const c = sched::current();
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &h), 0);
            Thread* const e = entry_of(h);
            ASSERT_NE(e, nullptr);
            kernel().current(kickos_kernel_core()) = e;
            run_exit(0);
            kernel().current(kickos_kernel_core()) = c;
            {
                IrqLock lock;
                EXPECT_EQ(task_decl_state(1), 0) << "a dead instance still claims its declaration";
            }
            kos_task_t next = KOS_TASK_NONE;
            EXPECT_EQ(create("peer0", &next), 0);
        }

        TEST_F(ProgramCreate, the_next_start_reuses_the_instance_s_record_and_ends_the_kept_handle)
        {
            creator(AUTH_TASKS);
            Thread* const c = sched::current();
            uint32_t const holds = kernel().task_holds;
            kos_task_t kept = KOS_TASK_NONE;
            for (int i = 0; i < 1000; i++)
            {
                kos_task_t h = KOS_TASK_NONE;
                ASSERT_EQ(create("peer0", &h), 0) << "start " << i;
                if (kept != KOS_TASK_NONE)
                {
                    EXPECT_EQ(handle_index(h), handle_index(kept)) << "a record per incarnation";
                    int status = 0;
                    EXPECT_EQ(task_state_call(kept, &status), -KOS_EBADF)
                        << "the handle of the dead incarnation still names a task";
                }
                Thread* const e = entry_of(h);
                ASSERT_NE(e, nullptr);
                kernel().current(kickos_kernel_core()) = e;
                run_exit(0);
                kernel().current(kickos_kernel_core()) = c;
                kept = h;
            }
            EXPECT_EQ(kernel().task_holds, holds + 1u) << "only the last incarnation is held";
        }

        TEST_F(ProgramCreate, a_kept_handle_s_next_start_takes_the_dead_one_s_domain_on_a_full_pool)
        {
            creator(AUTH_TASKS);
            Thread* const c = sched::current();
            for (int i = 0; i < 3; i++)
            {
                kos_task_t h = KOS_TASK_NONE;
                ASSERT_EQ(create("peer0", &h), 0) << "start " << i << " on a full domain pool";
                Thread* const e = entry_of(h);
                ASSERT_NE(e, nullptr);
                kernel().current(kickos_kernel_core()) = e;
                run_exit(0);
                kernel().current(kickos_kernel_core()) = c;
                for (int d = 0; d < FIXTURE_DOMAIN_SLOTS; d++)
                {
                    if (g_domain_refs[d] == 0)
                    {
                        g_domain_live[d] = true;
                    }
                }
            }
        }

        TEST_F(ProgramCreate, an_instance_declared_with_no_restart_nor_on_request_starts_once)
        {
            creator(AUTH_TASKS, 0, 0);
            ASSERT_TRUE(kernel().threads.is_root(sched::current()));
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("main", &h), 0);
            end(h);
            kos_task_t again = KOS_TASK_NONE;
            EXPECT_EQ(create("main", &again), -KOS_EPERM)
                << "a second start of a single-use declaration, its image keeping its .data";
            ASSERT_EQ(create("back", &h), 0);
            end(h);
            EXPECT_EQ(create("back", &again), 0) << "a declaration with restart starts again";
            ASSERT_EQ(create("peer0", &h), 0);
            end(h);
            EXPECT_EQ(create("peer0", &again), 0) << "an on-request declaration starts again";
        }

        TEST_F(ProgramCreate, any_thread_of_the_init_starts_what_the_init_alone_may)
        {
            creator(AUTH_TASKS, 0, 0);
            Thread* const sibling = seat_pool(4, PRIO_CREATOR);
            join_task(sibling, sched::current()->task);
            kernel().current(kickos_kernel_core()) = sibling;
            kos_task_t h = KOS_TASK_NONE;
            EXPECT_EQ(create("main", &h), 0);
        }

        TEST_F(ProgramCreate, an_ended_instance_whose_members_still_die_is_not_started_again)
        {
            creator(AUTH_TASKS);
            Thread* const c = sched::current();
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &h), 0);
            Thread* const e = entry_of(h);
            ASSERT_NE(e, nullptr);
            ASSERT_EQ(task_slay(h), 0);
            kos_task_t again = KOS_TASK_NONE;
            EXPECT_EQ(create("peer0", &again), -KOS_EAGAIN);
            kernel().current(kickos_kernel_core()) = e;
            run_exit(0);
            kernel().current(kickos_kernel_core()) = c;
            EXPECT_EQ(create("peer0", &again), 0);
        }

        TEST_F(ProgramCreate, a_create_of_an_instance_still_dying_answers_retry_and_parks_nothing)
        {
            creator(AUTH_TASKS);
            Thread* const c = sched::current();
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &h), 0);
            ASSERT_EQ(task_slay(h), 0);
            kos_task_t again = KOS_TASK_NONE;
            EXPECT_EQ(create("peer0", &again), -KOS_EAGAIN);
            EXPECT_EQ(again, KOS_TASK_NONE);
            EXPECT_EQ(c->wait_kind, WAIT_NONE) << "the create parked";
        }

        TEST_F(ProgramCreate, an_instance_watch_raises_at_the_death_not_at_the_end_nor_mid_sweep)
        {
            creator(AUTH_TASKS);
            Thread* const c = sched::current();
            uint32_t base = KCAP_INVALID;
            uint32_t const note = note_for(c, 3u, &base);
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &h), 0);
            Thread* const e = entry_of(h);
            ASSERT_NE(e, nullptr);
            Task* record = nullptr;
            {
                IrqLock lock;
                record = task_resolve(h);
            }
            ASSERT_EQ(task_slay(h), 0);
            int64_t const w = watch("peer0", note);
            ASSERT_GE(w, 0);
            EXPECT_EQ(pending(c, base), 0u) << "raised at the end";
            uint16_t gen = 0;
            {
                IrqLock lock;
                gen = task_gen(record);
                (void)task_release(record, lock);
                task_member_leave(record, e, kernel().threads.index_of(e));
            }
            EXPECT_EQ(pending(c, base), 0u) << "raised while the last member still sweeps";
            {
                IrqLock lock;
                ASSERT_TRUE(task_sweep_done(record));
                task_report_death(record, gen, lock);
            }
            EXPECT_EQ(pending(c, base), 1u << 3) << "not raised at the death";
            EXPECT_TRUE(none_armed()) << "a raised watch stays armed";
            kos_task_t next = KOS_TASK_NONE;
            EXPECT_EQ(create("peer0", &next), 0);
            IrqLock lock;
            EXPECT_EQ(handle_close(c, static_cast<uint32_t>(w), lock), 0) << "the spent watch";
        }

        // A task the last life created may still hold a window on its memory: the next life waits
        // for that task to be gone, and the watch reports it.
        TEST_F(ProgramCreate, a_restart_waits_for_the_tasks_the_last_life_created)
        {
            creator(AUTH_TASKS | AUTH_IRQ);
            Thread* const c = sched::current();
            uint32_t base = KCAP_INVALID;
            uint32_t const note = note_for(c, 3u, &base);
            Thread* const borrower = lent_and_ended(c);
            ASSERT_NE(borrower, nullptr);
            EXPECT_EQ(borrower->cancel_kind, kickos::CANCEL_SLAY) << "its creator's death left it";

            kos_task_t next = KOS_TASK_NONE;
            EXPECT_EQ(create("peer0", &next), -KOS_EAGAIN);
            ASSERT_GE(watch("peer0", note), 0) << "nothing was in the way";
            EXPECT_EQ(pending(c, base), 0u);
            kernel().current(kickos_kernel_core()) = borrower;
            run_exit(0);
            kernel().current(kickos_kernel_core()) = c;
            EXPECT_EQ(pending(c, base), 1u << 3) << "the borrower's death was not reported";
            EXPECT_EQ(create("peer0", &next), 0);
        }

        TEST_F(ProgramCreate, a_restart_waits_for_no_task_whose_create_was_refused)
        {
            creator(AUTH_TASKS | AUTH_IRQ);
            Thread* const c = sched::current();
            ASSERT_NE(run_peer0(), nullptr);
            give(1u);
            kos_task_t refused = KOS_TASK_NONE;
            EXPECT_EQ(create("peer1", &refused), -KOS_EACCES) << "a pin peer0 does not hold";
            g_block.p.pins = nullptr;
            g_block.p.pin_count = 0u;
            run_exit(0);
            kernel().current(kickos_kernel_core()) = c;
            kos_task_t next = KOS_TASK_NONE;
            EXPECT_EQ(create("peer0", &next), 0) << "the refused create still counts as a task of the last life";
        }

        TEST_F(ProgramCreate, an_instance_watch_on_a_live_instance_waits_it_out_and_raises_once)
        {
            creator(AUTH_TASKS);
            Thread* const c = sched::current();
            uint32_t base = KCAP_INVALID;
            uint32_t const note = note_for(c, 5u, &base);
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &h), 0);
            int64_t const w = watch("peer0", note);
            ASSERT_GE(w, 0) << "a live instance is in the way";
            EXPECT_EQ(pending(c, base), 0u);
            end(h);
            EXPECT_EQ(pending(c, base), 1u << 5);
            {
                IrqLock lock;
                int err = 0;
                static_cast<Notification*>(cap_resolve_e(c, base, CapType::CAP_NOTIFY, 0, &err))
                    ->pending = 0;
            }
            ASSERT_EQ(create("peer0", &h), 0);
            end(h);
            EXPECT_EQ(pending(c, base), 0u) << "the watch raised twice";
            IrqLock lock;
            EXPECT_EQ(handle_close(c, static_cast<uint32_t>(w), lock), 0);
        }

        TEST_F(ProgramCreate, an_arm_with_nothing_in_the_way_answers_already_and_stores_nothing)
        {
            creator(AUTH_TASKS);
            Thread* const c = sched::current();
            uint32_t const note = note_for(c, 1u);
            uint16_t const head = c->task->caps.free_head;
            EXPECT_EQ(watch("peer0", note), -KOS_EALREADY) << "never started";
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &h), 0);
            end(h);
            EXPECT_EQ(watch("peer0", note), -KOS_EALREADY) << "dead and swept";
            EXPECT_EQ(c->task->caps.free_head, head) << "an arm answering already took a slot";
            EXPECT_TRUE(none_armed());
        }

        TEST_F(ProgramCreate, closing_an_instance_watch_disarms_it_and_gives_its_reference_back)
        {
            creator(AUTH_TASKS);
            Thread* const c = sched::current();
            uint32_t base = KCAP_INVALID;
            uint32_t const note = note_for(c, 2u, &base);
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &h), 0);
            uint8_t const refs = refs_of(c, base);
            int64_t const w = watch("peer0", note);
            ASSERT_GE(w, 0);
            EXPECT_EQ(refs_of(c, base), refs + 1u) << "the watch holds no reference";
            {
                IrqLock lock;
                ASSERT_EQ(handle_close(c, static_cast<uint32_t>(w), lock), 0);
            }
            EXPECT_EQ(refs_of(c, base), refs);
            EXPECT_TRUE(none_armed());
            end(h);
            EXPECT_EQ(pending(c, base), 0u) << "a closed watch raised";
        }

        TEST_F(ProgramCreate, the_watcher_s_death_sweeps_its_instance_watch_with_its_reference)
        {
            creator(AUTH_TASKS);
            Thread* const c = sched::current();
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &h), 0);
            Thread* const w = seat_pool(5, PRIO_CREATOR);
            join_task(w, task(1));
            attach_caps(w, KICKOS_SEAM_CAP_WIDTH);
            testfix::seat_authority(w, AUTH_TASKS);
            ASSERT_TRUE(w->task->set.add(reinterpret_cast<uintptr_t>(&g_block), sizeof(g_block),
                                         ARCH_MPU_R | ARCH_MPU_W));
            kernel().current(kickos_kernel_core()) = w;
            uint32_t base = KCAP_INVALID;
            uint32_t const note = note_for(w, 0u, &base);
            int obj = 0;
            {
                IrqLock lock;
                obj = cap_lookup(w, base)->obj;
            }
            ASSERT_GE(watch(w, "peer0", note), 0);
            run_exit(0);
            kernel().current(kickos_kernel_core()) = c;
            EXPECT_TRUE(testfix::no_watch_listed()) << "the swept watch stays listed";
            EXPECT_LT(kernel().notifies.live_index(obj), 0) << "the swept watch kept its reference";
        }

        TEST_F(ProgramCreate, a_full_table_refuses_an_instance_watch_and_spends_nothing)
        {
            creator(AUTH_TASKS);
            Thread* const c = sched::current();
            uint32_t base = KCAP_INVALID;
            uint32_t const note = note_for(c, 0u, &base);
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &h), 0);
            while (true)
            {
                uint32_t copy = KCAP_INVALID;
                if (notify_badge(c, base, 7u, &copy) != 0)
                {
                    break;
                }
            }
            uint8_t const refs = refs_of(c, base);
            EXPECT_EQ(watch("peer0", note), -KOS_EMFILE);
            EXPECT_EQ(refs_of(c, base), refs) << "a refused arm kept a reference";
            EXPECT_TRUE(none_armed());
        }

        TEST_F(ProgramCreate, two_watchers_are_both_raised_and_the_second_create_finds_it_live)
        {
            creator(AUTH_TASKS);
            Thread* const c = sched::current();
            Thread* const c2 = co_creator(5, AUTH_TASKS);
            ASSERT_FALSE(HasFailure());
            uint32_t base = KCAP_INVALID;
            uint32_t base2 = KCAP_INVALID;
            uint32_t const note = note_for(c, 1u, &base);
            uint32_t const note2 = note_for(c2, 2u, &base2);
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &h), 0);
            ASSERT_GE(watch("peer0", note), 0);
            ASSERT_GE(watch(c2, "peer0", note2), 0);
            end(h);
            EXPECT_EQ(pending(c, base), 1u << 1);
            EXPECT_EQ(pending(c2, base2), 1u << 2);
            kos_task_t first = KOS_TASK_NONE;
            EXPECT_EQ(create("peer0", &first), 0);
            kernel().current(kickos_kernel_core()) = c2;
            EXPECT_EQ(create("peer0", &first), -KOS_EBUSY);
            kernel().current(kickos_kernel_core()) = c;
        }

        TEST_F(ProgramCreate, a_re_arm_by_the_same_thread_replaces_its_watch_under_a_new_handle)
        {
            creator(AUTH_TASKS);
            Thread* const c = sched::current();
            uint32_t base1 = KCAP_INVALID;
            uint32_t base2 = KCAP_INVALID;
            uint32_t const note1 = note_for(c, 1u, &base1);
            uint32_t const note2 = note_for(c, 2u, &base2);
            uint8_t const refs1 = refs_of(c, base1);
            uint8_t const refs2 = refs_of(c, base2);
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &h), 0);
            int64_t const w1 = watch("peer0", note1);
            ASSERT_GE(w1, 0);
            uint16_t const head = c->task->caps.free_head;
            int64_t const w2 = watch("peer0", note2);
            ASSERT_GE(w2, 0);
            EXPECT_NE(w2, w1) << "the replacement kept the replaced handle";
            EXPECT_EQ(w2 & KCAP_INDEX_MASK, w1 & KCAP_INDEX_MASK) << "a second entry";
            EXPECT_EQ(c->task->caps.free_head, head) << "the re-arm took a slot";
            EXPECT_EQ(testfix::watch_list(DECL_PEER0).size(), 1u);
            EXPECT_EQ(refs_of(c, base1), refs1) << "the replaced watch kept its reference";
            EXPECT_EQ(refs_of(c, base2), refs2 + 1u);
            {
                IrqLock lock;
                EXPECT_EQ(handle_close(c, static_cast<uint32_t>(w1), lock), -KOS_EBADF)
                    << "the replaced handle still names the entry";
            }
            ASSERT_EQ(testfix::watch_list(DECL_PEER0).size(), 1u) << "the old handle's close disarmed";
            end(h);
            EXPECT_EQ(pending(c, base1), 0u) << "the replaced watch raised";
            EXPECT_EQ(pending(c, base2), 1u << 2) << "the replacement did not raise";
            ASSERT_EQ(create("peer0", &h), 0);
            int64_t const w3 = watch("peer0", note1);
            ASSERT_GE(w3, 0);
            EXPECT_EQ(w3 & KCAP_INDEX_MASK, w1 & KCAP_INDEX_MASK) << "a raised watch was not taken over";
            EXPECT_EQ(testfix::watch_list(DECL_PEER0).size(), 1u);
            {
                IrqLock lock;
                EXPECT_EQ(handle_close(c, static_cast<uint32_t>(w2), lock), -KOS_EBADF);
            }
            end(h);
            EXPECT_EQ(pending(c, base1), 1u << 1) << "the re-arm over a raised watch did not raise";
            {
                IrqLock lock;
                EXPECT_EQ(handle_close(c, static_cast<uint32_t>(w3), lock), 0);
            }
            EXPECT_TRUE(testfix::no_watch_listed());
            EXPECT_EQ(refs_of(c, base1), refs1);
            EXPECT_EQ(refs_of(c, base2), refs2);
        }

        TEST_F(ProgramCreate, another_task_keeps_its_own_watch_when_this_one_re_arms)
        {
            creator(AUTH_TASKS);
            Thread* const c = sched::current();
            Thread* const c2 = co_creator(5, AUTH_TASKS);
            uint32_t base = KCAP_INVALID;
            uint32_t base2 = KCAP_INVALID;
            uint32_t const note = note_for(c, 1u, &base);
            uint32_t const note2 = note_for(c2, 2u, &base2);
            uint32_t other = KCAP_INVALID;
            ASSERT_EQ(notify_badge(c, base, 3u, &other), 0);
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &h), 0);
            ASSERT_GE(watch("peer0", note), 0);
            int64_t const w2 = watch(c2, "peer0", note2);
            ASSERT_GE(w2, 0);
            ASSERT_GE(watch("peer0", other), 0);
            EXPECT_EQ(testfix::watch_list(DECL_PEER0).size(), 2u) << "one watch per task";
            end(h);
            EXPECT_EQ(pending(c, base), 1u << 3) << "the re-arming task's watch";
            EXPECT_EQ(pending(c2, base2), 1u << 2) << "the other task's watch went with the re-arm";
            IrqLock lock;
            EXPECT_EQ(handle_close(c2, static_cast<uint32_t>(w2), lock), 0);
        }

        TEST_F(ProgramCreate, a_sibling_s_watch_replaces_the_one_its_task_holds)
        {
            creator(AUTH_TASKS);
            Thread* const c = sched::current();
            Thread* const s = sibling(5);
            uint32_t base = KCAP_INVALID;
            uint32_t base2 = KCAP_INVALID;
            uint32_t const note = note_for(c, 1u, &base);
            uint32_t const note2 = note_for(c, 2u, &base2);
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &h), 0);
            int64_t const w1 = watch("peer0", note);
            ASSERT_GE(w1, 0);
            int64_t const w2 = watch(s, "peer0", note2);
            ASSERT_GE(w2, 0);
            EXPECT_EQ(testfix::watch_list(DECL_PEER0).size(), 1u) << "one watch per task";
            {
                IrqLock lock;
                EXPECT_EQ(handle_close(c, static_cast<uint32_t>(w1), lock), -KOS_EBADF)
                    << "the replaced handle still names the entry";
            }
            end(h);
            EXPECT_EQ(pending(c, base), 0u) << "the replaced watch raised";
            EXPECT_EQ(pending(c, base2), 1u << 2) << "the sibling's watch did not raise";
            IrqLock lock;
            EXPECT_EQ(handle_close(c, static_cast<uint32_t>(w2), lock), 0);
        }

        TEST_F(ProgramCreate, a_refused_re_arm_keeps_the_earlier_watch)
        {
            creator(AUTH_TASKS);
            Thread* const c = sched::current();
            uint32_t base1 = KCAP_INVALID;
            uint32_t base2 = KCAP_INVALID;
            uint32_t const note1 = note_for(c, 1u, &base1);
            uint32_t const note2 = note_for(c, 2u, &base2);
            uint32_t waiter = KCAP_INVALID;
            ASSERT_EQ(notify_badge(c, base2, 4u, &waiter), 0);
            {
                IrqLock lock;
                ASSERT_EQ(cap_narrow(c, waiter, CAP_WAIT, lock), 0);
            }
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &h), 0);
            int64_t const w1 = watch("peer0", note1);
            ASSERT_GE(w1, 0);
            EXPECT_EQ(watch("peer0", waiter), -KOS_EACCES);
            uint8_t& full = refs_of(c, base2);
            uint8_t const refs2 = full;
            full = UINT8_MAX;
            EXPECT_EQ(watch("peer0", note2), -KOS_EOVERFLOW);
            full = refs2;
            {
                IrqLock lock;
                CapEntry const* const e = cap_lookup(c, static_cast<uint32_t>(w1));
                ASSERT_NE(e, nullptr) << "a refused re-arm took the handle";
                EXPECT_EQ(notify_cap_bit(*e), 1u);
            }
            ASSERT_EQ(testfix::watch_list(DECL_PEER0).size(), 1u);
            EXPECT_TRUE(testfix::any_watch_armed()) << "a refused re-arm disarmed";
            end(h);
            EXPECT_EQ(pending(c, base1), 1u << 1) << "the earlier watch did not raise";
            EXPECT_EQ(pending(c, base2), 0u);
            IrqLock lock;
            EXPECT_EQ(handle_close(c, static_cast<uint32_t>(w1), lock), 0);
        }

        TEST_F(ProgramCreate, a_re_arm_onto_the_same_notification_is_taken_at_a_full_count)
        {
            creator(AUTH_TASKS);
            Thread* const c = sched::current();
            uint32_t base = KCAP_INVALID;
            uint32_t const note1 = note_for(c, 1u, &base);
            uint32_t note2 = KCAP_INVALID;
            ASSERT_EQ(notify_badge(c, base, 2u, &note2), 0);
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &h), 0);
            ASSERT_GE(watch("peer0", note1), 0);
            uint8_t& full = refs_of(c, base);
            uint8_t const refs = full;
            full = UINT8_MAX;
            int64_t const w = watch("peer0", note2);
            uint8_t const after = full;
            full = refs;
            ASSERT_GE(w, 0) << "a re-arm onto the notification it holds was refused";
            EXPECT_EQ(after, UINT8_MAX) << "the re-arm moved the count";
            end(h);
            EXPECT_EQ(pending(c, base), 1u << 2) << "the re-arm kept the old bit";
            {
                IrqLock lock;
                EXPECT_EQ(handle_close(c, static_cast<uint32_t>(w), lock), 0);
            }
            EXPECT_EQ(refs_of(c, base), refs - 1u);
        }

        // Each declaration has its own list: a raise of peer0 reads no link of peer1's list past
        // its head, which is poisoned to fault where one is followed.
        TEST_F(ProgramCreate, a_raise_of_one_declaration_walks_none_of_another_s_list)
        {
            creator(AUTH_TASKS | AUTH_IRQ);
            Thread* const c = sched::current();
            Thread* const c2 = co_creator(5, AUTH_TASKS | AUTH_IRQ);
            ASSERT_EQ(kernel().tasks()[POISON_SLOT].caps.chunks, nullptr)
                << "fixture: the poison names a table";
            uint32_t base = KCAP_INVALID;
            uint32_t base2 = KCAP_INVALID;
            uint32_t const note = note_for(c, 1u, &base);
            uint32_t const note2 = note_for(c2, 2u, &base2);
            uint32_t other = KCAP_INVALID;
            ASSERT_EQ(notify_badge(c, base, 3u, &other), 0);
            kos_task_t h0 = KOS_TASK_NONE;
            kos_task_t h1 = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &h0), 0);
            ASSERT_EQ(create("peer1", &h1), 0);
            ASSERT_GE(watch("peer0", note), 0);
            ASSERT_GE(watch("peer1", other), 0);
            ASSERT_GE(watch(c2, "peer1", note2), 0);
            std::vector<uint16_t> const a = testfix::watch_list(DECL_PEER0);
            std::vector<uint16_t> const b = testfix::watch_list(DECL_PEER1);
            ASSERT_EQ(a.size(), 1u);
            ASSERT_EQ(b.size(), 2u);
            int const slot = static_cast<int>(c->task - kernel().tasks().base);
            int const slot2 = static_cast<int>(c2->task - kernel().tasks().base);
            EXPECT_EQ((a[0] >> 8) - 1, slot);
            EXPECT_EQ((b[0] >> 8) - 1, slot2) << "the last armed heads its list";
            EXPECT_EQ((b[1] >> 8) - 1, slot);
            CapEntry* const first = testfix::watch_entry(b[0]);
            uint32_t const links = first->obj_gen;
            first->obj_gen = (links & 0xFFFF0000u) | POISON_LINK;
            end(h0);
            first->obj_gen = links;
            EXPECT_EQ(pending(c, base), 1u << 1);
            EXPECT_EQ(testfix::watch_list(DECL_PEER1), b) << "peer0's raise moved peer1's list";
            for (uint16_t x : b)
            {
                EXPECT_TRUE(testfix::watch_armed(*testfix::watch_entry(x)));
            }
            end(h1);
            EXPECT_EQ(pending(c, base), (1u << 1) | (1u << 3));
            EXPECT_EQ(pending(c2, base2), 1u << 2);
        }

        // A close unlinks through its own two links: a list's head, poisoned past it, is never
        // read for a close below it, and every sentinel stands after each close.
        TEST_F(ProgramCreate, a_close_unlinks_in_place_and_keeps_the_sentinels)
        {
            creator(AUTH_TASKS);
            Thread* const c = sched::current();
            ASSERT_EQ(kernel().tasks()[POISON_SLOT].caps.chunks, nullptr)
                << "fixture: the poison names a table";
            Thread* t[4] = {c, nullptr, nullptr, nullptr};
            for (int i = 1; i < 4; i++)
            {
                t[i] = co_creator(4 + i, AUTH_TASKS);
            }
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &h), 0);
            uint32_t w[4] = {};
            for (int i = 0; i < 4; i++)
            {
                int64_t const r = watch(t[i], "peer0", note_for(t[i], 1u));
                ASSERT_GE(r, 0);
                w[i] = static_cast<uint32_t>(r);
            }
            bool broken = false;
            std::vector<uint16_t> list = testfix::watch_list(DECL_PEER0, &broken);
            ASSERT_FALSE(broken);
            ASSERT_EQ(list.size(), 4u);
            EXPECT_EQ(testfix::watch_prev(*testfix::watch_entry(list[0])), 0u) << "the head's back link";
            EXPECT_EQ(testfix::watch_next(*testfix::watch_entry(list[3])), 0u) << "the tail's link";
            // The list runs t[3], t[2], t[1], t[0]: close t[1], below the poisoned head.
            CapEntry* const head = testfix::watch_entry(list[0]);
            uint32_t const links = head->obj_gen;
            head->obj_gen = (links & 0xFFFF0000u) | POISON_LINK;
            {
                IrqLock lock;
                ASSERT_EQ(handle_close(t[1], w[1], lock), 0);
            }
            EXPECT_EQ(head->obj_gen & 0xFFFFu, POISON_LINK) << "the close wrote the head";
            head->obj_gen = links;
            list = testfix::watch_list(DECL_PEER0, &broken);
            ASSERT_FALSE(broken);
            ASSERT_EQ(list.size(), 3u);
            {
                IrqLock lock;
                ASSERT_EQ(handle_close(t[0], w[0], lock), 0) << "the tail";
            }
            list = testfix::watch_list(DECL_PEER0, &broken);
            ASSERT_FALSE(broken);
            ASSERT_EQ(list.size(), 2u);
            EXPECT_EQ(testfix::watch_next(*testfix::watch_entry(list[1])), 0u) << "the new tail's link";
            {
                IrqLock lock;
                ASSERT_EQ(handle_close(t[3], w[3], lock), 0) << "the head";
            }
            list = testfix::watch_list(DECL_PEER0, &broken);
            ASSERT_FALSE(broken);
            ASSERT_EQ(list.size(), 1u);
            EXPECT_EQ(testfix::watch_prev(*testfix::watch_entry(list[0])), 0u) << "the new head's back link";
            {
                IrqLock lock;
                ASSERT_EQ(handle_close(t[2], w[2], lock), 0) << "the last";
            }
            EXPECT_EQ(kernel().start_watches()[static_cast<int>(DECL_PEER0)], 0u) << "an empty head";
        }

        TEST_F(ProgramCreate, an_instance_watch_is_refused_as_a_create_of_it_would_be)
        {
            creator(AUTH_TASKS);
            Thread* const c = sched::current();
            uint32_t base = KCAP_INVALID;
            uint32_t const note = note_for(c, 4u, &base);
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &h), 0);
            uint32_t w = KCAP_INVALID;
            EXPECT_EQ(watch_call(c, watch_spec(KOS_WATCH_INSTANCE, 0u), decl_named("peer0"), note, &w),
                      -KOS_EINVAL)
                << "no event: the close disarms";
            EXPECT_EQ(watch("peer", note), -KOS_ENOENT);
            EXPECT_EQ(watch("main", note), -KOS_EPERM) << "an instance the init alone starts";
            EXPECT_EQ(watch("peer1", note), -KOS_EPERM) << "a declared authority the caller lacks";
            EXPECT_EQ(watch("peer0", KCAP_INVALID), -KOS_EBADF) << "no notification";
            uint32_t waiter = KCAP_INVALID;
            ASSERT_EQ(notify_badge(c, base, 6u, &waiter), 0);
            {
                IrqLock lock;
                ASSERT_EQ(cap_narrow(c, waiter, CAP_WAIT, lock), 0);
            }
            EXPECT_EQ(watch("peer0", waiter), -KOS_EACCES) << "a notification capability without SIGNAL";
            EXPECT_TRUE(none_armed());
        }

        TEST_F(ProgramCreate, an_instance_watch_asks_the_task_authority_of_its_caller)
        {
            creator(AUTH_IRQ);
            uint32_t const note = note_for(sched::current(), 0u);
            EXPECT_EQ(watch("peer0", note), -KOS_EPERM);
        }

        TEST_F(ProgramCreate, an_instance_watch_on_a_declaration_that_started_once_is_refused)
        {
            creator(AUTH_TASKS, 0, 0);
            uint32_t const note = note_for(sched::current(), 0u);
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("main", &h), 0);
            EXPECT_EQ(watch("main", note), -KOS_EPERM) << "while it runs";
            end(h);
            EXPECT_EQ(watch("main", note), -KOS_EPERM) << "once dead";
        }

        // A creator above a medium thread that keeps the CPU waits on a member below both: the
        // member runs its death out only on the creator's priority.
        class DeathLend : public ProgramCreate
        {
          protected:
            static constexpr uint8_t PRIO_SPIN = 7;
            static constexpr uint8_t PRIO_OWNER = 5;
            static constexpr int SLOT_SPIN = 6;
            static constexpr int SLOT_OWNER = 7;

            // peer0 stopped with its entry still to run its exit, the creator keeping its hold,
            // and a spinner ready; or, where `stop` does not hold, peer0 live.
            void dying_with_spinner(bool stop = true, uint32_t authority = AUTH_TASKS)
            {
                creator(authority);
                c_ = sched::current();
                ASSERT_EQ(create("peer0", &h_), 0);
                e_ = entry_of(h_);
                ASSERT_NE(e_, nullptr);
                {
                    IrqLock lock;
                    record_ = task_resolve(h_);
                    if (stop)
                    {
                        task_stop(record_, lock);
                    }
                }
                spin_ = seat_pool(SLOT_SPIN, PRIO_SPIN);
                g_dying = Dying{record_, e_, c_};
                g_lent = Lent{nullptr, 0u, 0u, 0u, 0u};
                g_owner = nullptr;
                ASSERT_EQ(e_->prio, PRIO_PEER);
                ASSERT_LT(PRIO_PEER, PRIO_SPIN);
                ASSERT_LT(PRIO_SPIN, PRIO_CREATOR);
            }

            // The creator waits on an INSTANCE watch of peer0, which stops nothing: the members'
            // own waits stand while it lends.
            int64_t watch_wait()
            {
                uint32_t const note = note_for(c_, 9u);
                EXPECT_GE(watch("peer0", note), 0);
                return notify_wait(c_, note, 1u << 9, deadline_in(1000000u));
            }

            // The creator arms a DEAD watch of peer0 on bit 9 of a notification.
            void watch_death()
            {
                death_note_ = note_for(c_, 9u);
                ASSERT_EQ(watch_call(c_, watch_spec(KOS_WATCH_TASK, KOS_TASK_DEAD), h_, death_note_, 0),
                          0);
            }

            int64_t death_wait()
            {
                return notify_wait(c_, death_note_, 1u << 9, deadline_in(1000000u));
            }

            uint32_t death_note_ = KCAP_INVALID;

            Thread* c_ = nullptr;
            Thread* e_ = nullptr;
            Thread* spin_ = nullptr;
            Task* record_ = nullptr;
            kos_task_t h_ = KOS_TASK_NONE;
        };

        TEST_F(DeathLend, a_wait_on_a_death_lends_its_priority_so_the_dying_member_outruns_a_spinner)
        {
            dying_with_spinner();
            watch_death();
            wake_next_park(the_member_dies_watched);
            EXPECT_EQ(death_wait(), notify_wait_bits(1u << 9)) << "the spinner starved the death";
            EXPECT_EQ(g_lent.ran, e_) << "the switch away from the waiter chose another thread";
            EXPECT_EQ(g_lent.member_prio, PRIO_CREATOR);
            EXPECT_EQ(g_lent.member_recomputed, PRIO_CREATOR)
                << "a recompute of the member's priority drops the lend";
        }

        // The slay returns at once, its hold kept until the death; the death's watch armed before
        // it lends to the member it stopped through the rest of its death.
        TEST_F(DeathLend, a_wait_on_a_slain_task_s_death_lends_its_priority_to_the_member_it_stopped)
        {
            dying_with_spinner(false);
            watch_death();
            ASSERT_EQ(task_slay(h_), 0);
            ASSERT_EQ(c_->wait_kind, WAIT_NONE) << "the slay parked";
            ASSERT_EQ(e_->cancel_kind, CANCEL_SLAY) << "the slay returned before the stop";
            {
                IrqLock lock;
                ASSERT_TRUE(task_owned_by(record_, c_->task))
                    << "the slay let go before the death";
            }
            wake_next_park(the_member_dies_watched);
            EXPECT_EQ(death_wait(), notify_wait_bits(1u << 9)) << "the spinner starved the death";
            EXPECT_EQ(g_lent.ran, e_) << "the switch away from the waiter chose the spinner";
            EXPECT_EQ(g_lent.member_prio, PRIO_CREATOR);
            {
                IrqLock lock;
                EXPECT_FALSE(task_owned_by(record_, c_->task))
                    << "the hold outlived the death";
            }
            kos_task_t next = KOS_TASK_NONE;
            EXPECT_EQ(create("peer0", &next), 0);
        }

        TEST_F(DeathLend, a_timeout_ends_the_lend_before_the_waiter_resumes)
        {
            dying_with_spinner();
            watch_death();
            wake_next_park(the_deadline_passes_lent);
            EXPECT_EQ(death_wait(), -KOS_ETIMEDOUT);
            EXPECT_EQ(g_lent.member_prio, PRIO_CREATOR) << "fixture: nothing was lent";
            EXPECT_EQ(g_lent.member_cut, PRIO_PEER) << "the member keeps the lend of a wait timed out";
            EXPECT_EQ(e_->prio, PRIO_PEER);
        }

        TEST_F(DeathLend, a_cancel_ends_the_lend_before_the_waiter_resumes)
        {
            dying_with_spinner();
            watch_death();
            wake_next_park(the_creator_is_killed_lent);
            EXPECT_EQ(death_wait(), -KOS_ECANCELED);
            EXPECT_EQ(g_lent.member_prio, PRIO_CREATOR) << "fixture: nothing was lent";
            EXPECT_EQ(g_lent.member_cut, PRIO_PEER) << "the member keeps the lend of a wait cancelled";
            EXPECT_EQ(e_->prio, PRIO_PEER);
        }

        TEST_F(DeathLend, the_lend_passes_through_a_member_parked_on_a_mutex_and_back)
        {
            dying_with_spinner();
            static uint32_t word = 0;
            Thread* const owner = seat_pool(SLOT_OWNER, PRIO_OWNER);
            WordRecord* m = nullptr;
            {
                IrqLock lock;
                m = own_mutex(owner, &word);
                park_mutex_waiter(e_, m);
                sched::set_prio(owner, thread_effective_prio(owner), lock);
            }
            ASSERT_EQ(owner->prio, PRIO_PEER) << "fixture: the member lends the owner nothing";
            g_owner = owner;
            wake_next_park(the_deadline_passes_lent);
            EXPECT_EQ(watch_wait(), -KOS_ETIMEDOUT);
            EXPECT_EQ(g_lent.member_prio, PRIO_CREATOR);
            EXPECT_EQ(g_lent.owner_prio, PRIO_CREATOR) << "the lend stops at the member's mutex";
            EXPECT_EQ(owner->prio, PRIO_PEER) << "the owner keeps a lend the waiter took back";
        }

        TEST_F(DeathLend, a_lend_crosses_every_death_and_mutex_edge_and_comes_back)
        {
            dying_with_spinner();
            // peer0's member waits on o1's mutex, o1 on a watch of t2's death, whose member waits
            // on o2's mutex, o2 on a watch of t3's death: two death edges past the creator's own.
            static uint32_t w1 = 0;
            static uint32_t w2 = 0;
            Task* const t2 = task(1);
            Task* const t3 = task(2);
            Thread* const o1 = seat_pool(SLOT_OWNER, PRIO_OWNER);
            Thread* const e2 = seat_pool(SLOT_OWNER + 1, 4);
            Thread* const o2 = seat_pool(SLOT_OWNER + 2, 4);
            Thread* const e3 = seat_pool(SLOT_OWNER + 3, 3);
            attach_caps(e2, KICKOS_SEAM_CAP_WIDTH);
            attach_caps(e3, KICKOS_SEAM_CAP_WIDTH);
            join_task(e2, t2);
            join_task(e3, t3);
            {
                IrqLock lock;
                park_mutex_waiter(e_, own_mutex(o1, &w1));
                park_mutex_waiter(e2, own_mutex(o2, &w2));
            }
            park_watch_waiter(o1, t2);
            park_watch_waiter(o2, t3);
            {
                IrqLock lock;
                pi_settle(o1, lock);
                pi_settle(o2, lock);
            }
            uint8_t const e3_before = e3->prio;
            ASSERT_LT(e3_before, PRIO_CREATOR) << "fixture: the far member is lent to already";
            g_owner = e3;
            wake_next_park(the_deadline_passes_lent);
            EXPECT_EQ(watch_wait(), -KOS_ETIMEDOUT);
            EXPECT_EQ(g_lent.owner_prio, PRIO_CREATOR)
                << "the lend stops before the second death edge";
            EXPECT_EQ(e3->prio, e3_before) << "the far member keeps a lend the waiter took back";
            IrqLock lock;
            EXPECT_EQ(thread_effective_prio(e3), e3->prio);
        }

        TEST_F(DeathLend, two_waiters_on_one_death_leave_in_either_order)
        {
            for (bool const second_first : {false, true})
            {
                SCOPED_TRACE(second_first);
                if (second_first)
                {
                    TearDown();
                    SetUp();
                }
                dying_with_spinner();
                Thread* const second = seat_pool(SLOT_OWNER, PRIO_SPIN);
                park_watch_waiter(second, record_);
                {
                    IrqLock lock;
                    pi_settle(e_, lock);
                }
                ASSERT_EQ(e_->prio, PRIO_SPIN) << "fixture: the second waiter lends nothing";
                g_two = TwoWaiters{second, second_first, 0u, 0u};
                wake_next_park(two_waiters_leave);
                EXPECT_EQ(watch_wait(), -KOS_ETIMEDOUT);
                EXPECT_EQ(g_two.with_both, PRIO_CREATOR);
                if (second_first)
                {
                    EXPECT_EQ(g_two.with_one, PRIO_CREATOR) << "the higher waiter's lend went";
                }
                else
                {
                    EXPECT_EQ(g_two.with_one, PRIO_SPIN) << "the lower waiter's lend did not stand";
                }
                EXPECT_EQ(e_->prio, PRIO_PEER);
            }
        }

        // The creator locks a mutex a lent member of the dying task holds: the member takes the
        // creator's priority over the lend, and keeps it while the creator is queued.
        TEST_F(DeathLend, a_contended_lock_raises_a_lent_member_and_the_lend_does_not_undo_it)
        {
            dying_with_spinner();
            Thread* const slayer = seat_pool(SLOT_OWNER, PRIO_SPIN);
            g_block.lock_word = 0;
            park_watch_waiter(slayer, record_);
            {
                IrqLock lock;
                pi_settle(e_, lock);
                (void)own_mutex(e_, &g_block.lock_word);
            }
            ASSERT_EQ(e_->prio, PRIO_SPIN) << "fixture: the member is not lent to";
            wake_next_park(the_deadline_passes_lent);
            EXPECT_EQ(mutex_lock(reinterpret_cast<uintptr_t>(&g_block.lock_word), deadline_in(1000000u)),
                      -KOS_ETIMEDOUT);
            EXPECT_EQ(g_lent.member_prio, PRIO_CREATOR)
                << "the lend's recompute undid the lock's raise of the holder";
            EXPECT_EQ(e_->prio, PRIO_SPIN) << "the holder keeps the raise of a waiter gone";
        }

        // A waiter on a watch of an unrelated task's death, whose member the fixture leaves
        // unlent: a lock contended elsewhere recomputes nothing of that task, the walk being the
        // lock's own.
        TEST_F(DeathLend, a_contended_lock_visits_no_task_an_unrelated_death_waiter_awaits)
        {
            dying_with_spinner();
            Task* const other = task(1);
            Thread* const member = seat_pool(SLOT_OWNER, 3);
            attach_caps(member, KICKOS_SEAM_CAP_WIDTH);
            join_task(member, other);
            Thread* const waiter = seat_pool(SLOT_OWNER + 1, PRIO_SPIN);
            Thread* const holder = seat_pool(SLOT_OWNER + 2, PRIO_OWNER);
            g_block.lock_word = 0;
            park_watch_waiter(waiter, other);
            {
                IrqLock lock;
                (void)own_mutex(holder, &g_block.lock_word);
            }
            ASSERT_EQ(member->prio, 3) << "fixture: the unrelated member was lent to";
            g_owner = holder;
            wake_next_park(the_deadline_passes_lent);
            EXPECT_EQ(mutex_lock(reinterpret_cast<uintptr_t>(&g_block.lock_word), deadline_in(1000000u)),
                      -KOS_ETIMEDOUT);
            EXPECT_EQ(g_lent.owner_prio, PRIO_CREATOR) << "fixture: the lock lent nothing";
            EXPECT_EQ(member->prio, 3) << "the lock recomputed a task nothing it raised awaits";
        }

        // The creator holds a mutex the member it slays waits on: the stop cuts that wait in the
        // slay's own lock hold, and the death its watch reports follows the member's exit.
        TEST_F(DeathLend, a_slay_holding_a_mutex_its_member_waits_on_stops_the_member)
        {
            creator(AUTH_TASKS);
            c_ = sched::current();
            ASSERT_EQ(create("peer0", &h_), 0);
            e_ = entry_of(h_);
            ASSERT_NE(e_, nullptr);
            uint32_t base = KCAP_INVALID;
            uint32_t const note = note_for(c_, 9u, &base);
            ASSERT_EQ(watch_call(c_, watch_spec(KOS_WATCH_TASK, KOS_TASK_DEAD), h_, note, 0),
                      0);
            g_block.lock_word = 0;
            {
                IrqLock lock;
                park_mutex_waiter(e_, own_mutex(c_, &g_block.lock_word));
            }
            EXPECT_EQ(task_slay(h_), 0);
            EXPECT_NE(e_->wait_kind, WAIT_MUTEX) << "the member still waits on the slayer's mutex";
            EXPECT_EQ(pending(c_, base), 0u) << "the death reported before the member's exit";
            kernel().current(kickos_kernel_core()) = e_;
            run_exit(0);
            kernel().current(kickos_kernel_core()) = c_;
            EXPECT_EQ(pending(c_, base), 1u << 9) << "the watch did not report the death";
        }

        // peer0's two threads reach a watch waiter on t2's death directly and through one on t3's:
        // the lend visits each dying task once and every priority settles both ways.
        TEST_F(DeathLend, a_waiter_reached_on_two_paths_is_drained_once_and_settles)
        {
            creator(AUTH_TASKS);
            c_ = sched::current();
            ASSERT_EQ(create("peer0", &h_), 0);
            e_ = entry_of(h_);
            ASSERT_NE(e_, nullptr);
            {
                IrqLock lock;
                record_ = task_resolve(h_);
            }
            Thread* const m2 = seat_pool(SLOT_OWNER + 4, 2);
            attach_caps(m2, KICKOS_SEAM_CAP_WIDTH);
            join_task(m2, record_);
            {
                IrqLock lock;
                task_stop(record_, lock);
            }
            g_dying = Dying{record_, e_, c_};
            g_lent = Lent{nullptr, 0u, 0u, 0u, 0u};
            static uint32_t w1 = 0;
            static uint32_t w2 = 0;
            static uint32_t w3 = 0;
            Task* const t2 = task(1);
            Task* const t3 = task(2);
            Thread* const a = seat_pool(SLOT_OWNER, 3);
            Thread* const m4 = seat_pool(SLOT_OWNER + 1, 2);
            Thread* const b = seat_pool(SLOT_OWNER + 2, 3);
            Thread* const m3 = seat_pool(SLOT_OWNER + 3, 2);
            for (Thread* const t : {m4, m3})
            {
                attach_caps(t, KICKOS_SEAM_CAP_WIDTH);
            }
            join_task(m4, t2);
            join_task(m3, t3);
            {
                IrqLock lock;
                park_mutex_waiter(e_, own_mutex(a, &w1));
                park_mutex_waiter(m2, own_mutex(b, &w2));
                park_mutex_waiter(m3, own_mutex(a, &w3));
            }
            park_watch_waiter(a, t2);
            park_watch_waiter(b, t3);
            {
                IrqLock lock;
                for (Thread* const t : {e_, m2, m3, m4, a, b})
                {
                    pi_settle(t, lock);
                }
            }
            uint8_t const m4_before = m4->prio;
            ASSERT_LT(m4_before, PRIO_CREATOR) << "fixture: t2's thread is lent to already";
            g_owner = m4;
            wake_next_park(the_deadline_passes_lent);
            EXPECT_EQ(watch_wait(), -KOS_ETIMEDOUT);
            EXPECT_EQ(g_lent.owner_prio, PRIO_CREATOR) << "the lend did not reach t2 through t3";
            EXPECT_FALSE(kernel().watch_lend_owed) << "a task was left owed a recompute";
            IrqLock lock;
            for (Thread* const t : {e_, m2, m3, m4, a, b})
            {
                EXPECT_EQ(t->prio, thread_effective_prio(t)) << "thread " << t->id;
            }
            EXPECT_EQ(m4->prio, m4_before);
        }

        // The lend through an INSTANCE watch: the creator parked in its notification wait on the
        // watch's bit, peer0 ended with its entry still to die below a spinner.
        class WatchLend : public DeathLend
        {
          protected:
            static constexpr uint32_t BIT = 9;

            void watching()
            {
                dying_with_spinner();
                note_ = note_for(c_, BIT, &base_);
                ASSERT_GE(watch("peer0", note_), 0);
            }

            int64_t wait(uint32_t mask)
            {
                return notify_wait(c_, base_, mask, deadline_in(1000000u));
            }

            // `t`, not current, parked on the notification its capability `base` names, for
            // the bits of `mask`.
            static void park_on(Thread* t, uint32_t base, uint32_t mask)
            {
                IrqLock lock;
                int err = 0;
                Notification* const n = static_cast<Notification*>(
                    cap_resolve_e(t, base, CapType::CAP_NOTIFY, 0, &err));
                ASSERT_NE(n, nullptr);
                testfix::park_on_notification(t, n, mask);
            }

            uint32_t note_ = KCAP_INVALID;
            uint32_t base_ = KCAP_INVALID;
        };

        TEST_F(WatchLend, a_wait_on_an_instance_watch_lends_its_priority_so_the_member_outruns_a_spinner)
        {
            watching();
            wake_next_park(the_member_dies_watched);
            EXPECT_EQ(wait(1u << BIT), notify_wait_bits(1u << BIT)) << "the spinner starved the death";
            EXPECT_EQ(g_lent.ran, e_) << "the switch away from the waiter chose another thread";
            EXPECT_EQ(g_lent.member_prio, PRIO_CREATOR);
            EXPECT_EQ(g_lent.member_recomputed, PRIO_CREATOR)
                << "a recompute of the member's priority drops the lend";
            kos_task_t next = KOS_TASK_NONE;
            EXPECT_EQ(create("peer0", &next), 0);
        }

        // The waiter is there before the watch: arming it lends, with nothing woken.
        TEST_F(WatchLend, an_instance_watch_armed_under_a_waiter_runs_the_member_it_lifts)
        {
            dying_with_spinner();
            note_ = note_for(c_, BIT, &base_);
            Thread* const waiter = seat_pool(SLOT_OWNER + 1, PRIO_CREATOR + 2u);
            attach_caps(waiter, KICKOS_SEAM_CAP_WIDTH);
            join_task(waiter, c_->task);
            park_on(waiter, base_, 1u << BIT);
            c_->state.to<ThreadState::RUNNING>();
            ASSERT_EQ(kernel().current(kickos_kernel_core()), c_) << "fixture: the creator runs";
            ASSERT_GE(watch("peer0", note_), 0);
            EXPECT_EQ(e_->prio, PRIO_CREATOR + 2u);
            EXPECT_EQ(kernel().current(kickos_kernel_core()), e_) << "the lifted member waits for an unrelated pass";
        }

        // What is in the way of a restart is a task its last life created: the wait lends to that
        // task's thread, or a spinner between the two holds the restart off for good.
        TEST_F(WatchLend, a_wait_on_a_restart_lends_to_the_tasks_the_last_life_created)
        {
            creator(AUTH_TASKS | AUTH_IRQ);
            c_ = sched::current();
            e_ = lent_and_ended(c_);
            ASSERT_NE(e_, nullptr);
            record_ = e_->task;
            spin_ = seat_pool(SLOT_SPIN, PRIO_SPIN);
            g_dying = Dying{record_, e_, c_};
            g_lent = Lent{nullptr, 0u, 0u, 0u, 0u};
            g_owner = nullptr;
            note_ = note_for(c_, BIT, &base_);
            ASSERT_GE(watch("peer0", note_), 0);
            wake_next_park(the_member_dies_watched);
            EXPECT_EQ(wait(1u << BIT), notify_wait_bits(1u << BIT)) << "the spinner starved the restart";
            EXPECT_EQ(g_lent.member_prio, PRIO_CREATOR);
            EXPECT_EQ(g_lent.member_recomputed, PRIO_CREATOR);
        }

        // The lend is taken once for the instance and combined with each thread's own: the
        // member holding a mutex a higher thread waits on keeps that donation, its sibling, which
        // holds none, takes the lend. Copying either thread's priority to the other fails one side.
        TEST_F(WatchLend, each_thread_combines_the_one_lend_with_its_own_donations)
        {
            creator(AUTH_TASKS);
            c_ = sched::current();
            ASSERT_EQ(create("peer0", &h_), 0);
            e_ = entry_of(h_);
            ASSERT_NE(e_, nullptr);
            {
                IrqLock lock;
                record_ = task_resolve(h_);
            }
            Thread* const m2 = seat_pool(SLOT_OWNER + 4, PRIO_PEER);
            attach_caps(m2, KICKOS_SEAM_CAP_WIDTH);
            join_task(m2, record_);
            static uint32_t word = 0;
            Thread* const high = seat_pool(SLOT_OWNER, PRIO_CREATOR + 3u);
            {
                IrqLock lock;
                park_mutex_waiter(high, own_mutex(m2, &word));
                pi_settle(m2, lock);
                task_stop(record_, lock);
            }
            ASSERT_EQ(m2->prio, PRIO_CREATOR + 3u) << "fixture: the member holds no donation";
            spin_ = seat_pool(SLOT_SPIN, PRIO_SPIN);
            g_dying = Dying{record_, e_, c_};
            g_lent = Lent{nullptr, 0u, 0u, 0u, 0u};
            g_owner = m2;
            note_ = note_for(c_, BIT, &base_);
            ASSERT_GE(watch("peer0", note_), 0);
            wake_next_park(the_deadline_passes_lent);
            EXPECT_EQ(wait(1u << BIT), -KOS_ETIMEDOUT);
            EXPECT_EQ(g_lent.member_prio, PRIO_CREATOR) << "the sibling holding nothing";
            EXPECT_EQ(g_lent.member_recomputed, PRIO_CREATOR) << "the funnel's own answer";
            EXPECT_EQ(g_lent.owner_prio, PRIO_CREATOR + 3u) << "the member lost its own donation";
            EXPECT_EQ(e_->prio, PRIO_PEER) << "the lend outlived the wait";
            EXPECT_EQ(m2->prio, PRIO_CREATOR + 3u) << "the donation went with the lend";
            IrqLock lock;
            thread_abort_park(high, -KOS_ETIMEDOUT, lock);
        }

        TEST_F(WatchLend, the_lend_ends_when_the_wait_leaves)
        {
            watching();
            wake_next_park(the_deadline_passes_lent);
            EXPECT_EQ(wait(1u << BIT), -KOS_ETIMEDOUT);
            EXPECT_EQ(g_lent.member_prio, PRIO_CREATOR) << "fixture: nothing was lent";
            EXPECT_EQ(e_->prio, PRIO_PEER) << "the member keeps the priority of a wait gone";
        }

        TEST_F(WatchLend, the_lend_ends_when_the_watch_is_closed)
        {
            watching();
            uint32_t w = KCAP_INVALID;
            {
                IrqLock lock;
                for (uint32_t i = KICKOS_CAP_FIRST_DYNAMIC; i < c_->task->caps.width; i++)
                {
                    if (cap_slot(c_->task->caps.chunks, i)->type == static_cast<uint8_t>(CapType::CAP_WATCH))
                    {
                        w = (static_cast<uint32_t>(cap_slot(c_->task->caps.chunks, i)->gen) << KCAP_INDEX_BITS) | i;
                    }
                }
            }
            ASSERT_NE(w, KCAP_INVALID);
            g_watch_cap = w;
            wake_next_park(the_watch_closes_lent);
            EXPECT_EQ(wait(1u << BIT), -KOS_ETIMEDOUT);
            EXPECT_EQ(g_lent.member_prio, PRIO_CREATOR) << "fixture: nothing was lent";
            EXPECT_EQ(g_closed_prio, PRIO_PEER) << "the member keeps the lend of a closed watch";
        }

        TEST_F(WatchLend, a_wait_whose_mask_excludes_the_watch_s_bit_lends_nothing)
        {
            watching();
            wake_next_park(the_deadline_passes_lent);
            EXPECT_EQ(wait(1u << (BIT + 1u)), -KOS_ETIMEDOUT);
            EXPECT_EQ(g_lent.member_prio, PRIO_PEER) << "a bit the wait does not accept lent";
            EXPECT_EQ(g_lent.ran, spin_);
        }

        TEST_F(WatchLend, the_lend_falls_with_the_waiter_s_priority)
        {
            watching();
            static uint32_t word = 0;
            Thread* const high = seat_pool(SLOT_OWNER, PRIO_CREATOR + 3u);
            {
                IrqLock lock;
                park_mutex_waiter(high, own_mutex(c_, &word));
                pi_settle(c_, lock);
            }
            ASSERT_EQ(c_->prio, PRIO_CREATOR + 3u) << "fixture: the waiter is not raised";
            g_mutex_waiter = high;
            wake_next_park(the_waiter_falls_lent);
            EXPECT_EQ(wait(1u << BIT), -KOS_ETIMEDOUT);
            EXPECT_EQ(g_lent.member_prio, PRIO_CREATOR + 3u) << "fixture: the raised waiter lent less";
            EXPECT_EQ(g_closed_prio, PRIO_CREATOR) << "the member kept the waiter's former priority";
        }

        // Every wake of the waiter ends what it lends before it runs: left lent, the member would
        // hold the woken waiter off at the waiter's own priority.
        TEST_F(WatchLend, a_raise_from_another_source_ends_the_lend_before_the_waiter_runs)
        {
            watching();
            g_woken_prio = 0;
            wake_next_park(another_source_raises_lent);
            EXPECT_EQ(wait((1u << BIT) | (1u << OTHER_BIT)), notify_wait_bits(1u << OTHER_BIT));
            EXPECT_EQ(g_lent.member_prio, PRIO_CREATOR) << "fixture: nothing was lent";
            EXPECT_EQ(g_woken_prio, PRIO_PEER) << "the member kept the lend of a woken waiter";
        }

        TEST_F(WatchLend, the_deadline_ends_the_lend_before_the_waiter_runs)
        {
            watching();
            g_woken_prio = 0;
            wake_next_park(the_deadline_passes_read);
            EXPECT_EQ(wait(1u << BIT), -KOS_ETIMEDOUT);
            EXPECT_EQ(g_lent.member_prio, PRIO_CREATOR) << "fixture: nothing was lent";
            EXPECT_EQ(g_woken_prio, PRIO_PEER) << "the member kept the lend past the deadline";
        }

        // Slain parked, the waiter never leaves its wait nor runs past its death point.
        TEST_F(WatchLend, a_slay_of_the_parked_waiter_ends_the_lend_at_once)
        {
            watching();
            g_woken_prio = 0;
            wake_next_park(the_waiter_is_slain_read);
            EXPECT_EQ(wait(1u << BIT), -KOS_ECANCELED);
            EXPECT_EQ(g_lent.member_prio, PRIO_CREATOR) << "fixture: nothing was lent";
            EXPECT_EQ(g_woken_prio, PRIO_PEER) << "the member kept the lend of a slain waiter";
        }

        TEST_F(WatchLend, the_lend_rises_with_the_waiter_s_priority)
        {
            watching();
            static uint32_t word = 0;
            Thread* const high = seat_pool(SLOT_OWNER, PRIO_CREATOR + 3u);
            {
                IrqLock lock;
                park_mutex_waiter(high, own_mutex(c_, &word));
            }
            ASSERT_EQ(c_->prio, PRIO_CREATOR) << "fixture: the waiter is raised before it parks";
            g_mutex_waiter = high;
            wake_next_park(the_waiter_rises_lent);
            EXPECT_EQ(wait(1u << BIT), -KOS_ETIMEDOUT);
            EXPECT_EQ(g_lent.member_prio, PRIO_CREATOR) << "fixture: nothing was lent";
            EXPECT_EQ(g_closed_prio, PRIO_CREATOR + 3u) << "the member missed the waiter's raise";
        }

        TEST_F(WatchLend, a_task_watch_on_a_live_task_lends_nothing)
        {
            dying_with_spinner(false);
            uint32_t const note = note_for(c_, BIT, &base_);
            ASSERT_EQ(watch_call(c_, watch_spec(KOS_WATCH_TASK, KOS_TASK_DEAD), h_, note, 0), 0);
            wake_next_park(the_deadline_passes_lent);
            EXPECT_EQ(wait(1u << BIT), -KOS_ETIMEDOUT);
            EXPECT_EQ(g_lent.member_prio, PRIO_PEER) << "a live task was lent to";
        }

        // The init's wait: every bit, a TASK watch on each task, one of them ended. Only that one
        // is lent to.
        TEST_F(WatchLend, a_wait_on_every_bit_lends_only_to_the_ended_task)
        {
            dying_with_spinner(true, AUTH_TASKS | AUTH_IRQ);
            kos_task_t live = KOS_TASK_NONE;
            ASSERT_EQ(create("peer1", &live), 0);
            Thread* const other = entry_of(live);
            ASSERT_NE(other, nullptr);
            uint32_t const ended = note_for(c_, 1u, &base_);
            uint32_t live_note = KCAP_INVALID;
            ASSERT_EQ(notify_badge(c_, base_, 2u, &live_note), 0);
            uint32_t const spec = watch_spec(KOS_WATCH_TASK, KOS_TASK_DEAD | KOS_TASK_ENDED);
            ASSERT_EQ(watch_call(c_, spec, h_, ended, 0), 0);
            ASSERT_EQ(watch_call(c_, spec, live, live_note, 0), 0);
            ASSERT_EQ(wait(0xFFFFFFFFu), notify_wait_bits(1u << 1)) << "fixture: the end reported";
            g_owner = other;
            wake_next_park(the_deadline_passes_lent);
            EXPECT_EQ(wait(0xFFFFFFFFu), -KOS_ETIMEDOUT);
            EXPECT_EQ(g_lent.member_prio, PRIO_CREATOR) << "the ended task was not lent to";
            EXPECT_EQ(g_lent.owner_prio, PRIO_PEER) << "the live task was lent to";
        }

        // Three threads wait on the notification the watch raises in: the highest does not accept
        // its bit, the next two do.
        TEST_F(WatchLend, the_lend_is_the_highest_waiter_that_accepts_the_watchs_bit)
        {
            creator(AUTH_TASKS);
            c_ = sched::current();
            Thread* const deaf = co_creator(4, AUTH_TASKS);
            Thread* const high = co_creator(5, AUTH_TASKS);
            Thread* const low = co_creator(6, AUTH_TASKS);
            uint32_t base = KCAP_INVALID;
            uint32_t const note = note_for(high, 1u, &base);
            ASSERT_EQ(create("peer0", &h_), 0);
            e_ = entry_of(h_);
            ASSERT_NE(e_, nullptr);
            ASSERT_GE(watch(high, "peer0", note), 0);
            Notification* const n = kernel().notifies.resolve(cap_lookup(high, base)->obj);
            testfix::park_on_notification(high, n, 1u << 1);
            testfix::park_on_notification(low, n, 1u << 1);
            testfix::park_on_notification(deaf, n, 1u << 2);
            low->base_prio = PRIO_SPIN;
            low->prio = PRIO_SPIN;
            deaf->base_prio = PRIO_CREATOR + 1u;
            deaf->prio = PRIO_CREATOR + 1u;
            ASSERT_EQ(e_->prio, PRIO_PEER);
            IrqLock lock;
            record_ = task_resolve(h_);
            task_stop(record_, lock);
            EXPECT_EQ(thread_effective_prio(e_), PRIO_CREATOR);
            thread_abort_park(high, -KOS_ETIMEDOUT, lock);
            EXPECT_EQ(e_->prio, PRIO_SPIN) << "the lend outlived the waiter that left";
            // Back behind the lower one.
            testfix::park_on_notification(high, n, 1u << 1);
            EXPECT_EQ(thread_effective_prio(e_), PRIO_CREATOR);
            thread_abort_park(high, -KOS_ETIMEDOUT, lock);
            thread_abort_park(low, -KOS_ETIMEDOUT, lock);
            EXPECT_EQ(e_->prio, PRIO_PEER) << "a waiter that does not accept the bit lent";
            thread_abort_park(deaf, -KOS_ETIMEDOUT, lock);
        }

        // peer0's list holds a fresh arm of a lower waiter, then an older one of the higher, then
        // a watch raised by its previous instance: the lend is the older arm's waiter.
        TEST_F(WatchLend, the_lend_is_the_highest_waiter_over_every_armed_watch_of_the_declaration)
        {
            creator(AUTH_TASKS);
            c_ = sched::current();
            Thread* const high = co_creator(4, AUTH_TASKS);
            Thread* const low = co_creator(5, AUTH_TASKS);
            Thread* const raised = co_creator(6, AUTH_TASKS);
            uint32_t base_high = KCAP_INVALID;
            uint32_t base_low = KCAP_INVALID;
            uint32_t base_raised = KCAP_INVALID;
            uint32_t const note_high = note_for(high, 1u, &base_high);
            uint32_t const note_low = note_for(low, 2u, &base_low);
            uint32_t const note_raised = note_for(raised, 3u, &base_raised);
            kos_task_t first = KOS_TASK_NONE;
            ASSERT_EQ(create("peer0", &first), 0);
            ASSERT_GE(watch(raised, "peer0", note_raised), 0);
            end(first);
            ASSERT_EQ(pending(raised, base_raised), 1u << 3) << "fixture: the first watch raised";
            ASSERT_EQ(create("peer0", &h_), 0);
            e_ = entry_of(h_);
            ASSERT_NE(e_, nullptr);
            ASSERT_GE(watch(high, "peer0", note_high), 0);
            ASSERT_GE(watch(low, "peer0", note_low), 0);
            park_on(high, base_high, 1u << 1);
            park_on(low, base_low, 1u << 2);
            low->base_prio = PRIO_SPIN;
            low->prio = PRIO_SPIN;
            ASSERT_EQ(e_->prio, PRIO_PEER);
            {
                IrqLock lock;
                record_ = task_resolve(h_);
                task_stop(record_, lock);
                EXPECT_EQ(thread_effective_prio(e_), PRIO_CREATOR)
                    << "the lend missed the older armed watch's waiter";
                thread_abort_park(high, -KOS_ETIMEDOUT, lock);
                thread_abort_park(low, -KOS_ETIMEDOUT, lock);
            }
            end(h_);
            EXPECT_EQ(pending(high, base_high), 1u << 1) << "the older armed watch did not raise";
            EXPECT_EQ(pending(low, base_low), 1u << 2) << "the fresh arm did not raise";
        }

    }
}
