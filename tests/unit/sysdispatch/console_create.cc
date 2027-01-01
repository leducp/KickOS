// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The console handed over and its driver created, over the REAL kernel/init/console.cc: what the
// console is once the hand-over is undone, by a thread of its task, by a refused create or by each
// way the creator can end before the driver starts. The device is polled and its bytes are recorded.

#include <kickos/console_tx.h>
#include <kickos/irq.h>
#include <kickos/task.h>

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>

#include <string>
#include <tuple>

#include "stub_seam.h"
#include "sys_fixture.h"

#if not KICKOS_HAVE_ASPACE
#error "this gate's posture maps a create in passes"
#endif

namespace
{
    std::string g_wire;
    void (*g_on_write)() = nullptr;
}

extern "C"
{
    alignas(4096) unsigned char g_sys_image[SYS_IMAGE_BYTES];

    bool arch_console_write_sync(char const* buf, size_t n)
    {
        void (*const hook)() = g_on_write;
        g_on_write = nullptr;
        if (hook != nullptr)
        {
            hook();
        }
        g_wire.append(buf, n);
        return true;
    }

    void arch_console_reclaim(void) {}

    void arch_console_reclaim_window(uintptr_t* base, size_t* size)
    {
        *base = kickos::testfix::STUB_DEVICE_BASE;
        *size = 0x100u;
    }

    struct console_tx_backend const* arch_console_tx_backend(int*)
    {
        return nullptr;
    }

    void kickos_rtt_write(char const*, size_t) {}

    size_t kstrlen(char const* s)
    {
        return strlen(s);
    }

    void kfault_terminate(void)
    {
        printf("SEAM: kfault_terminate\n");
        exit(42);
    }

    void kickos_panic_stack_enter(char const* msg, char const* file, unsigned line, uintptr_t)
    {
        kickos_panic_report(msg, file, line);
    }
}

namespace kickos
{
    void cap_console_deliver(Held) {}

    namespace testfix
    {
        namespace
        {
            constexpr uint32_t LONG_PAGES = 2u * ASPACE_MAP_PASS_PAGES + 3u;

            struct ConsoleDecl
            {
                kos_task_decl decl[1];
                char names[4];
            };

            // A console driver served through its creator's first capability.
            ConsoleDecl const CONSOLE = {
                {
                    {static_cast<uint32_t>(offsetof(ConsoleDecl, names)), 0u, 0u, 0u, 1024u, 0u,
                     KOS_DECL_ON_REQUEST | KOS_DECL_CONSOLE, MAIN_PRIO, MAIN_PRIO, 1u,
                     KICKOS_SEAM_DECL_BUDGETS},
                },
                "con",
            };

            Thread* g_creator = nullptr;
            uint32_t g_decl = 0;
            uint32_t g_ep = KCAP_INVALID;
            uintptr_t g_args = 0;
            uintptr_t g_params = 0;
            uintptr_t g_out = 0;

            // Two console drivers, so that one can die while the other is created.
            struct ConsolePair
            {
                kos_task_decl decl[2];
                char names[8];
            };

            ConsolePair make_pair()
            {
                ConsolePair p = {};
                memcpy(p.names, "one\0two", sizeof(p.names));
                for (uint32_t i = 0; i < 2u; i++)
                {
                    p.decl[i] = CONSOLE.decl[0];
                    p.decl[i].name = static_cast<uint32_t>(offsetof(ConsolePair, names) + i * 4u);
                }
                return p;
            }

            Thread* g_first = nullptr;

            // Whether the running thread is the creator with the driver's task built, no thread in it.
            bool building()
            {
                return running() == g_creator
                       and presync_record()->building == task_decl_record(g_decl);
            }

            // The creator killed at its first window past the build of the driver's task.
            void kill_mid_handover(uint32_t)
            {
                if (building())
                {
                    IrqLock lock;
                    (void)thread_cancel_escalate(g_creator, CANCEL_ASK);
                }
            }

            // The entry thread of the driver's task, or null.
            Thread* driver_entry()
            {
                for (Thread& th : kernel().threads.all())
                {
                    if (th.task == task_decl_record(g_decl) and th.task_role == TASK_ROLE_ENTRY)
                    {
                        return &th;
                    }
                }
                return nullptr;
            }

            uint64_t publish_as_current(uint32_t ep)
            {
                return syscall_dispatch(KOS_SYS_CONSOLE_PUBLISH, ep, 0, 0, 0, 0);
            }

            uint64_t create_as_current()
            {
                return syscall_dispatch(KOS_SYS_TASK_CREATE, g_decl, g_params, g_out, g_args, NO_ARGS);
            }

            bool g_switched = false;
            bool g_started = false;
            bool g_served = false;

            void slain_while_switched_out()
            {
                g_switched = true;
                Thread const* const entry = driver_entry();
                g_started = entry != nullptr and entry->state != ThreadState::INACTIVE;
                Endpoint const* const ep = cap_console_endpoint();
                g_served = ep != nullptr and ep->console == EP_CONSOLE_SERVED;
                running() = g_creator;
                (void)thread_cancel_escalate(g_creator, CANCEL_SLAY);
                kickos_thread_slay_exit(nullptr);
            }

            class SysConsoleCreate : public SysFixture
            {
              protected:
                // other_ outlives the creator, whose space it keeps; the system outlives both.
                void seat_others() override
                {
                    other_ = member(2, 1, task_);
                    stranger_ = member(3, 1, testfix::task(1));
                    waiter_ = member(0, MAIN_PRIO + 1, stranger_->task);
                    detach_ready(waiter_);
                    seat_blocked(waiter_);
                }

                void SetUp() override
                {
                    SysFixture::SetUp();
                    declare(CONSOLE.decl, 1);
                    testfix::seat_authority(main_, AUTH_MEMORY | AUTH_TASKS | AUTH_CONSOLE);
                    IrqLock lock;
                    int const obj =
                        kernel().endpoints.handle_for(kernel().endpoints.index_of(endpoint()));
                    ASSERT_EQ(cap_install(main_, obj, CapType::CAP_ENDPOINT, CAP_RIGHTS_ALL, &ep_), 0);
                    ASSERT_TRUE(obj_ref_inc(CapType::CAP_ENDPOINT, obj, CAP_RIGHTS_ALL));
                }

                // A create of con over a block of `pages`, and the endpoint it is handed over on.
                void stage(uint32_t pages)
                {
                    uintptr_t const blk = reserve_only(pages * G);
                    ASSERT_NE(blk, 0u);
                    kos_task_params* const p = task_params(MAIN_PARAMS, blk, pages * G, 0);
                    *host<kos_cap_grant>(uva(MAIN_PARAMS, CAPS_AT)) = {
                        ep_, KOS_CAP_WAIT | KOS_CAP_SIGNAL | KOS_CAP_TRANSFER};
                    p->caps = reinterpret_cast<kos_cap_grant const*>(uva(MAIN_PARAMS, CAPS_AT));
                    p->cap_count = 1;
                    g_creator = main_;
                    g_ep = ep_;
                    g_decl = free_decl();
                    g_args = uva(MAIN_OUT, NO_ARGS_AT);
                    g_params = uva(MAIN_PARAMS, TASK_PARAMS_AT);
                    g_out = uva(MAIN_OUT);
                    g_wire.clear();
                    ASSERT_NE(console_owner_is_kernel(), 0);
                }

                // The console and the standard output are what they were before the hand-over.
                static void expect_the_kernel_s()
                {
                    EXPECT_EQ(console_handover_refused(), 0) << "the console is still being handed over";
                    EXPECT_NE(console_owner_is_kernel(), 0) << "a user write is refused";
                    EXPECT_EQ(cap_console_endpoint(), nullptr) << "standard output has no driver to reach";
                    kputs("after\n");
                    EXPECT_EQ(g_wire, "after\n") << "the kernel's line went nowhere";
                }

                // The end of the thread that handed the console over leaves it handed over; the end
                // of its task's last thread, other_, undoes it.
                void expect_the_task_s_until_its_end()
                {
                    EXPECT_NE(console_handover_refused(), 0) << "the end of one thread undid it";
                    EXPECT_EQ(console_owner_is_kernel(), 0);
                    running() = other_;
                    run_exit(0);
                    running() = stranger_;
                    expect_the_kernel_s();
                }

                // Runs `t` to its exit, main current again after.
                void end(Thread* t)
                {
                    running() = t;
                    run_exit(0);
                    running() = main_;
                }

                // A create of `pages` whose creator a sibling slays at the first switch it takes,
                // which is into waiter_, waiting on the console: it started the driver by then, or
                // nothing ever does.
                void expect_started_by_the_first_switch(uint32_t pages)
                {
                    stage(pages);
                    ASSERT_EQ(err(publish_as_current(ep_)), 0);
                    waiter_->wait_kind = WAIT_CONSOLE;
                    g_started = false;
                    g_served = false;
                    g_switched = false;
                    run_noreturn([]() {
                        run_at_next_switch(slain_while_switched_out);
                        printf("the create answered %d\n", err(create_as_current()));
                    });
                    ASSERT_TRUE(g_switched) << "fixture: the create never switched";
                    EXPECT_NE(waiter_->state, ThreadState::BLOCKED) << "fixture: the switch was not the waiter's";
                    EXPECT_TRUE(g_started) << "the entry thread was not ready at the creator's first switch";
                    EXPECT_TRUE(g_served) << "standard output had nobody to serve it";
                    // other_ keeps the owner alive: the driver goes on.
                    ASSERT_NE(driver_entry(), nullptr);
                    EXPECT_EQ(driver_entry()->cancel_kind, CANCEL_NONE);
                    EXPECT_FALSE(task_ended(task_decl_record(g_decl)));
                }

                uint32_t ep_ = KCAP_INVALID;
                Thread* other_ = nullptr;
                Thread* stranger_ = nullptr;
                Thread* waiter_ = nullptr; // above main, parked
            };

            Thread* g_sibling = nullptr;
            int32_t g_created = 0;
            int32_t g_undone = 0;
            int32_t g_published = 0;
            int32_t g_slain = 0;
            jmp_buf g_creator_slain;

            // At the first window past the locked pass, which has built the task.
            bool at_a_pass()
            {
                return g_sibling != nullptr and building();
            }

            void set_prio(Thread* t, uint8_t prio)
            {
                IrqLock lock;
                sched::set_prio(t, prio, lock);
            }

            void sibling_meddles()
            {
                Thread* const sibling = g_sibling;
                g_sibling = nullptr;
                running() = sibling;
                // Or the pass a create ends with goes back to the creator inside this one.
                uint8_t const was = sibling->prio;
                set_prio(sibling, MAIN_PRIO + 1);
                g_undone = err(publish_as_current(KOS_CAP_NONE));
                g_created = err(create_as_current());
                g_published = err(publish_as_current(g_ep));
                set_prio(sibling, was);
                running() = g_creator;
            }

            void meddle_mid_create(uint32_t)
            {
                if (at_a_pass())
                {
                    sibling_meddles();
                }
            }

            kos_cap_t g_other_ep = KCAP_INVALID;

            // As a sibling that rewrites the grants the create has read once.
            void name_another_endpoint_mid_create(uint32_t)
            {
                if (at_a_pass())
                {
                    g_sibling = nullptr;
                    host<kos_cap_grant>(g_user_base + MAIN_PARAMS * G + CAPS_AT)->source_cap = g_other_ep;
                }
            }

            // What a create's first round loses, which the kernel then makes again by itself: the
            // sync of its uncached block or window, or the frames for the copy of its image.
            enum class Lost
            {
                BLOCK,
                WINDOW,
                COPY
            };

            constexpr uint32_t LOST_PAGES = 2;
            uintptr_t g_lost = 0;
            int32_t g_granted = 0;
            bool g_edited = false;
            void (*g_in_gap)() = nullptr;
            uint32_t g_gaps = 0;
            uint32_t g_gap_at = 0;
            bool g_task_s = true;

            // Whether the hand-over is the creator's alone: between a refusal and the next round.
            bool between_rounds()
            {
                return running() == g_creator and console_handover_refused() != 0
                       and not console_handed_over_by(g_creator->task)
                       and not console_handed_over_by(presync_record()->building);
            }

            // A sibling's grant at the create's first window, then g_in_gap at window g_gap_at of
            // those between two rounds.
            void lose_a_round_hook(uint32_t)
            {
                if (running() != g_creator)
                {
                    return;
                }
                if (not g_edited and g_lost != 0)
                {
                    running() = g_sibling;
                    g_granted = err(syscall_dispatch(KOS_SYS_MEM_SELF_GRANT, g_lost, LOST_PAGES * G,
                                                     KOS_MEM_NOCACHE, 0, 0));
                    running() = g_creator;
                }
                g_edited = true;
                if (not console_handed_over_by(g_creator->task))
                {
                    g_task_s = false;
                }
                if (between_rounds())
                {
                    g_gaps++;
                    if (g_gaps == g_gap_at)
                    {
                        g_in_gap();
                    }
                }
            }

            void slay_the_running_creator()
            {
                g_slain = 1;
                (void)thread_cancel_escalate(g_creator, CANCEL_SLAY);
                kickos_thread_slay_exit(nullptr);
            }

            void drop_the_grant()
            {
                host<kos_cap_grant>(g_user_base + MAIN_PARAMS * G + CAPS_AT)->source_cap = KCAP_INVALID;
            }

            class SysConsoleRound : public SysConsoleCreate
            {
              protected:
                void SetUp() override
                {
                    SysConsoleCreate::SetUp();
                    testfix::seat_authority(other_, AUTH_MEMORY | AUTH_TASKS | AUTH_CONSOLE);
                }

                // A create whose first round `lost` refuses, and `in_gap` at the `at`th window before
                // its second.
                void stage_lost(Lost lost, void (*in_gap)(), uint32_t at)
                {
                    stage(LOST_PAGES);
                    kos_task_params* const p = host<kos_task_params>(g_params);
                    g_lost = reinterpret_cast<uintptr_t>(p->block);
                    if (lost == Lost::BLOCK)
                    {
                        p->flags = KOS_MEM_NOCACHE;
                    }
                    if (lost == Lost::WINDOW)
                    {
                        g_lost = reserve_only(LOST_PAGES * G);
                        ASSERT_NE(g_lost, 0u);
                        *host<kos_window>(uva(MAIN_PARAMS, WINDOWS_AT)) = {
                            reinterpret_cast<void*>(g_lost), static_cast<uint32_t>(LOST_PAGES * G), 0u,
                            KOS_WINDOW_MEMORY, KOS_WINDOW_UNCACHED};
                        p->windows = reinterpret_cast<kos_window const*>(uva(MAIN_PARAMS, WINDOWS_AT));
                        p->window_count = 1;
                    }
                    ASSERT_EQ(err(publish_as_current(ep_)), 0);
                    g_edited = false;
                    g_granted = 0;
                    if (lost == Lost::COPY)
                    {
                        g_lost = 0;
                        host_pool_fail_in(1);
                    }
                    g_sibling = other_;
                    g_in_gap = in_gap;
                    g_gaps = 0;
                    g_gap_at = at;
                    g_slain = 0;
                    g_task_s = true;
                    on_window(lose_a_round_hook);
                }

                int32_t create_staged_round()
                {
                    int32_t const rc = err(create_as_current());
                    on_window(nullptr);
                    EXPECT_EQ(g_granted, 0) << "fixture: the sibling's grant was refused";
                    return rc;
                }
            };

            class SysConsoleLost : public SysConsoleRound,
                                   public ::testing::WithParamInterface<Lost>
            {
            };

            class SysConsoleLostKilled : public SysConsoleRound,
                                         public ::testing::WithParamInterface<std::tuple<Lost, uint32_t>>
            {
            };

            // As a sibling that gives the page back.
            void lose_the_out_word_mid_create(uint32_t)
            {
                if (at_a_pass())
                {
                    g_sibling = nullptr;
                    refuse_acquire(g_out, 1);
                }
            }

            // The first driver ends, and the second's create is refused.
            void lose_both_mid_create(uint32_t at)
            {
                if (at_a_pass())
                {
                    running() = g_first;
                    run_exit(0);
                    running() = g_creator;
                    lose_the_out_word_mid_create(at);
                }
            }

            void slay_the_task_mid_create(uint32_t)
            {
                if (at_a_pass())
                {
                    running() = g_sibling;
                    g_sibling = nullptr;
                    g_slain = err(syscall_dispatch(KOS_SYS_TASK_KILL,
                                                   task_handle(task_decl_record(g_decl)), 0, 0, 0, 0));
                    running() = g_creator;
                }
            }

            // The entry thread of the creator's task leaves, which ends that task, the creator with it.
            void end_the_owner_mid_create(uint32_t)
            {
                if (at_a_pass())
                {
                    running() = g_sibling;
                    g_sibling = nullptr;
                    run_exit(0);
                    longjmp(g_creator_slain, 1);
                }
            }

            void sibling_meddles_then_slay(Thread*)
            {
                running() = g_sibling;
                g_created = err(create_as_current());
                g_undone = err(publish_as_current(KOS_CAP_NONE));
                running() = g_creator;
                (void)thread_cancel_escalate(g_creator, CANCEL_SLAY);
                kickos_thread_slay_exit(nullptr);
            }

            void publish_past_a_writer()
            {
                running() = g_creator;
                wake_next_park(sibling_meddles_then_slay);
                printf("the publish answered %d\n", err(publish_as_current(g_ep)));
            }
        }

        TEST_F(SysConsoleCreate, an_undone_hand_over_leaves_the_console_as_it_was)
        {
            stage(1);
            ASSERT_EQ(err(publish_as_current(ep_)), 0);
            EXPECT_EQ(console_owner_is_kernel(), 0);
            EXPECT_NE(cap_console_endpoint(), nullptr);
            kputs("dropped\n");
            EXPECT_EQ(g_wire, "") << "a kernel line went out on a device handed over";
            EXPECT_EQ(err(publish_as_current(KOS_CAP_NONE)), 0);
            expect_the_kernel_s();
            EXPECT_EQ(err(publish_as_current(ep_)), 0) << "it is handed over again";
        }

        // Left with the hand-over, it would wait on its own standard output.
        TEST_F(SysConsoleCreate, a_publisher_that_dropped_the_authority_still_undoes_its_own)
        {
            stage(1);
            ASSERT_EQ(err(publish_as_current(ep_)), 0);
            testfix::seat_authority(main_, AUTH_MEMORY | AUTH_TASKS);
            EXPECT_EQ(err(publish_as_current(KOS_CAP_NONE)), 0);
            expect_the_kernel_s();
            EXPECT_EQ(err(publish_as_current(ep_)), -KOS_EPERM);
        }

        TEST_F(SysConsoleCreate, a_create_past_the_hand_over_gives_the_driver_the_console)
        {
            stage(1);
            ASSERT_EQ(err(publish_as_current(ep_)), 0);
            ASSERT_EQ(err(create_as_current()), 0);
            EXPECT_EQ(console_handover_refused(), 0) << "still handing over";
            EXPECT_EQ(console_owner_is_kernel(), 0);
            Endpoint const* const ep = cap_console_endpoint();
            ASSERT_NE(ep, nullptr);
            EXPECT_EQ(ep->console, EP_CONSOLE_SERVED);
            EXPECT_EQ(err(publish_as_current(KOS_CAP_NONE)), -KOS_EPERM) << "taken from a live driver";
        }

        // The driver would receive where nobody writes, with every writer parked on the other.
        TEST_F(SysConsoleCreate, a_driver_ready_on_another_endpoint_is_refused_before_anything_is_made)
        {
            stage(1);
            uint32_t other = KCAP_INVALID;
            {
                IrqLock lock;
                int const obj = kernel().endpoints.handle_for(kernel().endpoints.index_of(endpoint()));
                ASSERT_EQ(cap_install(main_, obj, CapType::CAP_ENDPOINT, CAP_RIGHTS_ALL, &other), 0);
                ASSERT_TRUE(obj_ref_inc(CapType::CAP_ENDPOINT, obj, CAP_RIGHTS_ALL));
            }
            ASSERT_EQ(err(publish_as_current(ep_)), 0);
            host<kos_cap_grant>(uva(MAIN_PARAMS, CAPS_AT))->source_cap = other;
            EXPECT_EQ(err(create_as_current()), -KOS_EINVAL);
            EXPECT_EQ(task_decl_state(g_decl), 0) << "a task was built";
            expect_the_kernel_s();
            host<kos_cap_grant>(uva(MAIN_PARAMS, CAPS_AT))->source_cap = ep_;
            EXPECT_EQ(err(create_as_current()), -KOS_EBUSY) << "the hand-over outlived the refusal";
            EXPECT_EQ(err(publish_as_current(ep_)), 0);
            EXPECT_EQ(err(create_as_current()), 0);
        }

        TEST_F(SysConsoleCreate, a_create_refused_for_its_out_word_undoes_the_hand_over)
        {
            for (uintptr_t const out : {uintptr_t{0}, uva(USER_PAGES)})
            {
                stage(1);
                ASSERT_EQ(err(publish_as_current(ep_)), 0);
                g_out = out;
                EXPECT_LT(err(create_as_current()), 0);
                EXPECT_EQ(task_decl_state(g_decl), 0) << "a task was built";
                expect_the_kernel_s();
            }
        }

        // The task was built by then, and has not run.
        TEST_F(SysConsoleCreate, a_create_refused_at_its_last_step_undoes_the_hand_over)
        {
            stage(LONG_PAGES);
            ASSERT_EQ(err(publish_as_current(ep_)), 0);
            g_sibling = other_;
            on_window(lose_the_out_word_mid_create);
            int32_t const rc = err(create_as_current());
            on_window(nullptr);
            EXPECT_EQ(g_sibling, nullptr) << "fixture: the create opened no window";
            EXPECT_EQ(rc, -KOS_EFAULT);
            expect_the_kernel_s();
            EXPECT_EQ(driver_entry(), nullptr);
            EXPECT_EQ(task_decl_state(g_decl), 0);
            EXPECT_EQ(err(publish_as_current(ep_)), 0);
            EXPECT_EQ(err(create_as_current()), 0) << "it cannot be made again at once";
        }

        // The kernel takes the device back from a driver that died only once no task holds it.
        TEST_F(SysConsoleCreate, a_refused_second_driver_holding_the_device_leaves_it_to_the_kernel)
        {
            static ConsolePair const pair = make_pair();
            declare(pair.decl, 2);
            stage(LONG_PAGES);
            ASSERT_EQ(err(publish_as_current(ep_)), 0);
            ASSERT_EQ(err(create_as_current()), 0);
            g_first = driver_entry();
            ASSERT_NE(g_first, nullptr);

            g_decl = free_decl();
            kos_task_params* const p = host<kos_task_params>(g_params);
            *host<kos_window>(uva(MAIN_PARAMS, WINDOWS_AT)) = {
                reinterpret_cast<void*>(STUB_DEVICE_BASE), static_cast<uint32_t>(STUB_DEVICE_SIZE), 0u,
                KOS_WINDOW_DEVICE, 0u};
            p->windows = reinterpret_cast<kos_window const*>(uva(MAIN_PARAMS, WINDOWS_AT));
            p->window_count = 1;
            ASSERT_EQ(err(publish_as_current(ep_)), 0);
            g_sibling = other_;
            on_window(lose_both_mid_create);
            int32_t const rc = err(create_as_current());
            on_window(nullptr);
            EXPECT_EQ(g_sibling, nullptr) << "fixture: the create opened no window";
            EXPECT_EQ(rc, -KOS_EFAULT);
            EXPECT_TRUE(dev_window_free(STUB_DEVICE_BASE, STUB_DEVICE_SIZE));
            EXPECT_EQ(console_handover_refused(), 0);
            g_wire.clear();
            kputs("after\n");
            EXPECT_EQ(g_wire, "after\n") << "the device went back to nobody";
        }

        TEST_F(SysConsoleCreate, an_endpoint_swapped_between_two_passes_is_refused)
        {
            stage(LONG_PAGES);
            Endpoint* other = nullptr;
            {
                IrqLock lock;
                int const obj = endpoint_slot_claim(main_->task, &other);
                ASSERT_GE(obj, 0);
                ASSERT_EQ(cap_install(main_, obj, CapType::CAP_ENDPOINT, CAP_RIGHTS_ALL, &g_other_ep), 0);
            }
            ASSERT_EQ(err(publish_as_current(ep_)), 0);
            g_sibling = other_;
            on_window(name_another_endpoint_mid_create);
            int32_t const rc = err(create_as_current());
            on_window(nullptr);
            EXPECT_EQ(g_sibling, nullptr) << "fixture: the create opened no window";
            EXPECT_EQ(rc, -KOS_EINVAL) << "a driver serves an endpoint nobody writes to";
            EXPECT_EQ(task_decl_state(g_decl), 0);
            expect_the_kernel_s();
        }

        TEST_P(SysConsoleLost, a_create_the_kernel_makes_again_still_has_its_hand_over)
        {
            stage_lost(GetParam(), nullptr, 0);
            EXPECT_EQ(create_staged_round(), 0) << "its caller is told of a refusal of no fault of its own";
            EXPECT_NE(g_gaps, 0u) << "fixture: the create was made in one round";
            ASSERT_NE(cap_console_endpoint(), nullptr);
            EXPECT_EQ(cap_console_endpoint()->console, EP_CONSOLE_SERVED);
        }

        TEST_P(SysConsoleLost, a_sibling_cannot_touch_the_hand_over_between_two_rounds)
        {
            stage_lost(GetParam(), sibling_meddles, 1);
            EXPECT_EQ(create_staged_round(), 0) << "the sibling undid it";
            EXPECT_NE(g_gaps, 0u) << "fixture: the create was made in one round";
            EXPECT_EQ(g_undone, -KOS_EPERM);
            EXPECT_EQ(g_created, -KOS_EBUSY);
            EXPECT_EQ(g_published, -KOS_EBUSY);
        }

        TEST_P(SysConsoleLost, a_create_refused_in_its_second_round_undoes_the_hand_over)
        {
            stage_lost(GetParam(), drop_the_grant, 1);
            EXPECT_EQ(create_staged_round(), -KOS_EINVAL);
            EXPECT_NE(g_gaps, 0u) << "fixture: the create was made in one round";
            EXPECT_EQ(task_decl_state(g_decl), 0);
            expect_the_kernel_s();
        }

        INSTANTIATE_TEST_SUITE_P(Lost, SysConsoleLost,
                                 ::testing::Values(Lost::BLOCK, Lost::WINDOW, Lost::COPY));

        // At each window between the refusal and the next round's locked pass.
        TEST_P(SysConsoleLostKilled, a_creator_killed_between_two_rounds_leaves_no_hand_over)
        {
            stage_lost(std::get<0>(GetParam()), slay_the_running_creator, std::get<1>(GetParam()));
            run_noreturn([]() {
                (void)create_as_current();
                sched::exit_current(0, sched::EXIT_RETURN);
            });
            on_window(nullptr);
            ASSERT_EQ(g_slain, 1) << "fixture: no such window";
            running() = other_;
            EXPECT_EQ(task_decl_state(g_decl), 0);
            expect_the_kernel_s();
            EXPECT_EQ(err(publish_as_current(ep_)), 0);
            EXPECT_EQ(err(create_as_current()), 0);
        }

        INSTANTIATE_TEST_SUITE_P(Lost, SysConsoleLostKilled,
                                 ::testing::Combine(::testing::Values(Lost::BLOCK, Lost::WINDOW, Lost::COPY),
                                                    ::testing::Values(1u, 2u, 3u)));

        // Its second round is no business of the console.
        TEST_F(SysConsoleRound, another_program_s_create_made_again_leaves_the_hand_over_its_task_s)
        {
            static ConsoleDecl two;
            two = CONSOLE;
            two.decl[0].flags = KOS_DECL_ON_REQUEST;
            declare(two.decl, 1);
            stage_lost(Lost::BLOCK, nullptr, 0);
            EXPECT_EQ(create_staged_round(), 0);
            EXPECT_TRUE(g_edited);
            EXPECT_TRUE(g_task_s);
            EXPECT_EQ(err(publish_as_current(KOS_CAP_NONE)), 0);
        }

        // Another program's refusal says nothing of the console.
        TEST_F(SysConsoleCreate, a_refused_create_of_another_program_leaves_the_hand_over)
        {
            static ConsoleDecl two;
            two = CONSOLE;
            two.decl[0].flags = KOS_DECL_ON_REQUEST;
            declare(two.decl, 1);
            stage(1);
            ASSERT_EQ(err(publish_as_current(ep_)), 0);
            host<kos_cap_grant>(uva(MAIN_PARAMS, CAPS_AT))->source_cap = KCAP_INVALID;
            EXPECT_LT(err(create_as_current()), 0);
            EXPECT_NE(console_handover_refused(), 0) << "it was undone";
            EXPECT_EQ(err(publish_as_current(KOS_CAP_NONE)), 0);
        }

        TEST_F(SysConsoleCreate, a_creator_slain_at_its_first_switch_has_started_the_driver)
        {
            expect_started_by_the_first_switch(1);
        }

        TEST_F(SysConsoleCreate, a_creator_slain_at_its_first_switch_past_the_passes_has_started_the_driver)
        {
            expect_started_by_the_first_switch(LONG_PAGES);
        }

        // The first driver lives, holding no register: a second hand-over may take its console.
        TEST_F(SysConsoleCreate, an_undone_hand_over_from_a_live_driver_leaves_the_driver_its_console)
        {
            stage(1);
            ASSERT_EQ(err(publish_as_current(ep_)), 0);
            ASSERT_EQ(err(create_as_current()), 0);
            for (bool const by_a_create : {false, true})
            {
                ASSERT_EQ(err(publish_as_current(ep_)), 0);
                if (by_a_create)
                {
                    EXPECT_EQ(err(create_as_current()), -KOS_EBUSY) << "fixture: the driver does not live";
                }
                else
                {
                    EXPECT_EQ(err(publish_as_current(KOS_CAP_NONE)), 0);
                }
                EXPECT_EQ(console_handover_refused(), 0) << "still handing over";
                EXPECT_EQ(console_owner_is_kernel(), 0) << "a user write would pass the driver's by";
                EXPECT_EQ(cap_console_endpoint()->console, EP_CONSOLE_SERVED);
                kputs("after\n");
                EXPECT_EQ(g_wire, "") << "the kernel wrote beside the driver";
            }
            EXPECT_EQ(err(publish_as_current(ep_)), 0) << "it is handed over again";
        }

        TEST_F(SysConsoleCreate, any_thread_of_the_task_undoes_its_hand_over)
        {
            stage(1);
            ASSERT_EQ(err(publish_as_current(ep_)), 0);
            testfix::seat_authority(stranger_, AUTH_CONSOLE);
            EXPECT_EQ(err(call_as(stranger_, KOS_SYS_CONSOLE_PUBLISH, KOS_CAP_NONE)), -KOS_EPERM);
            EXPECT_EQ(err(call_as(other_, KOS_SYS_CONSOLE_PUBLISH, KOS_CAP_NONE)), 0);
            expect_the_kernel_s();
        }

        TEST_F(SysConsoleCreate, a_sibling_creates_the_driver_of_a_dead_thread_s_hand_over)
        {
            stage(1);
            run_noreturn([]() {
                (void)publish_as_current(g_ep);
                sched::exit_current(0, sched::EXIT_RETURN);
            });
            EXPECT_NE(console_handover_refused(), 0) << "the end of one thread undid it";
            EXPECT_EQ(err(call_as(other_, KOS_SYS_TASK_CREATE, g_decl, g_params, g_out, g_args, NO_ARGS)), 0);
            EXPECT_EQ(console_handover_refused(), 0) << "still handing over";
        }

        // Killed after the hand-over: its next call, the create, is its end.
        TEST_F(SysConsoleCreate, a_killed_creator_s_task_gives_the_console_back_at_its_end)
        {
            stage(1);
            run_noreturn([]() {
                if (err(publish_as_current(g_ep)) != 0)
                {
                    printf("the publish was refused\n");
                }
                {
                    IrqLock lock;
                    (void)thread_cancel_escalate(g_creator, CANCEL_ASK);
                }
                (void)create_as_current();
                printf("the create returned\n");
            });
            expect_the_task_s_until_its_end();
        }

        TEST_F(SysConsoleCreate, a_slain_creator_s_task_gives_the_console_back_at_its_end)
        {
            stage(1);
            run_noreturn([]() {
                (void)publish_as_current(g_ep);
                (void)thread_cancel_escalate(g_creator, CANCEL_SLAY);
                kickos_thread_slay_exit(nullptr);
            });
            expect_the_task_s_until_its_end();
        }

        // The hand-over is undone with the task the create built.
        TEST_F(SysConsoleCreate, a_creator_killed_between_two_passes_undoes_the_hand_over)
        {
            stage(LONG_PAGES);
            on_window(kill_mid_handover);
            run_noreturn([]() {
                (void)publish_as_current(g_ep);
                printf("the create answered %d\n", err(create_as_current()));
                sched::exit_current(0, sched::EXIT_RETURN);
            });
            on_window(nullptr);
            EXPECT_EQ(main_->cancel_kind, CANCEL_ASK) << "fixture: no window past the build";
            running() = other_;
            expect_the_kernel_s();
            EXPECT_EQ(driver_entry(), nullptr);
            EXPECT_EQ(task_decl_state(g_decl), 0);
        }

        // A sibling's refused create, its undo and its publish leave alone the hand-over a create
        // of another thread is building the driver over.
        TEST_F(SysConsoleCreate, a_sibling_cannot_touch_a_hand_over_a_create_is_building_over)
        {
            stage(LONG_PAGES);
            testfix::seat_authority(other_, AUTH_MEMORY | AUTH_TASKS | AUTH_CONSOLE);
            ASSERT_EQ(err(publish_as_current(ep_)), 0);
            g_sibling = other_;
            on_window(meddle_mid_create);
            int32_t const rc = err(create_as_current());
            on_window(nullptr);
            EXPECT_EQ(g_sibling, nullptr) << "fixture: the create opened no window";
            EXPECT_EQ(g_undone, -KOS_EPERM);
            EXPECT_EQ(g_created, -KOS_EBUSY);
            EXPECT_EQ(g_published, -KOS_EBUSY);
            EXPECT_EQ(rc, 0) << "the sibling undid it";
            EXPECT_EQ(console_owner_is_kernel(), 0);
            ASSERT_NE(cap_console_endpoint(), nullptr);
            EXPECT_EQ(cap_console_endpoint()->console, EP_CONSOLE_SERVED);
        }

        // The handle of a task under construction can be guessed.
        TEST_F(SysConsoleCreate, a_sibling_s_kill_finds_no_driver_while_it_is_built)
        {
            stage(LONG_PAGES);
            ASSERT_EQ(err(publish_as_current(ep_)), 0);
            *host<uint32_t>(g_out) = KOS_TASK_NONE;
            g_sibling = other_;
            on_window(slay_the_task_mid_create);
            int32_t const rc = err(create_as_current());
            on_window(nullptr);
            EXPECT_EQ(g_sibling, nullptr) << "fixture: the create opened no window";
            EXPECT_EQ(g_slain, -KOS_EBADF);
            EXPECT_EQ(rc, 0);
            ASSERT_NE(cap_console_endpoint(), nullptr);
            EXPECT_EQ(cap_console_endpoint()->console, EP_CONSOLE_SERVED);
        }

        TEST_F(SysConsoleCreate, an_owner_that_ends_between_two_passes_takes_the_driver_s_task_with_it)
        {
            stage(LONG_PAGES);
            ASSERT_EQ(err(publish_as_current(ep_)), 0);
            other_->task_role = TASK_ROLE_ENTRY;
            g_sibling = other_;
            on_window(end_the_owner_mid_create);
            if (setjmp(g_creator_slain) == 0)
            {
                (void)create_as_current();
                FAIL() << "the create opened no window";
            }
            on_window(nullptr);
            EXPECT_EQ(main_->cancel_kind, CANCEL_SLAY) << "fixture: the owner did not end";
            EXPECT_NE(console_handover_refused(), 0) << "fixture: undone before the creator's end";
            end(main_);
            running() = stranger_;
            expect_the_kernel_s();
            EXPECT_EQ(driver_entry(), nullptr);
            EXPECT_EQ(task_decl_state(g_decl), 0);
        }

        // Until the call returns a kernel writer may still be inside the device: a sibling gets
        // nothing to create a driver over, and the publisher's death undoes the call.
        TEST_F(SysConsoleCreate, a_publisher_slain_in_its_wait_leaves_its_task_nothing)
        {
            stage(1);
            g_sibling = other_;
            g_on_write = publish_past_a_writer;
            run_noreturn([]() {
                running() = g_sibling;
                kputs("inside\n");
            });
            EXPECT_EQ(g_created, -KOS_EBUSY) << "a driver created over a writer inside the device";
            EXPECT_EQ(g_undone, -KOS_EPERM);
            running() = other_;
            expect_the_kernel_s();
            console_chip_writer_leave();
        }
    }
}
