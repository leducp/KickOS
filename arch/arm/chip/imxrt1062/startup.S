/* SPDX-License-Identifier: CECILL-C
 * Copyright (c) 2026 Philippe Leduc
 *
 * i.MX RT1062 (Teensy 4.1) startup: the boot entry trampoline and the vector table. The FlexSPI
 * boot header is C data in chip_imxrt1062.cc.
 */

#include <chip_layout.h>
#include <kickos/chip_limits.h>
#include "core_vectors.inc"

    .syntax unified
    .cpu cortex-m7
    .thumb

    /* IOMUXC_GPR_GPR14 bounds each TCM (512 KiB, the loader's value), GPR16.FLEXRAM_BANK_CFG_SEL
       picks GPR17 over the fuses, and GPR17 gives each 32 KiB FlexRAM bank two bits (11 ITCM,
       10 DTCM, 01 OCRAM). */
    .equ GPR14, 0x38
    .equ GPR16, 0x40
    .equ GPR17, 0x44
    .equ GPR14_TCM_512K, (0xA << 20) | (0xA << 16)
    .equ GPR16_BANK_CFG_SEL, 1 << 2
    .equ GPR17_BANKS, 0x5555AAFF /* banks 0-3 ITCM, 4-7 DTCM, 8-15 OCRAM */

    /* The FlexSPI boot ROM jumps here from IVT.entry (RM 9.7.1), not via the reset vector, so
       MSP is NOT loaded from the table. The banks are set and the kernel's code copied to ITCM
       before the first call into it; whatever the fuses or the loader left is overwritten. */
    .section .text._boot_entry, "ax"
    .thumb_func
    .global _boot_entry
_boot_entry:
    ldr     sp, =_estack
    ldr     r0, =KICKOS_LAYOUT_IOMUXC_GPR_BASE
    ldr     r1, =GPR17_BANKS
    str     r1, [r0, #GPR17]
    ldr     r1, =GPR14_TCM_512K
    str     r1, [r0, #GPR14]
    ldr     r1, [r0, #GPR16]
    orr     r1, r1, #GPR16_BANK_CFG_SEL
    str     r1, [r0, #GPR16]
    dsb
    isb
    ldr     r0, =__itcm_load
    ldr     r1, =__itcm_start
    ldr     r2, =__itcm_end
1:
    cmp     r1, r2
    bhs     2f
    ldr     r3, [r0], #4
    str     r3, [r1], #4
    b       1b
2:
    dsb
    isb
    ldr     r0, =Reset_Handler
    bx      r0

    /* The halt the MKL02 companion turns into HalfKay, which declines it unless the FlexRAM
       split is back on the fuses. In flash: the split takes the kernel's ITCM away. */
    .section .text.kickos_imxrt_loader_halt, "ax"
    .thumb_func
    .global kickos_imxrt_loader_halt
kickos_imxrt_loader_halt:
    cpsid   i
    ldr     r0, =KICKOS_LAYOUT_IOMUXC_GPR_BASE
    ldr     r1, [r0, #GPR16]
    bic     r1, r1, #GPR16_BANK_CFG_SEL
    str     r1, [r0, #GPR16]
    dsb
    isb
    bkpt    #251
    bx      lr
    .ltorg

    .section .isr_vector, "a"
    .align 10
    .global g_isr_vector
    .type g_isr_vector, %object
g_isr_vector:
    KICKOS_CORE_VECTORS_V7M

    /* External lines -> the generic IRQ-as-event entry, except GPT1's, which carries the
     * monotonic-clock wrap (chip_imxrt1062.cc). The total and the kernel IRQ table are ONE
     * fact (MAX_IRQ). */
    .rept KICKOS_LAYOUT_LINE_GPT1_IRQ
    .word KICKOS_VECTOR(kickos_arm_default_irq)
    .endr
    .word KICKOS_VECTOR(kickos_gpt1_clock_isr) /* GPT1 rollover (clock wrap) */
    .rept KICKOS_MAX_IRQ - KICKOS_LAYOUT_LINE_GPT1_IRQ - 1
    .word KICKOS_VECTOR(kickos_arm_default_irq)
    .endr
    .size g_isr_vector, . - g_isr_vector

#if KICKOS_ENTRY_BARRIER
    KICKOS_ENTRY_STUB kickos_gpt1_clock_isr
#endif

    .text
    .thumb_func
NMI_Handler:
    b       .

    .end
