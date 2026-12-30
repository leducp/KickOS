// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The console handed over and its driver created, over the REAL kernel/init/console.cc: what the
// console is once the hand-over is undone, by its creator or by each way the creator can end before
// the driver starts. The device is polled and its bytes are recorded.

#include <kickos/console_tx.h>
#include <kickos/irq.h>
#include <kickos/task.h>

#include <stdio.h>
#include <stdlib.h>

#include <string>

#include "sys_fixture.h"

#if not KICKOS_HAVE_ASPACE
#error "this gate's posture maps a create in passes"
#endif

namespace
{
    std::string g_wire;
}

extern "C"
{
    alignas(4096) unsigned char g_sys_image[SYS_IMAGE_BYTES];

    bool arch_console_write_sync(char const* buf, size_t n)
    {
        g_wire.append(buf, n);
        return true;
    }

    void arch_console_reclaim(void) {}

    void arch_console_reclaim_window(uintptr_t* base, size_t* size)
    {
        *base = 0x40000000u;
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

            // The creator killed at its first window past the publish.
            void kill_mid_handover(uint32_t)
            {
                if (running() == g_creator and console_handover_refused() != 0)
                {
                    IrqLock lock;
                    (void)thread_cancel_escalate(g_creator, CANCEL_KILL);
                }
            }

            class SysConsoleCreate : public SysFixture
            {
              protected:
                // Outlives the creator, whose space it keeps.
                void seat_others() override
                {
                    other_ = member(2, 1, task_);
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

                uint32_t ep_ = KCAP_INVALID;
                Thread* other_ = nullptr;
            };

            uint64_t publish_as_current(uint32_t ep)
            {
                return syscall_dispatch(KOS_SYS_CONSOLE_PUBLISH, ep, 0, 0, 0, 0);
            }

            uint64_t create_as_current()
            {
                return syscall_dispatch(KOS_SYS_TASK_CREATE, g_decl, g_params, g_out, g_args, NO_ARGS);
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
            EXPECT_EQ(cap_console_endpoint()->console, EP_CONSOLE_ENDED) << "a writer is taken as served";
            EXPECT_EQ(task_decl_state(g_decl), 0) << "a task was built";
            host<kos_cap_grant>(uva(MAIN_PARAMS, CAPS_AT))->source_cap = ep_;
            EXPECT_EQ(err(create_as_current()), 0) << "the hand-over did not outlive the refusal";
        }

        // The first driver lives, holding no register: a second hand-over may take its console.
        TEST_F(SysConsoleCreate, an_undone_hand_over_from_a_live_driver_leaves_the_driver_its_console)
        {
            stage(1);
            ASSERT_EQ(err(publish_as_current(ep_)), 0);
            ASSERT_EQ(err(create_as_current()), 0);
            ASSERT_EQ(err(publish_as_current(ep_)), 0);
            EXPECT_EQ(err(create_as_current()), -KOS_EBUSY) << "fixture: the driver does not live";
            EXPECT_EQ(err(publish_as_current(KOS_CAP_NONE)), 0);
            EXPECT_EQ(console_owner_is_kernel(), 0) << "a user write would pass the driver's by";
            EXPECT_EQ(cap_console_endpoint()->console, EP_CONSOLE_SERVED);
            kputs("after\n");
            EXPECT_EQ(g_wire, "") << "the kernel wrote beside the driver";
            EXPECT_EQ(err(publish_as_current(ep_)), 0) << "it is handed over again";
        }

        TEST_F(SysConsoleCreate, a_hand_over_is_its_own_thread_s_alone_to_undo)
        {
            stage(1);
            ASSERT_EQ(err(publish_as_current(ep_)), 0);
            // It holds KOS_AUTH_CONSOLE, as its whole task does.
            EXPECT_EQ(err(call_as(other_, KOS_SYS_CONSOLE_PUBLISH, KOS_CAP_NONE)), -KOS_EPERM);
            sched::yield();
            running() = other_;
            run_exit(0);
            running() = main_;
            EXPECT_NE(console_handover_refused(), 0) << "another thread's end undid it";
            EXPECT_EQ(err(create_as_current()), 0);
        }

        // Killed after the hand-over: its next call, the create, is its end.
        TEST_F(SysConsoleCreate, a_creator_killed_ahead_of_its_create_gives_the_console_back)
        {
            stage(1);
            run_noreturn([]() {
                if (err(publish_as_current(g_ep)) != 0)
                {
                    printf("the publish was refused\n");
                }
                {
                    IrqLock lock;
                    (void)thread_cancel_escalate(g_creator, CANCEL_KILL);
                }
                (void)create_as_current();
                printf("the create returned\n");
            });
            EXPECT_EQ(cap_console_endpoint(), nullptr);
            expect_the_kernel_s();
        }

        TEST_F(SysConsoleCreate, a_creator_slain_ahead_of_its_create_gives_the_console_back)
        {
            stage(1);
            run_noreturn([]() {
                (void)publish_as_current(g_ep);
                (void)thread_cancel_escalate(g_creator, CANCEL_SLAY);
                kickos_thread_slay_exit(nullptr);
            });
            expect_the_kernel_s();
        }

        TEST_F(SysConsoleCreate, a_creator_that_exits_ahead_of_its_create_gives_the_console_back)
        {
            stage(1);
            run_noreturn([]() {
                (void)publish_as_current(g_ep);
                sched::exit_current(0, sched::EXIT_RETURN);
            });
            expect_the_kernel_s();
        }

        TEST_F(SysConsoleCreate, a_creator_killed_between_two_passes_leaves_the_kernel_its_console)
        {
            stage(LONG_PAGES);
            on_window(kill_mid_handover);
            run_noreturn([]() {
                (void)publish_as_current(g_ep);
                printf("the create answered %d\n", err(create_as_current()));
                sched::exit_current(0, sched::EXIT_RETURN);
            });
            on_window(nullptr);
            EXPECT_EQ(main_->cancel_kind, CANCEL_KILL) << "fixture: no window past the publish";
            expect_the_kernel_s();
        }
    }
}
