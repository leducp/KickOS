/* SPDX-License-Identifier: CECILL-C
 * Copyright (c) 2026 Philippe Leduc
 *
 * The arm64 boot entry and tail every chip runs. A chip's _start opens with
 * KICKOS_ARM64_BOOT_ENTRY and handles its entry level, which x20 carries to Reset_Handler: an
 * entry at EL2 calls kickos_arm64_el2_drop (el2_drop.S) on the KICKOS_ARM64_EL2_STACK_TOP stack.
 * Once at EL1 with SP on the physical alias of _estack and x9 = __kickos_arm64_va_base, it
 * runs KICKOS_ARM64_BOOT_EL1 (translation regime, MMU, jump to the high half), then
 * KICKOS_ARM64_BOOT_HIGH (the C runtime).
 */

#ifndef KICKOS_ARCH_ARM64_COMMON_BOOT_EL1_INC
#define KICKOS_ARCH_ARM64_COMMON_BOOT_EL1_INC

#include <vmsa.h>
#include <kickos/arch/core_stack.ld.h>

/* The boot/exception stack: top of RAM, 16-byte aligned. */
.macro KICKOS_ARM64_BOOT_SP
    ldr     x0, =_estack
    sub     x0, x0, x9
    mov     sp, x0
.endm

/* x0 = the top of the image's first EL2 stack, the primary's, at its physical address. */
.macro KICKOS_ARM64_EL2_STACK_TOP
    ldr     x0, =__kickos_arm64_el2_stacks
    sub     x0, x0, x9
    add     x0, x0, #KICKOS_ARMV8A_EL2_STACK
.endm

.macro KICKOS_ARM64_BOOT_ENTRY
    ldr     x9, =__kickos_arm64_va_base

    /* Before the first stack write: with SPSel 0 the `mov sp` below loads SP_EL0 and leaves
       SP_ELx uninitialised. The vector table's first four slots are unreachable only while
       SPSel is 1. */
    msr     SPSel, #1
    isb

    /* SP before the EL check, so the refusal path can call C. */
    KICKOS_ARM64_BOOT_SP

    mrs     x20, CurrentEL          /* CurrentEL.EL is bits [3:2]; EL1 == 0b01 */
    lsr     x20, x20, #2
    and     x20, x20, #3
.endm

.macro KICKOS_ARM64_BOOT_EL1
    /* Seated first, so nothing below runs on the firmware's vector base. Physical alias: the
       reporter touches only the console and .rodata. Reseated high in kickos_arm64_boot_high. */
    ldr     x0, =kickos_armv8a_vectors
    sub     x0, x0, x9
    msr     VBAR_EL1, x0
    isb

    /* CPACR_EL1.FPEN resets to TRAPPING, so the C runtime's q-register copies would trap. */
    mov     x0, #(3 << 20)          /* FPEN=0b11: no trapping at either level */
    msr     CPACR_EL1, x0
    isb

    ldr     x0, =MAIR_VALUE
    msr     MAIR_EL1, x0
    ldr     x0, =TCR_VALUE
    msr     TCR_EL1, x0
    /* Both roots are identity-linked, so these literals are already physical. */
    ldr     x0, =kickos_arm64_ident_table
    msr     TTBR0_EL1, x0
    ldr     x0, =kickos_arm64_kernel_table
    msr     TTBR1_EL1, x0

    /* The tables have to be visible to the walker before the walker exists, and a prior
       stage may have left lines for these addresses in the instruction cache. */
    dsb     sy
    isb
    tlbi    vmalle1
    ic      iallu
    dsb     sy
    isb

    ldr     x0, =SCTLR_EL1_VALUE
    msr     SCTLR_EL1, x0
    isb                             /* the next instruction is fetched translated */

    /* TTBR0's identity map is what keeps this section fetching across the write above.
       Through a register: the displacement to the high half exceeds every branch's. */
    ldr     x0, =kickos_arm64_boot_high
    br      x0
.endm

/* Reached through TTBR1; SP and VBAR_EL1 still hold the physical aliases. */
.macro KICKOS_ARM64_BOOT_HIGH
    .section .text.boot_high, "ax"
    .cfi_sections .debug_frame      /* an .eh_frame cannot reach the high half */
    .global kickos_arm64_boot_high
kickos_arm64_boot_high:
    .cfi_startproc
    .cfi_undefined x30
    ldr     x0, =_estack
    mov     sp, x0
    ldr     x0, =kickos_armv8a_vectors
    msr     VBAR_EL1, x0
    isb

    mov     x29, xzr
    mov     x0, x20                 /* the entry level */
    bl      Reset_Handler           /* C runtime + kmain (noreturn) */
.Lhang:
    wfi
    b       .Lhang
    .cfi_endproc
.endm

#endif
