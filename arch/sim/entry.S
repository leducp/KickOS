/* SPDX-License-Identifier: CECILL-C
 * Copyright (c) 2026 Philippe Leduc
 *
 * The passages between a program and the simulator that change the stack: a program's calls run on
 * its thread's kernel stack block, and a thread's first entry leaves that block for its own stack.
 */

    .text

    .macro KICKOS_SIM_CALL name, target
    .globl  \name
    .type   \name, @function
\name:
    .cfi_startproc
    leaq    \target(%rip), %rax
    jmp     sim_enter
    .cfi_endproc
    .size   \name, . - \name
    .endm

    KICKOS_SIM_CALL arch_syscall, kickos_sim_syscall
    KICKOS_SIM_CALL arch_syscall64, kickos_sim_syscall64
    KICKOS_SIM_CALL kickos_host_clock, kickos_sim_host_clock
    KICKOS_SIM_CALL kickos_host_write, kickos_sim_host_write
    KICKOS_SIM_CALL kickos_host_uart_load, kickos_sim_host_uart_load

/* The arguments stay in their registers for the function rax names. A caller already on the block,
 * the kernel itself, stays where it is. */
    .type   sim_enter, @function
sim_enter:
    .cfi_startproc
    pushq   %rbp
    .cfi_def_cfa_offset 16
    .cfi_offset %rbp, -16
    movq    %rsp, %rbp
    .cfi_def_cfa_register %rbp
    movq    kickos_sim_kstack_top(%rip), %r10
    testq   %r10, %r10
    je      2f
    cmpq    kickos_sim_kstack_base(%rip), %rsp
    jb      1f
    cmpq    %r10, %rsp
    jbe     2f
1:  movq    %r10, %rsp
2:  andq    $-16, %rsp
    call    *%rax
    movq    %rbp, %rsp
    popq    %rbp
    .cfi_def_cfa %rsp, 8
    ret
    .cfi_endproc
    .size   sim_enter, . - sim_enter

/* void kickos_sim_enter_user(void (*entry)(void*), void* arg, uintptr_t top, void (*back)(void))
 * Neither returns: `back` ends the thread. */
    .globl  kickos_sim_enter_user
    .type   kickos_sim_enter_user, @function
kickos_sim_enter_user:
    .cfi_startproc
    .cfi_undefined %rip
    movq    %rdi, %rax
    movq    %rsi, %rdi
    movq    %rcx, %rbx
    andq    $-16, %rdx
    movq    %rdx, %rsp
    xorl    %ebp, %ebp
    call    *%rax
    call    *%rbx
    ud2
    .cfi_endproc
    .size   kickos_sim_enter_user, . - kickos_sim_enter_user

    .section .note.GNU-stack, "", @progbits
