// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// KOS_SYS_SHUTDOWN, KOS_SYS_TERMINAL_OUTCOME and the system end of KOS_SYS_PANIC over the REAL
// kernel/syscall/syscall.cc: each outcome is admitted only to a caller holding its authority, and
// a refusal changes nothing. A panic that ends only its task is panicgate's case 6.

#include <kickos/cap.h>
#include <kickos/instance.h>
#include <kickos/kernel.h>
#include <kickos/sched.h>
#include <kickos/thread.h>

#include <kickos/sys/abi.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <string>

#include "kseam_test.h"
#include "stub_seam.h"

extern "C" uint64_t syscall_dispatch(uintptr_t nr, uintptr_t a0, uintptr_t a1, uintptr_t a2,
                                     uintptr_t a3, uintptr_t a4);

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            constexpr int STATUS = 7;

            // A death test reads its message as a regular expression, and the panic fallback
            // text carries parentheses.
            std::string literal(char const* text)
            {
                std::string out;
                for (char const* c = text; *c != '\0'; c++)
                {
                    if (strchr("()[]{}.*+?^$|\\", *c) != nullptr)
                    {
                        out += '\\';
                    }
                    out += *c;
                }
                return out;
            }

            class SysShutdown : public KSeam
            {
              protected:
                void SetUp() override
                {
                    KSeam::SetUp();
                    g_reboot_outcome = REBOOT_NONE;
                    g_console_drains = 0;
                    caller_ = seat_pool(1, 10);
                    kernel().current(kickos_kernel_core()) = caller_;
                }

                int32_t terminal(uint32_t authority, uint32_t outcome)
                {
                    testfix::seat_authority(caller_, authority);
                    return static_cast<int32_t>(
                        syscall_dispatch(KOS_SYS_TERMINAL_OUTCOME, outcome, 0, 0, 0, 0));
                }

                int32_t shutdown(uint32_t authority, uintptr_t outcome, uintptr_t status = STATUS)
                {
                    testfix::seat_authority(caller_, authority);
                    return static_cast<int32_t>(
                        syscall_dispatch(KOS_SYS_SHUTDOWN, status, outcome, 0, 0, 0));
                }

                void panic(Thread* t, uint32_t authority)
                {
                    kernel().current(kickos_kernel_core()) = t;
                    testfix::seat_authority(t, authority);
                    (void)syscall_dispatch(KOS_SYS_PANIC, 0, 0, 0, 0, 0);
                }

                Thread* caller_ = nullptr;
            };

            static_assert(sizeof(uintptr_t) > sizeof(uint32_t), "the host word is the wider");
            constexpr uintptr_t PAST_32_BITS = static_cast<uintptr_t>(1) << 32;
            constexpr uint32_t NO_SYSTEM = CAP_AUTH_ALL & ~AUTH_SYSTEM;
            constexpr uint32_t NO_BOOTLOADER = CAP_AUTH_ALL & ~AUTH_BOOTLOADER;
            constexpr uintptr_t UNKNOWN = KOS_SHUTDOWN_BOOTLOADER + 1;

            struct Refusal
            {
                char const* name;
                uint32_t authority;
                uintptr_t outcome;
                uintptr_t status;
                int32_t answer;
            };

            class SysShutdownRefused : public SysShutdown,
                                       public ::testing::WithParamInterface<Refusal>
            {
            };

            TEST_P(SysShutdownRefused, a_refusal_reaches_neither_the_console_drain_nor_the_chip)
            {
                Refusal const& r = GetParam();
                EXPECT_EQ(shutdown(r.authority, r.outcome, r.status), r.answer);
                EXPECT_EQ(g_console_drains, 0u);
                EXPECT_EQ(g_reboot_outcome, REBOOT_NONE);
            }

            // Authority answers first: no outcome is examined for a caller that may not end the
            // system.
            INSTANTIATE_TEST_SUITE_P(
                Shutdown, SysShutdownRefused,
                ::testing::Values(
                    Refusal{"unknown_outcome", CAP_AUTH_ALL, UNKNOWN, STATUS, -KOS_EINVAL},
                    Refusal{"unknown_outcome_past_32_bits", CAP_AUTH_ALL, PAST_32_BITS | UNKNOWN,
                            STATUS, -KOS_EINVAL},
                    Refusal{"bootloader_past_32_bits_without_bootloader", NO_BOOTLOADER,
                            PAST_32_BITS | KOS_SHUTDOWN_BOOTLOADER, STATUS, -KOS_EPERM},
                    Refusal{"unknown_outcome_without_authority", 0u, UNKNOWN, STATUS, -KOS_EPERM},
                    Refusal{"halt_without_system", NO_SYSTEM, KOS_SHUTDOWN_HALT, STATUS, -KOS_EPERM},
                    Refusal{"reboot_without_system", NO_SYSTEM, KOS_SHUTDOWN_REBOOT, STATUS,
                            -KOS_EPERM},
                    Refusal{"bootloader_without_bootloader", NO_BOOTLOADER, KOS_SHUTDOWN_BOOTLOADER,
                            STATUS, -KOS_EPERM},
                    Refusal{"bootloader_without_system", AUTH_BOOTLOADER, KOS_SHUTDOWN_BOOTLOADER,
                            STATUS, -KOS_EPERM}),
                [](::testing::TestParamInfo<Refusal> const& p) { return std::string{p.param.name}; });

            TEST_F(SysShutdown, a_negative_status_halts_with_it)
            {
                EXPECT_EXIT(
                    {
                        dup2(STDERR_FILENO, STDOUT_FILENO);
                        shutdown(AUTH_SYSTEM, KOS_SHUTDOWN_HALT, static_cast<uintptr_t>(-STATUS));
                    },
                    ::testing::ExitedWithCode(1), "kickos_terminate\\(-7\\) ended the arm");
            }

            // kickos_terminate is the fixture's, which reports its status and exits 1.
            TEST_F(SysShutdown, halt_is_admitted_with_system)
            {
                EXPECT_EXIT(
                    {
                        dup2(STDERR_FILENO, STDOUT_FILENO);
                        shutdown(AUTH_SYSTEM, KOS_SHUTDOWN_HALT);
                    },
                    ::testing::ExitedWithCode(1), "kickos_terminate\\(7\\) ended the arm");
            }

            // `worker` joins root's task, beside root, whose authority it shares.
            void seat_roots_worker(Thread* worker, uint32_t root_authority)
            {
                Thread* const root = seat_pool(ThreadPool::ROOT_INDEX, 10);
                testfix::seat_authority(root, root_authority);
                Task* const tk = task(0);
                join_task(worker, tk);
                join_task(root, tk);
            }

            TEST_F(SysShutdown, a_task_exit_of_roots_task_ends_the_system_with_its_status)
            {
                seat_roots_worker(caller_, AUTH_SYSTEM);
                EXPECT_EXIT(
                    {
                        dup2(STDERR_FILENO, STDOUT_FILENO);
                        (void)syscall_dispatch(KOS_SYS_EXIT, 3, KOS_EXIT_TASK, 0, 0, 0);
                    },
                    ::testing::ExitedWithCode(1), "kickos_terminate\\(3\\) ended the arm");
            }

            TEST_F(SysShutdown, a_task_exit_of_roots_task_is_refused_as_roots_exit_without_system)
            {
                seat_roots_worker(caller_, NO_SYSTEM);
                KICKOS_EXPECT_PANIC(
                    (void)syscall_dispatch(KOS_SYS_EXIT, 3, KOS_EXIT_TASK, 0, 0, 0),
                    diag::kRootExitRefused);
            }

            TEST_F(SysShutdown, reboot_is_admitted_with_system)
            {
                EXPECT_EQ(shutdown(AUTH_SYSTEM, KOS_SHUTDOWN_REBOOT), -KOS_ENOSYS);
                EXPECT_EQ(g_reboot_outcome, static_cast<uint32_t>(KOS_SHUTDOWN_REBOOT));
                EXPECT_EQ(g_console_drains, 1u);
            }

            TEST_F(SysShutdown, the_outcome_admitted_is_the_one_done)
            {
                EXPECT_EQ(shutdown(AUTH_SYSTEM, PAST_32_BITS | KOS_SHUTDOWN_REBOOT), -KOS_ENOSYS);
                EXPECT_EQ(g_reboot_outcome, static_cast<uint32_t>(KOS_SHUTDOWN_REBOOT));
            }

            TEST_F(SysShutdown, bootloader_is_admitted_with_both)
            {
                EXPECT_EQ(shutdown(AUTH_SYSTEM | AUTH_BOOTLOADER, KOS_SHUTDOWN_BOOTLOADER),
                          -KOS_ENOSYS);
                EXPECT_EQ(g_reboot_outcome, static_cast<uint32_t>(KOS_SHUTDOWN_BOOTLOADER));
                EXPECT_EQ(g_console_drains, 1u);
            }

            constexpr uint32_t BOTH = AUTH_SYSTEM | AUTH_BOOTLOADER;

            TEST_F(SysShutdown, a_terminal_outcome_unknown_is_refused_einval)
            {
                EXPECT_EQ(terminal(CAP_AUTH_ALL, KOS_SHUTDOWN_BOOTLOADER + 1), -KOS_EINVAL);
            }

            TEST_F(SysShutdown, a_terminal_outcome_needs_what_a_shutdown_by_it_needs)
            {
                EXPECT_EQ(terminal(AUTH_SYSTEM, KOS_SHUTDOWN_HALT), 0);
                EXPECT_EQ(terminal(AUTH_SYSTEM, KOS_SHUTDOWN_REBOOT), 0);
                EXPECT_EQ(terminal(NO_SYSTEM, KOS_SHUTDOWN_HALT), -KOS_EPERM);
                EXPECT_EQ(terminal(NO_BOOTLOADER, KOS_SHUTDOWN_BOOTLOADER), -KOS_EPERM);
                EXPECT_EQ(terminal(AUTH_BOOTLOADER, KOS_SHUTDOWN_BOOTLOADER), -KOS_EPERM);
            }

            TEST_F(SysShutdown, the_last_terminal_outcome_set_wins)
            {
                EXPECT_EXIT(
                    {
                        dup2(STDERR_FILENO, STDOUT_FILENO);
                        if (terminal(BOTH, KOS_SHUTDOWN_BOOTLOADER) != 0
                            or terminal(AUTH_SYSTEM, KOS_SHUTDOWN_REBOOT) != 0
                            or terminal(AUTH_SYSTEM, KOS_SHUTDOWN_BOOTLOADER) != -KOS_EPERM)
                        {
                            exit(3);
                        }
                        kfault_terminate();
                    },
                    ::testing::ExitedWithCode(0),
                    "^SEAM: arch_reboot\\(1\\)\nSEAM: arch_shutdown\\(132\\)");
            }

            // Root's end is the system's end, so root panics it holding nothing.
            TEST_F(SysShutdown, a_panic_from_root_ends_the_system_without_system)
            {
                Thread* const root = seat_pool(0, 10);
                ASSERT_TRUE(kernel().threads.is_root(root));
                KICKOS_EXPECT_PANIC(panic(root, 0u), literal(diag::kUserPanicNoMsg));
            }

            TEST_F(SysShutdown, a_panic_with_system_ends_the_system)
            {
                ASSERT_FALSE(kernel().threads.is_root(caller_));
                KICKOS_EXPECT_PANIC(panic(caller_, AUTH_SYSTEM), literal(diag::kUserPanicNoMsg));
            }

            // kfault_terminate is the dead-end every panic and fault ends in.
            TEST_F(SysShutdown, a_panic_with_no_terminal_outcome_halts)
            {
                EXPECT_EXIT(
                    {
                        dup2(STDERR_FILENO, STDOUT_FILENO);
                        kfault_terminate();
                    },
                    ::testing::ExitedWithCode(0), "^SEAM: arch_shutdown\\(132\\)");
            }

            TEST_F(SysShutdown, a_panic_with_the_bootloader_set_enters_it)
            {
                EXPECT_EXIT(
                    {
                        dup2(STDERR_FILENO, STDOUT_FILENO);
                        if (terminal(BOTH, KOS_SHUTDOWN_BOOTLOADER) != 0)
                        {
                            exit(3);
                        }
                        kfault_terminate();
                    },
                    ::testing::ExitedWithCode(0),
                    "SEAM: arch_reboot\\(2\\)\nSEAM: arch_shutdown\\(132\\)");
            }

            // The word seated directly, a bootloader outcome whose complement half is wrong.
            TEST_F(SysShutdown, a_word_whose_halves_disagree_halts)
            {
                EXPECT_EXIT(
                    {
                        dup2(STDERR_FILENO, STDOUT_FILENO);
                        g_terminal_outcome.get() = 3u | (0xFFFDu << 16);
                        kfault_terminate();
                    },
                    ::testing::ExitedWithCode(0), "^SEAM: arch_shutdown\\(132\\)");
            }

            // Its control: the same outcome with the right complement reaches the chip.
            TEST_F(SysShutdown, a_word_whose_halves_agree_is_applied)
            {
                EXPECT_EXIT(
                    {
                        dup2(STDERR_FILENO, STDOUT_FILENO);
                        g_terminal_outcome.get() = 3u | (0xFFFCu << 16);
                        kfault_terminate();
                    },
                    ::testing::ExitedWithCode(0),
                    "^SEAM: arch_reboot\\(2\\)\nSEAM: arch_shutdown\\(132\\)");
            }

            TEST_F(SysShutdown, a_halt_with_halt_set_reaches_no_reset)
            {
                EXPECT_EXIT(
                    {
                        dup2(STDERR_FILENO, STDOUT_FILENO);
                        if (terminal(BOTH, KOS_SHUTDOWN_HALT) != 0)
                        {
                            exit(3);
                        }
                        kfault_terminate();
                    },
                    ::testing::ExitedWithCode(0), "^SEAM: arch_shutdown\\(132\\)");
            }
        }
    }
}
