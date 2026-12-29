// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// kernel/init/console.cc with two kernels in one process: what one does with its console, a publish, a
// write under way, a driver's death, a panic or a fault report, is nothing to the other.

#include <gtest/gtest.h>

#include <kickos/arch/arch.h>
#include <kickos/cap.h>
#include <kickos/console_tx.h>
#include <kickos/instance_local.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/sched.h>
#include <kickos/sync.h>

#include "isolated_arm.h"

#if not KICKOS_MULTI_INSTANCE or KICKOS_MAX_INSTANCES != 2
#error "two_kernels.cc needs two instances"
#endif

namespace kickos::detail
{
    __thread unsigned g_instance_index __attribute__((tls_model("initial-exec"))) = 0;
}

namespace
{
    using kickos::instance_select;

    int g_pokes[2] = {};
    int g_wakes[2] = {};
    int g_reclaims[2] = {};
    kickos::Thread g_writer[2];
    // Run once by the next write, inside its bracket.
    void (*g_inside)(void) = nullptr;
}

extern "C"
{
    arch_irq_state_t arch_irq_save(void) { return 0; }
    void arch_irq_restore(arch_irq_state_t) {}

    int console_tx_insert_line(char const*, size_t n, int)
    {
        g_pokes[kickos_instance_index()]++;
        if (g_inside != nullptr)
        {
            void (*const inside)(void) = g_inside;
            g_inside = nullptr;
            inside();
        }
        return static_cast<int>(n);
    }
    bool arch_console_write_sync(char const*, size_t)
    {
        g_pokes[kickos_instance_index()]++;
        return true;
    }
    void arch_console_reclaim(void) { g_reclaims[kickos_instance_index()]++; }

    int console_tx_armed(void) { return 0; }
    void console_tx_deinit(void) {}
}

namespace kickos
{
    bool dev_window_free(uintptr_t, size_t) { return true; }
    void console_wake(Held, Thread*) { g_wakes[kickos_instance_index()]++; }
    bool cap_check_authority(Thread*, uint32_t) { return true; }

    namespace sched
    {
        Thread* current() { return &g_writer[kickos_instance_index()]; }
    }
}

namespace
{
    void publish_on(unsigned kernel)
    {
        instance_select(kernel);
        ASSERT_EQ(console_handover_refused(), 0) << "kernel " << kernel << " cannot publish its console";
        console_handover_begin();
        ASSERT_EQ(console_chip_writers(), 0) << "kernel " << kernel << " waits for a writer it has not";
        console_owner_set_user();
        EXPECT_EQ(console_owner_is_kernel(), 0);
    }

    void write_on(unsigned kernel, int reaches)
    {
        instance_select(kernel);
        int const before = g_pokes[kernel];
        kickos::kputs("x");
        EXPECT_EQ(g_pokes[kernel] - before, reaches) << "kernel " << kernel;
    }

    TEST(ConsoleTwoKernels, EachPublishesItsOwnConsole)
    {
        run_isolated([]() {
            instance_select(0u);
            console_handover_begin();
            write_on(1u, 1);
            publish_on(1u);
            instance_select(0u);
            console_owner_set_user();
            write_on(0u, 0);
            write_on(1u, 0);
        });
    }

    TEST(ConsoleTwoKernels, AWriterOfOneHoldsNoPublishOfTheOther)
    {
        run_isolated([]() {
            instance_select(1u);
            g_inside = []() {
                publish_on(0u);
                instance_select(1u);
                EXPECT_EQ(console_chip_writers(), 1);
            };
            kickos::kputs("x");
            EXPECT_EQ(console_chip_writers(), 0);
            EXPECT_NE(console_owner_is_kernel(), 0);
        });
    }

    // The publisher that waits is woken by a writer of its own kernel alone, whose list it is on.
    TEST(ConsoleTwoKernels, AWriterOfOneWakesNoPublisherOfTheOther)
    {
        run_isolated([]() {
            instance_select(0u);
            console_handover_begin();
            write_on(1u, 1);
            EXPECT_EQ(g_wakes[1], 0);
        });
    }

    TEST(ConsoleTwoKernels, ADeadDriverGivesBackItsOwnKernelsConsole)
    {
        run_isolated([]() {
            publish_on(0u);
            publish_on(1u);
            console_note_driver_death();
            instance_select(0u);
            console_on_driver_death();
            EXPECT_EQ(g_reclaims[0], 0);
            write_on(0u, 0);
            instance_select(1u);
            console_on_driver_death();
            EXPECT_EQ(g_reclaims[1], 1);
        });
    }

    TEST(ConsoleTwoKernels, APanicOfOneLeavesTheOtherItsConsole)
    {
        run_isolated([]() {
            publish_on(0u);
            instance_select(1u);
            kpanic_enter();
            EXPECT_EQ(g_reclaims[1], 1);
            write_on(0u, 0);
            kpanic_enter();
            EXPECT_EQ(g_reclaims[0], 1) << "the second kernel to panic did not take its console back";
        });
    }

    // A second fault in one kernel is a fault inside its report, which ends it there.
    TEST(ConsoleTwoKernels, EachReportsItsOwnFirstFault)
    {
        run_isolated([]() {
            instance_select(0u);
            kickos_fault_report_begin();
            instance_select(1u);
            kickos_fault_report_begin();
        });
        EXPECT_EXIT(
            {
                instance_select(1u);
                kickos_fault_report_begin();
                kickos_fault_report_begin();
            },
            ::testing::ExitedWithCode(42), "");
    }

    TEST(ConsoleTwoKernels, AnUndoneHandOverRestoresItsOwnState)
    {
        run_isolated([]() {
            publish_on(0u);
            instance_select(0u);
            console_handover_begin();
            instance_select(1u);
            console_handover_begin();
            {
                kickos::IrqLock lock;
                EXPECT_TRUE(kickos::console_handover_undo(&g_writer[1]));
            }
            EXPECT_NE(console_owner_is_kernel(), 0);
            instance_select(0u);
            EXPECT_TRUE(kickos::console_handover_undo(&g_writer[0]));
            write_on(0u, 0);
        });
    }
}
