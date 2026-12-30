/* SPDX-License-Identifier: CECILL-C
 * Copyright (c) 2026 Philippe Leduc
 *
 * __aeabi_read_tp, shared by armv6m and armv7m; neither libc.a nor libgcc.a defines it.
 */

#if KICKOS_TLS

    .syntax unified
    .thumb
    .section .text.__aeabi_read_tp, "ax", %progbits
    .balign 2
    .global __aeabi_read_tp
    .thumb_func
    .type   __aeabi_read_tp, %function

/* Runs UNPRIVILEGED in the calling thread. _impure_ptr holds the running thread's libc state,
 * the base of its stack block: the kernel writes it at every switch-in. The TLS block starts
 * KICKOS_REENT_CARVE above it, and the thread pointer is that block less this image's offset in
 * the link's one thread-local segment (<kickos/sys/image.h>).
 *
 * AEABI restricted clobber: r0, ip, lr and the flags ONLY, so no scratch register may be added
 * here. An armv6m ADDS immediate is eight bits, hence the two halves.
 */
#if KICKOS_REENT_CARVE % 2 != 0 || KICKOS_REENT_CARVE / 2 > 255
#error "__aeabi_read_tp adds KICKOS_REENT_CARVE as two eight-bit immediates"
#endif
__aeabi_read_tp:
    ldr     r0, .Ltls_offset
    negs    r0, r0
    adds    r0, r0, #(KICKOS_REENT_CARVE / 2)
    adds    r0, r0, #(KICKOS_REENT_CARVE / 2)
    mov     ip, r0
    ldr     r0, .Llibc_state
    ldr     r0, [r0]
    add     r0, r0, ip
    bx      lr
    .balign 4
.Ltls_offset:
    .word   __kickos_image_tls_offset
.Llibc_state:
    .word   _impure_ptr
    .size   __aeabi_read_tp, . - __aeabi_read_tp

#endif
