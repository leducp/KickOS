/* SPDX-License-Identifier: CECILL-C
 * Copyright (c) 2026 Philippe Leduc
 *
 * ARMv6-M (Cortex-M0/M0+) context switch and syscall trap: PendSV switch, SVC returning into
 * svc_trampoline in privileged THREAD mode on the calling thread's own KERNEL BLOCK
 * (ctx.kernel_sp), which dispatches there, blocking as a synchronous PendSV. The
 * v6-M subset shapes every sequence here:
 *   - PUSH/POP and load/store multiple reach r0-r7, so r8-r11 are shuffled through
 *     r4-r7 (mov hi<->lo) and r12 (a3) travels via a low register;
 *   - CONTROL.nPRIV is set with movs/bics/orrs, addresses come from ldr =literal, and
 *     conditionals are cmp/branch (v6-M has BFI, MOVW and IT in neither encoding);
 *   - thread returns are always 0xFFFFFFFD, rebuilt on switch-in.
 *
 * Saved frame, low->high on PSP:  [r4 r5 r6 r7 r8 r9 r10 r11][hw frame].
 * ctx.sp -> r4. ctx = {sp@0, npriv@4, resting_npriv@8, stack_lo@12, stack_hi@16}.
 *
 * The saved block IS the IPC leaf's argument array, and the v6-M store of it shuffles r8-r11
 * through r4-r7, so a refusal must put r4-r7 back before the generic path resumes on the real
 * register file.
 */

#include <kickos/arch/armv6m_trap_stack.h>
#include <kickos/sys/image_offsets.h>
/* KICKOS_KERNEL_STACK_SIZE, which PendSV_Handler compares a PSP against. */
#include <kickos/board_config.h>

    .syntax unified
    .thumb
    .section .text.hot.kickos_switch, "ax", %progbits
    .cpu cortex-m0plus

/* struct arch_context field offsets the PSP bounds guard reads as plain displacements.
   arch_armv6m.cc static_asserts offsetof against the same macros. */
    .equ F_CTX_STACK_LO, KICKOS_ARMV6M_CTX_OFF_STACK_LO
    .equ F_CTX_STACK_HI, KICKOS_ARMV6M_CTX_OFF_STACK_HI
    .equ F_CTX_KERNEL_SP, KICKOS_ARMV6M_CTX_OFF_KERNEL_SP
    .equ F_CTX_TRACE_TID, KICKOS_ARMV6M_CTX_OFF_TRACE_TID

    .equ BLOCK_PSP_MAX_DROP, KICKOS_ARMV6M_BLOCK_PSP_MAX_DROP

/* The software block both guarded pushes write below the live PSP: {r4-r11}, eight
   words. A REGISTER COUNT, not a measured depth, and arch_armv6m.cc asserts it against
   the register list it prices. */
    .equ F_TRAP_FRAME, KICKOS_ARMV6M_TRAP_FRAME

/* The frame a switch-in returns through, in a stack a task-mate can write. ARMv6-M leaves a
   return to thread mode with a non-zero stacked IPSR, or a stacked PC with bit 0 set,
   UNPREDICTABLE, so both are cleared here, in handler mode, before the return pops them.
   In:  \f = the frame; clobbers \t. */
    .macro SCRUB_FRAME f, t
    ldr     \t, [\f, #28]
    lsrs    \t, \t, #6
    lsls    \t, \t, #6
    str     \t, [\f, #28]
    ldr     \t, [\f, #24]
    lsrs    \t, \t, #1
    lsls    \t, \t, #1
    str     \t, [\f, #24]
    .endm

/* Rewinds the stacked PC at [r0, #24] to its image's kickos_user_cas load when it lies in
   [cas_start, cas_store] of any header the image table names, and goes to .Lpendsv_ucas_out.
   Clobbers r1, r2, r12 and lr, which the switch-in rebuilds. */
    .macro UCAS_REWIND
    ldr     r1, [r0, #24]           /* the stacked PC */
    ldr     r2, =g_kickos_ucas_span
    ldr     r2, [r2, #4]            /* the highest store of any image */
    cmp     r1, r2
    bhi     .Lpendsv_ucas_out
    ldr     r2, =g_kickos_ucas_span
    ldr     r2, [r2]                /* the lowest load of any image */
    cmp     r1, r2
    blo     .Lpendsv_ucas_out
    ldr     r1, =__kickos_image_table
.Lpendsv_ucas_walk:
    ldr     r2, =__kickos_image_table_end
    cmp     r1, r2
    bhs     .Lpendsv_ucas_out
    mov     r12, r1                 /* the table cursor */
    ldr     r2, [r1]                /* the header */
    mov     lr, r2
    ldr     r1, [r0, #24]           /* the stacked PC */
    adds    r2, #KICKOS_IMAGE_HEADER_OFF_CAS_STORE /* past a v6-M load's immediate */
    ldr     r2, [r2]
    cmp     r1, r2
    bhi     .Lpendsv_ucas_next
    mov     r2, lr
    adds    r2, #KICKOS_IMAGE_HEADER_OFF_CAS_START
    ldr     r2, [r2]
    lsrs    r2, r2, #1
    lsls    r2, r2, #1              /* a stacked PC carries no Thumb bit */
    cmp     r1, r2
    blo     .Lpendsv_ucas_next
    str     r2, [r0, #24]
#if defined(KICKOS_WITNESS_REWIND) && KICKOS_WITNESS_REWIND
    cmp     r1, r2
    beq     .Lpendsv_ucas_out       /* already at the load: nothing moved */
    ldr     r1, =g_kickos_witness_rewinds
    ldr     r2, [r1]
    adds    r2, r2, #1
    str     r2, [r1]
#endif
    b       .Lpendsv_ucas_out
.Lpendsv_ucas_next:
    mov     r1, r12
    adds    r1, #4
    b       .Lpendsv_ucas_walk
    .endm

/* PSP bounds guard, used by both trap sites in this file.
   In:  \need = the room this site's class needs below the PSP;
        r0 = the live PSP, r3 = the running thread's arch_context*.
   Clobbers r1 and r2, both already in the hardware frame and so free here. Leaves \need
   in r2, which .Lpsp_wild reports.
   Falls through only when \need bytes fit between stack_lo and the PSP, and the whole entry
   frame lies below stack_hi: SCRUB_FRAME writes its top two words in handler mode.

   \need is the class figure armv6m_trap_stack.h derives, out of the literal pool: a v6-M
   movs carries an imm8, and a figure can outgrow it.

   NO ALIGNMENT LEG. CCR.STKALIGN is Read-As-One on ARMv6-M, so exception entry clears bit 2
   of the banked SP before stacking and r0 here is an 8-byte-aligned frame base whatever the
   thread wrote to SP.

   \bad is the refusal target, and the two sites pass DIFFERENT ones because the contained
   resume below reuses PendSV's restore half, whose telemetry tail pops a spill only the
   PendSV entry makes. */
    .macro PSP_GUARD need, bad
    ldr     r2, =\need
    ldr     r1, [r3, #F_CTX_STACK_LO]
    cmp     r0, r1
    blo     9f
    subs    r1, r0, r1              /* the room REMAINING below the PSP: a bound written
                                       as psp - need could wrap under stack_lo instead */
    cmp     r1, r2
    blo     9f
    ldr     r1, [r3, #F_CTX_STACK_HI]
    subs    r1, #28                 /* PSP + 32 <= stack_hi */
    cmp     r0, r1
    blo     8f                      /* a PSP above the stack would push into whatever
                                       granted region carried the hardware frame */
9:  b       \bad
8:
    .endm

/* ------------------------------------------------------------------------- */
    .thumb_func
    .global PendSV_Handler
PendSV_Handler:
    ldr     r2, =g_arch_current
    ldr     r3, [r2]                /* outgoing ctx* (0 => first start) */
#if KICKOS_TELEMETRY
    /* The tail emits from this spill and the incoming ctx* it loads, never from a
       re-read of g_arch_next. r2 keeps MSP 8-byte aligned across the later bl. */
    push    {r2, r3}
#endif
    cmp     r3, #0
    beq     1f
    /* --- save outgoing --- */
    mrs     r0, psp
    /* THE PSP IS EITHER STACK, and which one is not a thing to refuse. A thread preempted
       mid-dispatch is running on its own kernel block (svc_trampoline), so its PSP is inside
       [kernel_sp - KICKOS_KERNEL_STACK_SIZE, kernel_sp) and the user-stack bounds below would
       refuse every blocking syscall and kill the thread. The block leg is narrowest on
       purpose: THIS thread's kernel_sp and no other, never the whole array. An unseated block
       reads 0, so the first compare fails and the user-stack legs decide, which is what idle
       takes. An aimed PSP forges no EXC_RETURN either: this arch's epilogue rebuilds it from
       a literal.

       THE ROOM IS PART OF THE RANGE, AND THIS IS THE BOARD THAT PROVES IT. A bare range test
       admits a PSP at the block's base, and the save below then writes THROUGH THE CANARY and
       into the neighbouring slot's privileged continuation. "Every byte below a kernel PSP is
       privileged code's" holds only where the thread cannot aim its own PSP at the block; this
       arch selects ARCH_KERNEL_STACKS_MANDATORY, so microbit carves blocks with NO MPU and the
       thread can. The bound stops BLOCK_PSP_MAX_DROP short of the base. */
    ldr     r1, [r3, #F_CTX_KERNEL_SP]
    subs    r1, r1, r0              /* bytes from the PSP up to the block's top */
    bls     2f                      /* at or above the top, so not on the block */
    ldr     r2, =BLOCK_PSP_MAX_DROP
    cmp     r1, r2
    bls     3f                      /* on this thread's own block, a whole nest still below.
                                       Accepts the EQUAL case: this arch's block has no slack,
                                       so the deepest legal dispatch sits ON the bound. */
2:
    PSP_GUARD KICKOS_ARMV6M_TRAP_NEED_PENDSV, .Lpsp_wild
    /* OFF ITS OWN KERNEL BLOCK A CONTEXT IS SAVED AT ITS RESTING PRIVILEGE, so no privileged
       frame rests in memory a task-mate writes. The one privileged window on a user stack, the
       syscall return between its stack move and its privilege drop, runs correctly demoted.
       Carried on the MSP across the rewind, which takes every low register. */
    ldr     r1, [r3, #8]            /* ctx.resting_npriv */
    b       4f
3:
    mrs     r1, control             /* the CURRENT nPRIV: a thread blocked mid-syscall */
    movs    r2, #1                  /* is privileged and must resume so */
    ands    r1, r2
4:
    push    {r1}
    /* A thread switched out inside an image's kickos_user_cas restartable window resumes at its
       load, or its store lands over whatever the next thread wrote. The bound is INCLUSIVE of
       the store: a stacked PC on it means the store has not run. */
    UCAS_REWIND
.Lpendsv_ucas_out:
    pop     {r1}
    subs    r0, #F_TRAP_FRAME       /* room for r4-r11 */
    str     r0, [r3]                /* outgoing->sp = base */
    stmia   r0!, {r4-r7}            /* [base..+12] = r4-r7 */
    mov     r4, r8
    mov     r5, r9
    mov     r6, r10
    mov     r7, r11
    stmia   r0!, {r4-r7}            /* [base+16..+28] = r8-r11 */
    str     r1, [r3, #4]            /* outgoing->npriv */
1:
/* Also the CONTAINED resume: every word below comes from a literal or from the incoming
   context, so nothing the skipped save half would have left in a register is read here. */
.Lrestore_incoming:
    /* g_arch_next and the deferred MPU stash are ONE pair, written together under the
       kernel lock, and PendSV must consume them as one. A device IRQ preempting between
       the two (every v6-M device line sits at reset priority 0, above PendSV)
       reschedules and replaces BOTH, so an unmasked PendSV can restore one thread's PSP
       and then program the other thread's regions, and the resumed thread faults on its
       own stack. PRIMASK masks PendSV itself, so entry here implies PRIMASK==0 and the
       cpsie below restores the entry state exactly. */
    cpsid   i
    ldr     r2, =g_arch_current
    ldr     r1, =g_arch_next
    ldr     r1, [r1]                /* incoming ctx* */
    str     r1, [r2]                /* g_arch_current = incoming */
    ldr     r0, [r1]                /* base */
    adds    r0, #16
    ldmia   r0!, {r4-r7}            /* r8-r11 values -> r4-r7, r0 -> base+32 */
    mov     r8, r4
    mov     r9, r5
    mov     r10, r6
    mov     r11, r7
    msr     psp, r0                 /* PSP = base+32 = hw frame */
    SCRUB_FRAME r0, r2
    ldr     r0, [r1]                /* reload base */
    ldmia   r0!, {r4-r7}            /* restore r4-r7 */
    ldr     r0, [r1, #4]            /* incoming npriv */
    mrs     r2, control
    movs    r3, #1
    bics    r2, r3                  /* clear nPRIV */
    orrs    r2, r0                  /* set nPRIV */
    msr     control, r2
    isb
#if KICKOS_TELEMETRY
    /* SWITCH completion hook. lr is clobbered by the bl and rebuilt (0xFFFFFFFD) right
       after, so it needs no save. from = 0xFFFF on the first switch. */
    pop     {r2, r3}                /* r3 = outgoing ctx* (r2 = alignment pad) */
    ldr     r1, [r1, #F_CTX_TRACE_TID] /* r1 = to_tid (incoming.trace_tid) */
    ldr     r0, =0xFFFF             /* default from = no-thread */
    cmp     r3, #0
    beq     4f
    ldr     r0, [r3, #F_CTX_TRACE_TID] /* from_tid = outgoing.trace_tid */
4:
    bl      kickos_trace_switch_done /* (r0=from_tid, r1=to_tid) */
#endif
    /* Deferred MPU commit: must run after the physical swap. r4-r11 survive the call, r0-r3
       and r12 reload from the HW frame, and lr is rebuilt below. */
    bl      kickos_arch_mpu_commit
    ldr     r0, =g_arch_current
    ldr     r0, [r0]
    bl      kickos_switch_landed
    cpsie   i                       /* pair consumed; never resume a thread masked */
    ldr     r0, =0xFFFFFFFD         /* EXC_RETURN: thread mode, PSP */
    mov     lr, r0
    bx      lr

/* A syscall with no current thread has no bounds to check, and the generic path below this
   handler still writes through the PSP. The bounds go out as [0, 0), an unseated pair to the
   reporter. Never returns, so r4 is free to carry the target: a v6-M ldr literal cannot reach
   r12, and a plain b is a +-2 KB reach that --gc-sections can outrun. */
.Lsvc_nothread:
    ldr     r1, =KICKOS_ARMV6M_TRAP_NEED_SVC
    movs    r2, #0
    movs    r3, #0
    ldr     r4, =kickos_arm_bad_psp
    bx      r4                      /* (r0=PSP, r1=need, r2=0, r3=0) */

/* The SVC entry alone. r3 is still the outgoing ctx*, which is exactly what the shared tail
   expects to pop, so the spill the PendSV entry made is faked here rather than the pop being
   skipped: a contained refusal IS a physical swap and must emit its switch record, or the
   decoder's from == previous.to continuity check breaks on the next one. r2 is the pad.

   A PSP on the fault exit's frame is the SVCall a faulted entry left behind, taken as the kill
   redirect returned and before the exit ran. It is dropped, not contained: a containment would
   overwrite the kill's record. That frame is on the kernel block and its PC is the exit's. */
.Lpsp_wild_svc:
    ldr     r1, [r3, #F_CTX_KERNEL_SP]
    lsrs    r1, r1, #3
    lsls    r1, r1, #3
    subs    r1, #32                 /* where kickos_arm_fault_frame_at builds the frame */
    cmp     r0, r1
    bne     .Lpsp_wild_svc_contain
    ldr     r1, [r0, #24]           /* the stacked PC */
    ldr     r4, =kickos_thread_fault_exit
    lsrs    r4, r4, #1
    lsls    r4, r4, #1
    cmp     r1, r4
    bne     .Lpsp_wild_svc_contain
    push    {r0, lr}
    bl      kickos_fault_record_svc_dropped
    pop     {r0, r1}
    bx      r1                      /* pops the frame into kickos_thread_fault_exit */
.Lpsp_wild_svc_contain:
#if KICKOS_TELEMETRY
    push    {r2, r3}
#endif

/* The PSP has no room for the software block. stack_lo is read before r3 is overwritten with
   stack_hi, and r4 carries the target for the reason above. */
.Lpsp_wild:
    mov     r1, r2                  /* the figure THIS site asked for, which the guard left
                                       in r2. A literal here would report the switcher's 32
                                       for an SVC refusal that charged the whole extent. */
    ldr     r2, [r3, #F_CTX_STACK_LO]
    ldr     r3, [r3, #F_CTX_STACK_HI]
    ldr     r4, =kickos_arm_bad_psp
    blx     r4                      /* (r0=PSP, r1=need, r2=stack_lo, r3=stack_hi) */
    /* Returns only when the offending thread was contained: it is slain and its next resume
       is claimed, and g_arch_next is the thread to run instead. */
    b       .Lrestore_incoming

/* ------------------------------------------------------------------------- */
    .thumb_func
    .global SVC_Handler
SVC_Handler:
    mrs     r0, psp
    /* Guards BOTH exits from here, at the SVC figure, which is the larger of the two: the
       fastpath below pushes the callee block through this PSP and returns in handler mode,
       while the slow path's return comes back to this PSP PRIVILEGED for a few instructions,
       where a preemption stacks below it. The guard sits above the `cmp #56` that picks the
       arm, so it charges whichever spends more. */
    ldr     r3, =g_arch_current
    ldr     r3, [r3]
    cmp     r3, #0
    beq     .Lsvc_nothread          /* out of line below, and it does not return */
    PSP_GUARD KICKOS_ARMV6M_TRAP_NEED_SVC, .Lpsp_wild_svc
    /* THE SEAM. KOS_SYS_CALL_REG completes here, ahead of the exception return that lands
       in svc_trampoline for the generic dispatch. The leaf decides before it mutates, so a
       null return means nothing was committed and the fall-through carries the whole call. */
    ldr     r1, [r0]                /* the stacked r0 is the syscall number */
    cmp     r1, #56                 /* KOS_SYS_CALL_REG (sys/abi.h) */
    bne     .Lsvc_slow
    /* Two refusals the leaf cannot see, both about the trap rather than the IPC. A mask
       already raised would have to be reinstated on a thread that carries none, and a pended
       PendSV means kernel().current has already moved off the thread whose registers are live
       here, with an uncommitted region stash behind it. SVCall tail-chains ahead of PendSV,
       so entry in that state is reachable. */
    mrs     r1, primask
    cmp     r1, #0
    bne     .Lsvc_slow
    /* The kernel lock IS PRIMASK on v6-M, so masking at the one level there is nests
       exactly: each IrqLock inside the leaf saves 1, masks, and restores 1.
       MASKED BEFORE PENDSVSET IS READ: a device wake between an unmasked read and the mask
       moves kernel().current with the stale word still passing. */
    cpsid   i
    ldr     r1, =0xE000ED04         /* SCB->ICSR */
    ldr     r1, [r1]
    .global kickos_armv6m_svc_pend_read
kickos_armv6m_svc_pend_read:        /* check_callrace.sh pends a device line here */
    ldr     r2, =0x10000000         /* PENDSVSET */
    tst     r1, r2
    bne     .Lsvc_unmask_slow
    /* Save the callee block exactly as PendSV does. That block IS the leaf's argument
       array: args[0] = r4 (the result slot the resuming switch writes), args[1] = r5
       (endpoint cap), args[2] = r6 (packed lengths), args[3..7] = r7-r11 (the payload).
       PSP is not moved, so a refusal below leaves the words as dead scratch under the
       thread's own stack pointer. */
    subs    r0, #F_TRAP_FRAME
    stmia   r0!, {r4-r7}
    mov     r4, r8
    mov     r5, r9
    mov     r6, r10
    mov     r7, r11
    stmia   r0!, {r4-r7}
    subs    r0, #F_TRAP_FRAME       /* r0 = the block base = args */
    push    {r0, lr}                /* the frame base and EXC_RETURN, across the bl */
    bl      kickos_ipc_fastpath
    pop     {r1, r2}
    mov     lr, r2                  /* v6-M pop cannot target LR */
    cmp     r0, #0
    beq     .Lsvc_fp_refused
    /* Taken. r0 = the incoming thread's arch_context*, r1 = the outgoing block base. The
       stacked PC already points past the SVC, so the caller's resume is a plain exception
       return and the switch that resumes it seats the result (sched.cc switch_book).
       The physical swap and the region commit are ONE pair: an interrupt between them
       would resume a thread under another thread's regions. PRIMASK was 0 at entry, so
       the cpsie below restores it. */
    ldr     r2, =g_arch_current
    ldr     r3, [r2]                /* outgoing ctx* (the caller) */
    str     r1, [r3]                /* outgoing->sp = this block */
    str     r0, [r2]                /* g_arch_current = incoming */
    ldr     r1, [r3, #8]            /* resting: only the caller's own code reaches this path */
    str     r1, [r3, #4]
#if KICKOS_TELEMETRY
    push    {r2, r3}                /* outgoing ctx*, across the restore below */
#endif
    ldr     r1, [r0]                /* incoming block base */
    adds    r1, #16
    ldmia   r1!, {r4-r7}            /* r8-r11 values -> r4-r7, r1 -> base+32 */
    mov     r8, r4
    mov     r9, r5
    mov     r10, r6
    mov     r11, r7
    msr     psp, r1                 /* PSP = base+32 = the hw frame */
    SCRUB_FRAME r1, r2
    ldr     r1, [r0]                /* reload base */
    ldmia   r1!, {r4-r7}
    ldr     r1, [r0, #4]            /* incoming npriv */
    mrs     r2, control
    movs    r3, #1
    bics    r2, r3
    orrs    r2, r1
    msr     control, r2
    isb
#if KICKOS_TELEMETRY
    /* SWITCH completion hook: a physically swapped pair that emitted nothing would break
       the decoder's from == previous.to continuity check. The outgoing ctx* is always
       live here, so from_tid is read unconditionally. lr is clobbered by the bl and
       rebuilt below. */
    pop     {r2, r3}                /* r3 = outgoing ctx* */
    ldr     r1, [r0, #F_CTX_TRACE_TID] /* to_tid (incoming.trace_tid) */
    ldr     r0, [r3, #F_CTX_TRACE_TID] /* from_tid */
    bl      kickos_trace_switch_done
#endif
    /* Deferred MPU commit for the incoming thread: the physical swap is done and the
       mask is still up. */
    bl      kickos_arch_mpu_commit
    ldr     r0, =g_arch_current
    ldr     r0, [r0]
    bl      kickos_switch_landed
    cpsie   i                       /* the pair is consumed */
    ldr     r0, =0xFFFFFFFD         /* EXC_RETURN: thread mode, PSP */
    mov     lr, r0
    bx      lr
.Lsvc_fp_refused:
    /* The block store above shuffled r8-r11 through r4-r7, so the caller's r4-r7 survive
       only in the dead words below PSP. The generic path resumes on the register file. */
    ldmia   r1!, {r4-r7}
.Lsvc_unmask_slow:
    cpsie   i
    mrs     r0, psp                 /* PSP never moved; the redirect below wants it back */
.Lsvc_slow:
/* THE TRANSFER, built here in handler mode: the continuation header at the top T of the
   caller's kernel block, and below it the frame the exception return pops into
   svc_trampoline. No word that steers this privileged return is read back from the user
   frame, which a task-mate can rewrite: only the arguments and the caller-return are copied.
   In: r0 = the guarded user frame, lr = EXC_RETURN.

   THE CONTINUATION HEADER, read back by the trampoline after the call:
       [T-16]  a3, the AAPCS fifth argument, which syscall_dispatch reads at [sp], from r12
       [T-12]  a4, the sixth, at [sp+4], from the r4 the stub loaded
       [T-8]   the caller-return this exits to
       [T-4]   the PSP the thread resumes on
   The resume PSP lives HERE and not in a register or a second context field: a blocking
   dispatch has PendSV freeze its continuation BELOW this header, so the header survives the
   block for free, and ctx.sp names whichever stack the thread was preempted on. */
    ldr     r3, =g_arch_current
    ldr     r3, [r3]
    ldr     r3, [r3, #F_CTX_KERNEL_SP]
    cmp     r3, #0
    beq     .Lsvc_nokstack          /* no block to build on, and it does not return */
    push    {r4-r7}                 /* the caller's, back before the return */
    subs    r3, #16
    str     r4, [r3, #4]            /* a4, before r4 is spent */
    ldr     r4, [r0, #28]
    movs    r5, #32                 /* the PSP the thread resumes on, past the popped frame */
    lsrs    r4, r4, #10             /* and the realign word the entry spent: xPSR bit 9 */
    bcc     1f
    adds    r5, #4
1:
    adds    r5, r5, r0
    ldr     r4, [r0, #16]
    ldr     r6, [r0, #20]
    str     r4, [r3, #0]
    str     r6, [r3, #8]
    str     r5, [r3, #12]
    subs    r3, #32                 /* the frame, under the header */
    ldmia   r0!, {r4-r7}            /* r0-r3 */
    stmia   r3!, {r4-r7}
    ldmia   r0!, {r4-r5}            /* r12, lr */
    ldr     r6, =svc_trampoline
    movs    r7, #1
    bics    r6, r7
    ldr     r7, =0x01000000         /* T, and no IPSR or realign bit */
    stmia   r3!, {r4-r7}
    subs    r3, #32
    msr     psp, r3
    pop     {r4-r7}
    mrs     r1, control
    movs    r2, #1
    bics    r1, r2                  /* CONTROL.nPRIV = 0 (privileged) */
    msr     control, r1
    isb
    bx      lr                      /* -> svc_trampoline on the block, r0-r3 the arguments */

/* A thread whose ctx.kernel_sp is 0 reached the syscall path, so the transfer has nowhere to
   build; refusing here replaces a store through 0xFFFFFFF0. In handler mode, so the reporter
   runs on the MSP. r0 is the PSP the thread would have resumed on. Reached through a literal
   for the reason .Lpsp_wild is. */
.Lsvc_nokstack:
    adds    r0, #32
    ldr     r1, =kickos_arm_no_kernel_stack
    bx      r1

/* Entered privileged in THREAD mode on the caller's kernel block, sp at the continuation
   header. The drop to the caller's resting privilege comes AFTER sp is back on the thread's
   own stack: the header is kernel .bss and an unprivileged read of it faults. */
    .thumb_func
    .global svc_trampoline
svc_trampoline:
    bl      syscall_dispatch        /* (r0..r3, [sp]=a3, [sp+4]=a4) -> result in r0:r1 */
    movs    r2, #0
    mov     r12, r2
    ldr     r2, [sp, #8]            /* the caller-return */
    mov     lr, r2
    /* The caller's resting privilege, read here because nothing after the stack move may need
       privilege: a preemption there is saved demoted. r2/r3 ONLY: r0:r1 carry the AAPCS long
       long result out, which leaves no register for the #1 mask, so bit 0 is cleared by a
       shift pair instead of bics. */
    ldr     r3, =g_arch_current
    ldr     r3, [r3]
    ldr     r3, [r3, #8]            /* ctx.resting_npriv */
    ldr     r2, [sp, #12]           /* the resume PSP, read before sp leaves this block */
    mov     sp, r2
kickos_armv6m_svc_drop:
    mrs     r2, control
    lsrs    r2, r2, #1
    lsls    r2, r2, #1              /* CONTROL.nPRIV = 0 */
    orrs    r2, r3                  /* CONTROL.nPRIV = resting privilege */
    msr     control, r2
    isb
    movs    r2, #0                  /* no kernel value but r0:r1 returns to the thread */
    movs    r3, #0
    bx      lr                      /* -> arch_syscall's caller, r0:r1=result */

/* ------------------------------------------------------------------------- */
    .thumb_func
    .global arch_start
arch_start:                         /* r0=boot (ignored), r1=first */
    ldr     r2, =g_arch_current
    movs    r3, #0
    str     r3, [r2]                /* first-start sentinel */
    ldr     r2, =g_arch_next
    str     r1, [r2]
    ldr     r2, =0xE000ED04         /* SCB->ICSR */
    ldr     r3, =0x10000000         /* PENDSVSET */
    str     r3, [r2]
    dsb
    isb
    bx      lr

/* kickos_panic_stack_enter(msg, file, line, top): leave the interrupted stack for the
   reporter's own (arch.h). r0-r2 pass through untouched; r3 is the seat and is reused as the
   branch scratch only AFTER it has been spent.
   PRIMASK before the move, or an exception taken between the two stacks on the stack this
   exists to leave. The reporter is reached through a LITERAL and not `b`: on v6-M an
   unconditional `b` is the T2 encoding, whose range is +/-2 KB, and the target sits in a
   different archive member. Either way it is a BRANCH and not a call, which is what stops the
   -fcallgraph-info walk here and keeps the console tail off every measured chain. */
#if KICKOS_KERNEL_CORES > 1
#error "one kernel over several armv6m cores has no per-core panic seat here"
#endif
    .thumb_func
    .global kickos_panic_stack_enter
kickos_panic_stack_enter:
    cpsid   i
    mov     sp, r3
    ldr     r3, 1f
    bx      r3
    .align 2
1:
    .word   kickos_panic_report

    .end
