/* SPDX-License-Identifier: CECILL-C
 * Copyright (c) 2026 Philippe Leduc
 *
 * The QEMU MPS2 machines' startup: the reset vector table. vector[0] = the
 * initial MSP (_estack), vector[1] = Reset_Handler. The kernel exception
 * handlers (SVC/PendSV/SysTick) come from the armv7m arch layer; every external
 * NVIC line routes to the generic kickos_arm_default_irq (line = IPSR-16), except the
 * dual timer's, which carries the monotonic-clock wrap observer (chip_mps2.cc).
 */

#include <chip_layout.h>
#include <kickos/chip_limits.h>   /* KICKOS_MAX_IRQ: the NVIC line count */
#include "core_vectors.inc"        /* shared core-exception vector block */

    .syntax unified
    .thumb

    .section .isr_vector, "a"
    .align 8                         /* 256-byte aligned (VTOR requirement) */
    .global g_isr_vector
    .type g_isr_vector, %object
g_isr_vector:
#if defined(__ARM_ARCH_8M_MAIN__)
    KICKOS_CORE_VECTORS_V8M
#else
    KICKOS_CORE_VECTORS_V7M
#endif

    .rept KICKOS_LAYOUT_LINE_DUALTIMER_IRQ
    .word KICKOS_VECTOR(kickos_arm_default_irq)
    .endr
    .word KICKOS_VECTOR(kickos_mps2_clock_isr) /* dual timer 1 (clock wrap) */
    .rept KICKOS_MAX_IRQ - KICKOS_LAYOUT_LINE_DUALTIMER_IRQ - 1
    .word KICKOS_VECTOR(kickos_arm_default_irq)
    .endr
    .size g_isr_vector, . - g_isr_vector

#if KICKOS_ENTRY_BARRIER
    KICKOS_ENTRY_STUB kickos_mps2_clock_isr
#endif

    .text
    .thumb_func
    /* File-local: the vector word above is the only reference, and a chip that wants a
     * real NMI handler edits this startup.S. */
NMI_Handler:
    b       .

    .end
