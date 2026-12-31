// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The real-hardware dead end: the diagnostic LED's pin may be a task's GPIO until the panic, so
// kfault_terminate takes it back before its first edge. An image that names no LED drives none.

#include <kickos/arch/arch.h>
#include <kickos/kernel.h>
#include <kickos/panic_led.h>

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "kseam_test.h"

extern "C"
{
    void kpanic_enter(void)
    {
    }

    struct kickos_led const kickos_panic_led = {0x3022000u, 2u, 24u, PANIC_LED_LIT};

    void arch_diag_led_init(struct kickos_led const* led)
    {
        printf("SEAM: arch_diag_led_init(%d.%d)\n", led->port, led->bit);
    }

    void arch_diag_led_set(struct kickos_led const* led, int on)
    {
        printf("SEAM: arch_diag_led_set(%d.%d, %d)\n", led->port, led->bit, on);
        exit(0);
    }
}

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            class DeadEndLed : public KSeam
            {
            };

#if PANIC_LED_LIT
            TEST_F(DeadEndLed, the_dead_end_takes_the_led_back_before_its_first_edge)
            {
                EXPECT_EXIT(
                    {
                        dup2(STDERR_FILENO, STDOUT_FILENO);
                        kfault_terminate();
                    },
                    ::testing::ExitedWithCode(0), "^SEAM: arch_diag_led_init\\(2\\.24\\)\nSEAM: arch_diag_led_set\\(2\\.24, 1\\)");
            }
#else
            TEST_F(DeadEndLed, the_dead_end_of_an_image_without_a_led_drives_none)
            {
                EXPECT_EXIT(
                    {
                        dup2(STDERR_FILENO, STDOUT_FILENO);
                        alarm(2);
                        kfault_terminate();
                    },
                    ::testing::KilledBySignal(SIGALRM), "^$");
            }
#endif
        }
    }
}
