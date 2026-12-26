// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A console driver's create in passes over the REAL kernel/init/console.cc: its creator killed
// between two of them, the console half handed over, and what the console is then. The device is
// polled and its bytes are recorded.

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
                     KOS_DECL_DRIVER | KOS_DECL_ON_REQUEST | KOS_DECL_CONSOLE, MAIN_PRIO, MAIN_PRIO,
                     1u, 0u, KICKOS_SEAM_DECL_BUDGETS},
                },
                "con",
            };

            Thread* g_creator = nullptr;
            uint32_t g_decl = 0;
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
                    (void)member(2, 1, task_);
                }

                void SetUp() override
                {
                    SysFixture::SetUp();
                    declare(CONSOLE.decl, 1);
                    cap_seat_authority(main_, AUTH_MEMORY | AUTH_TASKS | AUTH_CONSOLE);
                    IrqLock lock;
                    int const obj =
                        kernel().endpoints.handle_for(kernel().endpoints.index_of(endpoint()));
                    ASSERT_EQ(cap_install(main_, obj, CapType::CAP_ENDPOINT, CAP_RIGHTS_ALL, &ep_), 0);
                    ASSERT_TRUE(obj_ref_inc(CapType::CAP_ENDPOINT, obj, CAP_RIGHTS_ALL));
                }

                uint32_t ep_ = KCAP_INVALID;
            };
        }

        TEST_F(SysConsoleCreate, a_creator_killed_between_two_passes_leaves_the_kernel_its_console)
        {
            uintptr_t const blk = reserve_only(LONG_PAGES * G);
            ASSERT_NE(blk, 0u);
            kos_task_params* const p = task_params(MAIN_PARAMS, blk, LONG_PAGES * G, 0);
            *host<kos_cap_grant>(uva(MAIN_PARAMS, CAPS_AT)) = {
                ep_, KOS_CAP_WAIT | KOS_CAP_SIGNAL | KOS_CAP_TRANSFER};
            p->caps = reinterpret_cast<kos_cap_grant const*>(uva(MAIN_PARAMS, CAPS_AT));
            p->cap_count = 1;
            g_creator = main_;
            g_decl = free_decl();
            g_args = uva(MAIN_OUT, NO_ARGS_AT);
            g_params = uva(MAIN_PARAMS, TASK_PARAMS_AT);
            g_out = uva(MAIN_OUT);
            g_wire.clear();
            ASSERT_NE(console_owner_is_kernel(), 0);
            on_window(kill_mid_handover);
            run_noreturn([]() {
                uint64_t const rc =
                    syscall_dispatch(KOS_SYS_TASK_CREATE, g_decl, g_params, g_out, g_args, NO_ARGS);
                printf("the create answered %d\n", err(rc));
                sched::exit_current(0, sched::EXIT_RETURN);
            });
            on_window(nullptr);
            EXPECT_EQ(main_->cancel_kind, CANCEL_KILL) << "fixture: no window past the publish";
            EXPECT_EQ(console_handover_refused(), 0) << "the console is still being handed over";
            kputs("after\n");
            EXPECT_EQ(g_wire, "after\n") << "the kernel's line went nowhere";
        }
    }
}
