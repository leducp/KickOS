/* SPDX-License-Identifier: CECILL-C
 * Copyright (c) 2026 Philippe Leduc
 *
 * STM32F411 (Cortex-M4F) startup: the vector table. Runs from internal flash at 0x0800_0000
 * (aliased to 0x0 at boot); no VTOR write is needed, the M4 boots with VTOR=0 and the linker
 * places .isr_vector at flash start.
 */

#include <chip_layout.h>
#include <kickos/chip_limits.h>
#include "core_vectors.inc"

    .syntax unified
    .thumb

    .section .isr_vector, "a"
    .align 9
    .global g_isr_vector
    .type g_isr_vector, %object
g_isr_vector:
    KICKOS_CORE_VECTORS_V7M

    /* External interrupts 0..85 -> the generic IRQ-as-event entry, except the TIM2
     * line, which carries the monotonic-clock wrap observer (chip_stm32f411.cc). */
    .rept KICKOS_LAYOUT_LINE_TIM2_IRQ
    .word KICKOS_VECTOR(kickos_arm_default_irq)
    .endr
    .word KICKOS_VECTOR(kickos_tim2_clock_isr) /* TIM2 update (clock wrap) */
    .rept KICKOS_MAX_IRQ - KICKOS_LAYOUT_LINE_TIM2_IRQ - 1
    .word KICKOS_VECTOR(kickos_arm_default_irq)
    .endr
    .size g_isr_vector, . - g_isr_vector

#if KICKOS_ENTRY_BARRIER
    KICKOS_ENTRY_STUB kickos_tim2_clock_isr
#endif

    .text
    .thumb_func
NMI_Handler:
    b       .

    .end
