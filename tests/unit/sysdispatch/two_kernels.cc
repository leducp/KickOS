// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// kernel/init/terminal.cc with two kernels in one process: the outcome one sets is its own.

#include <gtest/gtest.h>

#include <kickos/arch/arch.h>
#include <kickos/cap.h>
#include <kickos/instance_local.h>
#include <kickos/kernel.h>

#include <kickos/sys/abi.h>

#if not KICKOS_MULTI_INSTANCE or KICKOS_MAX_INSTANCES != 2
#error "two_kernels.cc needs two instances"
#endif

namespace kickos::detail
{
    __thread unsigned g_instance_index __attribute__((tls_model("initial-exec"))) = 0;
}

namespace
{
    int g_reboots[2] = {};
    uint32_t g_outcome[2] = {};
}

extern "C"
{
    arch_irq_state_t arch_irq_save(void) { return 0; }
    void arch_irq_restore(arch_irq_state_t) {}

    int arch_reboot(uint32_t outcome)
    {
        g_reboots[kickos_instance_index()]++;
        g_outcome[kickos_instance_index()] = outcome;
        return 0;
    }
}

namespace kickos
{
    bool cap_check_authority(Thread*, uint32_t) { return true; }
}

namespace
{
    TEST(TerminalTwoKernels, EachEndsWithItsOwnOutcome)
    {
        kickos::instance_select(0u);
        ASSERT_EQ(kickos::terminal_outcome_set(nullptr, KOS_SHUTDOWN_BOOTLOADER), 0);
        kickos::instance_select(1u);
        kickos_terminal_outcome_apply();
        EXPECT_EQ(g_reboots[1], 0) << "a kernel that set nothing took the other's outcome";
        EXPECT_EQ(kickos::terminal_outcome_set(nullptr, KOS_SHUTDOWN_REBOOT), 0);
        kickos_terminal_outcome_apply();
        EXPECT_EQ(g_outcome[1], static_cast<uint32_t>(KOS_SHUTDOWN_REBOOT));
        kickos::instance_select(0u);
        kickos_terminal_outcome_apply();
        EXPECT_EQ(g_reboots[0], 1);
        EXPECT_EQ(g_outcome[0], static_cast<uint32_t>(KOS_SHUTDOWN_BOOTLOADER));
    }
}
