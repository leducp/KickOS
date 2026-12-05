/* SPDX-License-Identifier: CECILL-C
 * Copyright (c) 2026 Philippe Leduc
 *
 * Core-exception vector slots 0..15 for the chip startup tables, one macro per profile
 * (V7M, V6M with slots 4..6 reserved, V8M with slot 7 = SecureFault). A chip invokes it right
 * after its own .section/.align/g_isr_vector header; the device-IRQ table below slot 15 stays
 * per chip. NMI_Handler is file-local to each chip.
 */

#ifndef KICKOS_ARCH_ARM_COMMON_CORE_VECTORS_INC
#define KICKOS_ARCH_ARM_COMMON_CORE_VECTORS_INC

/* The word a table holds for a handler below the faults' priority. On ARMv7-M and v8-M Mainline
   it is the entry stub KICKOS_ENTRY_STUB emits, whose first instruction is the barrier the fault
   reporter requires there (armv7m_entry_fault_is_threads). */
#if defined(__ARM_ARCH_7M__) || defined(__ARM_ARCH_7EM__) || defined(__ARM_ARCH_8M_MAIN__)
#define KICKOS_ENTRY_BARRIER 1
#define KICKOS_VECTOR(body) body##_dsb
#else
#define KICKOS_ENTRY_BARRIER 0
#define KICKOS_VECTOR(body) body
#endif

    .macro KICKOS_ENTRY_STUB body
    .pushsection .text.\body\()_dsb, "ax", %progbits
    .global \body\()_dsb
    .type \body\()_dsb, %function
    .thumb_func
\body\()_dsb:
    dsb
    b.w     \body
    .size \body\()_dsb, . - \body\()_dsb
    .popsection
    .endm

    .macro KICKOS_CORE_VECTORS_V7M
    .word _estack                    /* 0: initial MSP */
    .word Reset_Handler              /* 1: reset */
    .word NMI_Handler                /* 2 */
    .word HardFault_Handler          /* 3 */
    .word HardFault_Handler          /* 4: MemManage */
    .word HardFault_Handler          /* 5: BusFault */
    .word HardFault_Handler          /* 6: UsageFault */
    .word 0                          /* 7 */
    .word 0                          /* 8 */
    .word 0                          /* 9 */
    .word 0                          /* 10 */
    .word SVC_Handler                /* 11: SVCall */
    .word 0                          /* 12: DebugMonitor */
    .word 0                          /* 13 */
    .word PendSV_Handler             /* 14: PendSV */
    .word KICKOS_VECTOR(SysTick_Handler) /* 15: SysTick */
    .endm

    .macro KICKOS_CORE_VECTORS_V6M
    .word _estack                    /* 0: initial MSP */
    .word Reset_Handler              /* 1: reset */
    .word NMI_Handler                /* 2 */
    .word HardFault_Handler          /* 3 */
    .word 0                          /* 4 */
    .word 0                          /* 5 */
    .word 0                          /* 6 */
    .word 0                          /* 7 */
    .word 0                          /* 8 */
    .word 0                          /* 9 */
    .word 0                          /* 10 */
    .word SVC_Handler                /* 11: SVCall */
    .word 0                          /* 12 */
    .word 0                          /* 13 */
    .word PendSV_Handler             /* 14: PendSV */
    .word SysTick_Handler            /* 15: SysTick */
    .endm

    .macro KICKOS_CORE_VECTORS_V8M
    .word _estack                    /* 0: initial MSP */
    .word Reset_Handler              /* 1: reset */
    .word NMI_Handler                /* 2 */
    .word HardFault_Handler          /* 3 */
    .word HardFault_Handler          /* 4: MemManage */
    .word HardFault_Handler          /* 5: BusFault */
    .word HardFault_Handler          /* 6: UsageFault */
    .word HardFault_Handler          /* 7: SecureFault (armv8-m) */
    .word 0                          /* 8 */
    .word 0                          /* 9 */
    .word 0                          /* 10 */
    .word SVC_Handler                /* 11: SVCall */
    .word 0                          /* 12: DebugMonitor */
    .word 0                          /* 13 */
    .word PendSV_Handler             /* 14: PendSV */
    .word KICKOS_VECTOR(SysTick_Handler) /* 15: SysTick */
    .endm

#endif
