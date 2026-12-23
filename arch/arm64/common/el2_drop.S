/* SPDX-License-Identifier: CECILL-C
 * Copyright (c) 2026 Philippe Leduc
 *
 * What of EL2 has to be assembly: the stack and the eret of the drop to EL1, and the vector
 * table with the register frame around its C handler. The rest is el2.cc.
 *
 * Runs untranslated, so it names nothing by an absolute address.
 */

#include <kickos/arch/core_stack.ld.h>
#include <kickos/arch/armv8a_trap_stack.h>

#if KICKOS_ARMV8A_EL2_FRAME + KICKOS_ARMV8A_EL2_DEPTH > KICKOS_ARMV8A_EL2_STACK
#error "the EL2 stack does not hold the EL2 trap frame and its handler"
#endif

    .section .text.init, "ax"

/* x0 = this core's EL2 stack top, physical. At EL2. Returns to its caller at EL1h, DAIF masked,
   SP_EL1 UNKNOWN. Keeps x9 and the callee-saved registers. */
    .global kickos_arm64_el2_drop
    .type kickos_arm64_el2_drop, %function
kickos_arm64_el2_drop:
    mov     sp, x0
    stp     x9, x30, [sp, #-16]!
    bl      kickos_arm64_el2_open
    ldp     x9, x30, [sp], #16
    msr     ELR_EL2, x30
    eret
    .size kickos_arm64_el2_drop, . - kickos_arm64_el2_drop

/* Every register C may change: EL1 takes the exception next and must find them as they were. */
kickos_arm64_el2_trapped:
    stp     x0, x1, [sp, #-KICKOS_ARMV8A_EL2_FRAME]!
    stp     x2, x3, [sp, #16]
    stp     x4, x5, [sp, #32]
    stp     x6, x7, [sp, #48]
    stp     x8, x9, [sp, #64]
    stp     x10, x11, [sp, #80]
    stp     x12, x13, [sp, #96]
    stp     x14, x15, [sp, #112]
    stp     x16, x17, [sp, #128]
    stp     x18, x30, [sp, #144]
    bl      kickos_arm64_el2_trap
    ldp     x18, x30, [sp, #144]
    ldp     x16, x17, [sp, #128]
    ldp     x14, x15, [sp, #112]
    ldp     x12, x13, [sp, #96]
    ldp     x10, x11, [sp, #80]
    ldp     x8, x9, [sp, #64]
    ldp     x6, x7, [sp, #48]
    ldp     x4, x5, [sp, #32]
    ldp     x2, x3, [sp, #16]
    ldp     x0, x1, [sp], #KICKOS_ARMV8A_EL2_FRAME
    eret

    .balign 2048
    .global kickos_arm64_el2_vectors
kickos_arm64_el2_vectors:
    .rept 8                         /* from EL2 itself: there is no level to hand it to */
    .balign 128
    b       .
    .endr
    .balign 128                     /* synchronous, from EL1 or EL0 */
    b       kickos_arm64_el2_trapped
    .rept 7                         /* HCR_EL2 routes no interrupt here, and EL1 is AArch64 */
    .balign 128
    b       .
    .endr
    .balign 2048

    .end
