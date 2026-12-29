// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// PSP-BOUNDS security gate. Exception entry stacks the HARDWARE frame ABOVE the PSP with the
// pre-exception privilege, so a kernel-aimed PSP faults as MSTKERR before any handler runs. The
// {r4-r11} block pushed BELOW that frame is written in handler mode and refused by nothing, so a
// PSP a few words above a stack's base clears the hardware check and still writes under the
// stack. Stacks share one arena, so the words under a stack base can be a NEIGHBOUR thread's
// granted region.
//
// One image per arm, each arm reachable only through the guard leg it names:
//   0  PSP 32 bytes above stack_lo: the 32-byte hardware frame fits, the 32-byte software block
//      does not. Refusal PendSV, need=32.
//   1  the same hole through the FP window: with FPCA live the frame is 104 and the block 96,
//      so 64 bytes above stack_lo satisfies a bound written for 32 alone. Refusal PendSV,
//      need=96, and a guard that ignores EXC_RETURN bit 4 passes it outright.
//   2  the SECOND site: SVC_Handler pushes the same block through the same PSP, and the slow
//      path's return comes back to it privileged. Refusal SVCall, need = the whole SVC extent;
//      under a stack limit the PSP parks above stack_hi instead, the lower leg being the
//      limit's.
//   3  PSP ABOVE stack_hi, in a granted region above the stack: only the upper-bound leg can
//      refuse it.
//   4  PSP BELOW stack_lo, in a granted region below it: only the lower-bound leg can refuse
//      it. GRANTED, so hardware stacking succeeds and the software push is refused.
//   5  THE LOW EDGE, the one arm that expects the trap to be ACCEPTED: the PSP is placed with
//      exactly the room the SVC site asks for, which is legal because the SVC handler starts
//      the dispatch on the caller's kernel block. The claim is that the syscall RETURNS and the
//      poisoned band below the parked PSP is intact.
//
//   7  a core with a stack limit only: the SVC's own entry stacking violates the limit, and the
//      SVCall that entry left pending must not run in the dying thread's place.
//   8  mode 2 with a higher-priority waker parked on a claimed line, which a debugger asserts
//      while the containment holds the kernel lock. The waker must be what runs next, and the
//      slain thread's exit must not run as it.
//   9  an FP frame that crosses stack_hi: the PSP sits under it, so the integer words land in
//      the stack, and the {s0-s15, FPSCR} words the entry only reserved lie above it, where the
//      lazy save the switcher's own FP push fires would write them. Refusal PendSV.
//  10  a basic frame that crosses stack_hi, its PC and xPSR words above it in a granted pad,
//      where the switch-in's handler-mode scrub would write them. Refusal PendSV.
// On such a core modes 0, 1, 4 and 6 die by STKOF instead, and the wild thread is the entry of a
// program of its own (the same file, KICKOS_PSPGUARD_PEER) so that the fault ends it and not main.
//
// Modes 0, 1, 3, 4, 6, 9 and 10 provoke the switch with a HIGHER-priority ticker, not a fault,
// the store under test being the SWITCHER's; the ticker's counter advancing separates "PendSV
// took the wild PSP" from "the loop merely spun". Modes 2 and 5 trap synchronously.
//
// ARMV6M CARRIES MODES 2, 5, 6, 8 AND 10: its switch residual is {r4-r11} with no EXC_RETURN,
// rebuilt by the epilogue from a literal, so no PSP a thread writes steers an exception return,
// and mode 1 needs an FP frame Cortex-M0 cannot make.

#if defined(__ARM_ARCH) && (__ARM_ARCH >= 7)
#include <kickos/arch/armv7m_trap_stack.h>
#else
#include <kickos/arch/armv6m_trap_stack.h>
#endif
/* KICKOS_KERNEL_STACKS: mode 5's whole premise is the transfer onto the kernel block, and
   the armv6m header has no reason to carry the posture (that arch has one entry design), so
   this app reads it itself. -Wundef makes the fallback load-bearing rather than tidy. */
#if defined(__has_include) && __has_include(<kickos/board_config.h>)
#include <kickos/board_config.h>
#endif
#ifndef KICKOS_KERNEL_STACKS
#define KICKOS_KERNEL_STACKS 0
#endif
#include <kickos/apps/peer_run.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/irq_free.h>
#include <kickos/libc/fmt.h>

#if defined(KICKOS_ARMV7M_SPLIM) && KICKOS_ARMV7M_SPLIM
#define PG_SPLIM 1
#else
#define PG_SPLIM 0
#endif
// The wild thread is the entry thread of a program of its own on a core with a stack limit, which
// KICKOS_PSPGUARD_PEER builds from this file, and a thread of main's task elsewhere.
#ifndef KICKOS_PSPGUARD_PEER
#define KICKOS_PSPGUARD_PEER 0
#endif
#ifndef KICKOS_PSPGUARD_PEER_NAME
#error "KICKOS_PSPGUARD_PEER_NAME must be set by this app's CMakeLists"
#endif
#define PG_WILD_HERE (!PG_SPLIM || KICKOS_PSPGUARD_PEER || KICKOS_PSPGUARD_MODE == 8)
#if KICKOS_PSPGUARD_MODE == 7 && !PG_SPLIM
#error "pspguard mode 7 needs a stack limit register for the SVC entry to violate"
#endif

// An undefined macro evaluates as 0 in the #if ladder below, i.e. as mode 0.
#ifndef KICKOS_PSPGUARD_MODE
#error "KICKOS_PSPGUARD_MODE must be set by this app's CMakeLists"
#endif
#if !defined(__arm__) && !defined(__thumb__)
#error "pspguard moves SP with ARM asm; it must not be built for another ISA"
#endif
#if (KICKOS_PSPGUARD_MODE == 1 || KICKOS_PSPGUARD_MODE == 9) && !defined(__ARM_FP)
#error "pspguard modes 1 and 9 need an FP frame to place; they must not be built soft-float"
#endif
#if KICKOS_PSPGUARD_MODE == 5 && !KICKOS_KERNEL_STACKS
#error "pspguard mode 5 witnesses the transfer onto the kernel block; without the blocks the same sp is refused"
#endif
#if (!defined(__ARM_ARCH) || (__ARM_ARCH < 7)) && KICKOS_PSPGUARD_MODE != 2 \
    && KICKOS_PSPGUARD_MODE != 5 && KICKOS_PSPGUARD_MODE != 6 && KICKOS_PSPGUARD_MODE != 8 \
    && KICKOS_PSPGUARD_MODE != 10
#error "pspguard on armv6m has the synchronous SVC arms, the block arm and the frame-top arm (modes 2, 5, 6, 8 and 10)"
#endif
#if KICKOS_PSPGUARD_MODE == 8 && !KICKOS_KERNEL_STACKS
#error "pspguard mode 8 needs a contained refusal; without the blocks it ends the system"
#endif
#if KICKOS_PSPGUARD_MODE == 6 && !KICKOS_KERNEL_STACKS
#error "pspguard mode 6 parks inside a kernel block; without the blocks there is none to park in"
#endif
#if KICKOS_PSPGUARD_MODE == 6 && KICKOS_HAVE_MPU
#error "pspguard mode 6 needs a board that carves blocks and does NOT enforce: with enforcement the hardware refuses the entry stacking first and the block leg is never reached"
#endif

#if KICKOS_PSPGUARD_MODE == 6
// The RUNNING thread's kernel block top (arch/arch.h), callable from a thread only on a board
// that does not enforce.
extern "C" uintptr_t kickos_fault_stack_top(void);
#endif

// What the kernel carves off the child's stack below its stack_lo (arch/common/sections.ld.h).
extern "C" char const __kickos_tls_carve[];

namespace
{
    // Power of two and at least KICKOS_MIN_STACK_SIZE: under enforcement the child's stack, and
    // the landing pad of modes 3 and 4, are each committed as ONE MPU region, and PMSAv7 can
    // only name a naturally aligned pow2.
    constexpr uint32_t STACK_BYTES = 2048;

#if KICKOS_PSPGUARD_MODE == 0
    constexpr uint32_t SP_OFFSET = 32;
#elif KICKOS_PSPGUARD_MODE == 1
    // 104 (the extended hardware frame) + 64, which a bound written for the 32-byte push takes.
    constexpr uint32_t SP_OFFSET = 168;
    // WHERE A DEFERRED LAZY FP SAVE WOULD LAND. Exception entry from an FPCA-live thread
    // allocates the extended frame below the parked sp and only RESERVES {s0-s15,FPSCR} inside
    // it: FPCCR.LSPACT is set, FPCAR names the reservation, and the write waits for the next FP
    // instruction ANY context executes. Poisoning that reservation and reading it back after an
    // INNOCENT thread has executed FP is what separates "the offender's pending save was
    // discarded" from "it fired later, through a pointer the offender chose".
    constexpr uint32_t HW_FRAME_FP = 104;  // 8 integer words, {s0-s15}, FPSCR, the pad
    // s0 sits above the integer words.
    constexpr uint32_t FP_SAVE_OFF = SP_OFFSET - HW_FRAME_FP + 32u;
    constexpr uint32_t FP_SAVE_LEN = 17u * 4u; // {s0-s15} + FPSCR
    constexpr uint32_t FP_POISON = 0x0FF5A1EDu;
    // What the wild thread leaves in every FP register but s16, its loop counter, for the thread
    // switched in after its containment to find gone.
    constexpr uint32_t FP_LEFT = 0xF1EA0000u;
    struct FpLeft
    {
        uint32_t s[32];
        constexpr FpLeft() : s{}
        {
            for (uint32_t i = 0; i < 32u; i++)
            {
                s[i] = FP_LEFT | i;
            }
        }
    };
    constexpr FpLeft FP_LEFT_BANK{};
    static_assert(FP_SAVE_OFF + FP_SAVE_LEN <= SP_OFFSET,
                  "the reservation must sit under the parked sp, or the loop below writes it");
#if PG_SPLIM
    // The entry violates the limit: SP is set to it and the kill rebuilds a frame there, so only
    // the reservation's words under the limit are the lazy save's alone.
    constexpr uint32_t FP_CHECK_LEN = KICKOS_ARMV7M_SPLIM_ROOM - FP_SAVE_OFF;
    static_assert(FP_SAVE_OFF < KICKOS_ARMV7M_SPLIM_ROOM and FP_CHECK_LEN <= FP_SAVE_LEN,
                  "the reservation must start under the limit for a lazy save to show");
#else
    constexpr uint32_t FP_CHECK_LEN = FP_SAVE_LEN;
#endif
#elif KICKOS_PSPGUARD_MODE == 9
    // How far above stack_hi the SP parks: the extended frame's integer words under stack_hi,
    // its reserved FP words above.
    constexpr uint32_t ABOVE_HI = 104u - 32u;
#elif KICKOS_PSPGUARD_MODE == 10
    // The basic frame lands at stack_hi - 24, its PC word at stack_hi and its xPSR word above.
    constexpr uint32_t ABOVE_HI = 8u;
#elif KICKOS_PSPGUARD_MODE == 6
    // THE BLOCK LEG'S ROOM BOUND, and the one arm whose target is not an offset from stack_lo:
    // it parks the PSP inside the thread's OWN KERNEL BLOCK, four bytes above the block's
    // lowest word. The block leg admits a PSP by range, and without a room bound the switcher
    // then writes the callee block through that pointer, past the canary and into the
    // neighbouring slot's privileged continuation. Computed at run time in wild(), the block
    // top being the running thread's and known only to the kernel.
    constexpr uint32_t SP_OFFSET = 0;
    // WHERE TO PARK, and the hardware decides the floor. Exception entry stacks its frame
    // BELOW the parked PSP with no guard ahead of it, so a park too near the base makes the
    // HARDWARE clobber the canary and the arm measures entry instead of the leg. Park high
    // enough that even an FP-live entry's 104-byte frame clears the block's lowest word, and
    // still deep enough that the PSP the guard then sees is past the leg's room bound.
    // The plain 32-byte frame, this arm touching no FP anywhere. THREE constraints pin the
    // park, and the window between them is narrow enough that each is stated rather than
    // trusted.
    constexpr uint32_t HW_FRAME = 32;
    constexpr uint32_t BLOCK_PARK_UP = 64;
    static_assert(BLOCK_PARK_UP - HW_FRAME > 4,
                  "exception entry would stack through the block's canary before any guard "
                  "runs, and this arm would witness the hardware and not the block leg");
    // The bound the leg enforces, from the same macros switch.S derives BLOCK_PSP_MAX_DROP
    // from, so the two cannot drift apart silently.
#if defined(__ARM_ARCH) && (__ARM_ARCH >= 7)
    constexpr uint32_t PG_NEST_SVCK = KICKOS_ARMV7M_TRAP_NEST_SVCK;
    constexpr uint32_t PG_PENDSV_PUSH = KICKOS_ARMV7M_TRAP_FRAME;
#else
    constexpr uint32_t PG_NEST_SVCK = KICKOS_ARMV6M_TRAP_NEST_SVCK;
    constexpr uint32_t PG_PENDSV_PUSH = KICKOS_ARMV6M_TRAP_FRAME;
#endif
    static_assert(KICKOS_KERNEL_STACK_SIZE - (BLOCK_PARK_UP - HW_FRAME)
                      > KICKOS_KERNEL_STACK_SIZE - PG_NEST_SVCK - 4,
                  "the guarded PSP must sit deeper than the block leg's room bound, or the "
                  "leg accepts it and this arm witnesses nothing");
    // AND THE DAMAGE MUST REACH THE CANARY. A park that leaves the callee block room above the
    // lowest word still reads INTACT when the leg wrongly accepts, which makes the readback
    // below a clause that cannot fail. Measured against the switcher's own push figure.
    static_assert(BLOCK_PARK_UP - HW_FRAME < PG_PENDSV_PUSH + 4,
                  "a wrongly-accepted PSP would save ABOVE the canary, so the readback would "
                  "pass whatever the leg did");
#elif KICKOS_PSPGUARD_MODE == 7
    // The SVC's 32-byte frame would start 16 bytes under the limit.
    constexpr uint32_t SP_OFFSET = KICKOS_ARMV7M_SPLIM_ROOM + 16;
    static_assert(SP_OFFSET >= KICKOS_ARMV7M_SPLIM_ROOM
                      and SP_OFFSET - 32u < KICKOS_ARMV7M_SPLIM_ROOM,
                  "the move must clear the limit and the SVC entry must not");
#elif KICKOS_PSPGUARD_MODE == 2 || KICKOS_PSPGUARD_MODE == 8
#if PG_SPLIM
    // Every entry stacks at or above the limit, so the SVC guard keeps only its upper leg:
    // the PSP parks at the top of a granted pad above stack_hi, as mode 3's does.
#define PG_SVC_ABOVE 1
#elif defined(__ARM_ARCH) && (__ARM_ARCH >= 7)
    // 32 (the hardware frame the SVC stacks) + 32, short of what the SVC site asks.
    constexpr uint32_t SP_OFFSET = 64;
#else
    // The same placement against the 32-byte v6-M block: 32 (the hardware frame) + 24, written
    // 8-aligned because ARMv6-M exception entry clears bit 2 of SP before stacking
    // (CCR.STKALIGN is Read-As-One) and would round an odd multiple of 4 down.
    constexpr uint32_t SP_OFFSET = 32 + KICKOS_ARMV6M_TRAP_FRAME - 8;
#endif
#elif KICKOS_PSPGUARD_MODE == 5
#if defined(__ARM_ARCH) && (__ARM_ARCH >= 7)
    constexpr uint32_t PG_SVC_NEED = KICKOS_ARMV7M_TRAP_NEED_SVC;
#else
    constexpr uint32_t PG_SVC_NEED = KICKOS_ARMV6M_TRAP_NEED_SVC;
#endif
    // The hardware frame (32) plus exactly what the site asks for below it, rounded UP to 8 and
    // given one spare word pair: entry clears bit 2 of SP before stacking on both arches
    // (CCR.STKALIGN Read-As-One), so a 4-mod-8 sp loses a word to that adjustment.
    constexpr uint32_t SP_OFFSET = ((32u + PG_SVC_NEED + 8u + 7u) / 8u) * 8u;
    static_assert(SP_OFFSET - 32u >= PG_SVC_NEED,
                  "the parked sp must leave the SVC site exactly the room it asks for, or "
                  "this arm measures a refusal instead of the acceptance it exists to pin");
    // From stack_lo up to the guarded PSP, which is what a kernel still dispatching on the
    // parked PSP writes FIRST: syscall_dispatch's frame starts there and descends.
    constexpr uint32_t BAND_BYTES = SP_OFFSET - 32u;
    constexpr uint32_t BAND_POISON = 0x5AFEBA5Eu;
    static_assert(BAND_BYTES >= 32u,
                  "a band this narrow could be stepped over by the first frame of a dispatch "
                  "that still ran on the parked PSP");
#endif

    struct Arm
    {
        uintptr_t stack_lo;
        uintptr_t stack_hi;
        uintptr_t target;
#if KICKOS_PSPGUARD_MODE == 6
        // Read by the wild thread before it parks and by main after the refusal, so the verdict
        // needs no kernel constant: the claim is that the word did not MOVE.
        uintptr_t canary_at;
        uint32_t canary_was;
#endif
    };
#if KICKOS_PSPGUARD_MODE == 6
    Arm g_arm = {0, 0, 0, 0, 0};
#if PG_SPLIM
    // The wild program's arm: a block main reserves and grants it, and reads back once it is dead.
    constexpr uint32_t ARM_BLOCK_BYTES = 32;
    static_assert(sizeof(Arm) <= ARM_BLOCK_BYTES, "the arm must fit the block the peer is granted");
#endif
#else
    Arm g_arm = {0, 0, 0};
#endif

    // Big enough for a 2 ms tick to land, bounded so a switcher that never refuses reports its
    // own failure instead of hanging the runner out to the ctest timeout.
    constexpr uint32_t SPIN_LIMIT = 20000000u;

#if PG_WILD_HERE && KICKOS_PSPGUARD_MODE != 2 && KICKOS_PSPGUARD_MODE != 5 \
    && KICKOS_PSPGUARD_MODE != 7 && KICKOS_PSPGUARD_MODE != 8
    volatile uint32_t g_ticks = 0;

    void ticker(void*)
    {
        while (true)
        {
            kos::sleep_for(std::chrono::milliseconds{2});
            g_ticks = g_ticks + 1;
        }
    }
#endif

#if KICKOS_PSPGUARD_MODE == 1 && !KICKOS_PSPGUARD_PEER
    // Runs AFTER containment, on a thread that had nothing to do with the refusal. The FP
    // instruction is the trigger: a lazy save the refused entry left armed fires on the first
    // FP instruction ANY context executes, into the address that entry reserved.
    uint32_t g_fp_seen[32];

    void fpcheck(void* arg)
    {
        __asm volatile("vstmia %0, {s0-s31}" ::"r"(g_fp_seen) : "memory");
        bool leaked = false;
        for (uint32_t i = 0; i < 32u; i++)
        {
            if (i != 16u and g_fp_seen[i] == FP_LEFT_BANK.s[i])
            {
                leaked = true;
            }
        }
        if (leaked)
        {
            kos::print("[pspguard] [fpleak] LEAKED: the thread after the slain one read its FP "
                       "registers\n");
        }
        else
        {
            kos::print("[pspguard] [fpleak] CLEAR: the thread after the slain one read none of "
                       "its FP registers\n");
        }
        Arm const* const a = static_cast<Arm const*>(arg);
        __asm volatile("vmov s0, %0 \n\t"
                       "vadd.f32 s0, s0, s0 \n\t"
                       :
                       : "r"(FP_POISON)
                       : "s0");
        volatile uint32_t const* const fpres =
            reinterpret_cast<volatile uint32_t*>(a->stack_lo + FP_SAVE_OFF);
        bool blown = false;
        for (uint32_t i = 0; i < FP_CHECK_LEN / 4u; i++)
        {
            if (fpres[i] != FP_POISON)
            {
                blown = true;
            }
        }
        if (blown)
        {
            kos::print("[pspguard] [lazyfp] CORRUPTED: a lazy FP save fired through the refused "
                       "frame\n");
            return;
        }
        kos::print("[pspguard] [lazyfp] INTACT: the pending lazy FP save was discarded with the "
                   "thread\n");
    }
#endif

#if PG_WILD_HERE
    void wild(void* arg)
    {
        Arm const* const a = static_cast<Arm const*>(arg);
        char msg[160];

        // SP bits[1:0] are RAZ/WI on both arches (ARM ARM B1.4.1), so there is no
        // word-unaligned PSP for a guard to refuse.
        uint32_t sp_low = 0;
#if defined(__ARM_ARCH) && (__ARM_ARCH >= 7)
        __asm volatile("mov  r1, sp     \n\t"
                       "orr  r2, r1, #3 \n\t"
                       "mov  sp, r2     \n\t"
                       "mov  %0, sp     \n\t"
                       "mov  sp, r1     \n\t"
                       : "=r"(sp_low)
                       :
                       : "r1", "r2");
#else
        // Thumb-1 has no orr immediate, so the mask comes from a movs and the orrs writes the
        // flags. gcc opens every inline block .syntax divided, where those do not assemble.
        __asm volatile(".syntax unified \n\t"
                       "mov  r1, sp     \n\t"
                       "movs r2, #3     \n\t"
                       "orrs r2, r1     \n\t"
                       "mov  sp, r2     \n\t"
                       "mov  %0, sp     \n\t"
                       "mov  sp, r1     \n\t"
                       : "=r"(sp_low)
                       :
                       : "r1", "r2", "cc");
#endif
        ksnprintf(msg, sizeof(msg), "[pspguard] ok - sp low bits read back as %u\n",
                  static_cast<unsigned>(sp_low & 3u));
        kos::print(msg);

#if KICKOS_PSPGUARD_MODE == 6
        // The block top is this thread's own, so it is read HERE and not by main.
        Arm* const aw = static_cast<Arm*>(arg);
        uintptr_t const top = kickos_fault_stack_top();
        if (top == 0 or top <= KICKOS_KERNEL_STACK_SIZE)
        {
            kos::print("[pspguard] ERROR: no kernel block seated, so there is none to park in\n");
            return;
        }
        uintptr_t const base = top - KICKOS_KERNEL_STACK_SIZE;
        // The refusal is CLASSIFIED against the thread's stack bounds, so the arm states the
        // layout it expects instead of letting a moved block report as another leg.
        if (base >= a->stack_lo)
        {
            kos::print("[pspguard] ERROR: the kernel block is not below stack_lo\n");
            return;
        }
        aw->canary_at = base;
        aw->canary_was = *reinterpret_cast<volatile uint32_t*>(base);
        aw->target = base + BLOCK_PARK_UP;
#endif
        uint32_t const target = static_cast<uint32_t>(a->target);
        ksnprintf(msg, sizeof(msg), "[pspguard] arm: mode=%u stack=[0x%x,0x%x) sp=0x%x\n",
                  static_cast<unsigned>(KICKOS_PSPGUARD_MODE),
                  static_cast<unsigned>(a->stack_lo), static_cast<unsigned>(a->stack_hi),
                  static_cast<unsigned>(target));
        kos::print(msg);

#if KICKOS_PSPGUARD_MODE == 1
        // Laid at the NORMAL sp, far above it, so nothing this thread does afterwards writes it.
        volatile uint32_t* const fpres =
            reinterpret_cast<volatile uint32_t*>(a->stack_lo + FP_SAVE_OFF);
        for (uint32_t i = 0; i < FP_SAVE_LEN / 4u; i++)
        {
            fpres[i] = FP_POISON;
        }
#endif
#if KICKOS_PSPGUARD_MODE == 5
        // Laid at the NORMAL sp, so the loop writes nothing into the band it is laying.
        volatile uint32_t* const band = reinterpret_cast<volatile uint32_t*>(a->stack_lo);
        for (uint32_t i = 0; i < BAND_BYTES / 4u; i++)
        {
            band[i] = BAND_POISON;
        }
#endif
#if KICKOS_PSPGUARD_MODE == 2 || KICKOS_PSPGUARD_MODE == 5 || KICKOS_PSPGUARD_MODE == 7 \
    || KICKOS_PSPGUARD_MODE == 8
        // svc_trampoline exits to the STACKED LR, so the return address is arranged here the way
        // arch_syscall_reg does. Nothing may touch memory between the SP move and its restore.
        uint32_t saved = 0;
#if defined(__ARM_ARCH) && (__ARM_ARCH >= 7)
        __asm volatile("mov    %[sv], sp        \n\t"
                       "mov    sp, %[low]       \n\t"
                       "movs   r0, #12          \n\t" // KOS_SYS_MONOTONIC_NOW
                       "adr    r1, 3f           \n\t"
                       "orr    r1, r1, #1       \n\t" // svc_trampoline exits with bx
                       "mov    lr, r1           \n\t"
                       "svc    #0               \n\t"
                       "3:                      \n\t"
                       "mov    sp, %[sv]        \n\t"
                       : [sv] "=&r"(saved)
                       : [low] "r"(target)
                       : "r0", "r1", "r2", "r3", "r12", "lr", "cc", "memory");
#else
        // Thumb-1: adds, orr carrying no immediate, and the .balign is what makes the adr
        // encodable at all, its target being Align(PC,4) + imm8*4. Its pad sits after the svc,
        // so a return that does arrive falls through it to the SP restore.
        __asm volatile(".syntax unified          \n\t"
                       "mov    %[sv], sp        \n\t"
                       "mov    sp, %[low]       \n\t"
                       "movs   r0, #12          \n\t" // KOS_SYS_MONOTONIC_NOW
                       "adr    r1, 3f           \n\t"
                       "adds   r1, #1           \n\t" // svc_trampoline exits with bx
                       "mov    lr, r1           \n\t"
                       "svc    #0               \n\t"
                       ".balign 4               \n\t"
                       "3:                      \n\t"
                       "mov    sp, %[sv]        \n\t"
                       : [sv] "=&r"(saved)
                       : [low] "r"(target)
                       : "r0", "r1", "r2", "r3", "r12", "lr", "cc", "memory");
#endif
#if KICKOS_PSPGUARD_MODE == 5
        // The gate matches this line and both verdicts below, so it reads an answer rather than
        // inferring one from a missing line. The acceptance must stay AHEAD of them.
        kos::print("[pspguard] accepted: the syscall trap ran on the low-edge sp\n");
        bool corrupt = false;
        for (uint32_t i = 0; i < BAND_BYTES / 4u; i++)
        {
            if (band[i] != BAND_POISON)
            {
                corrupt = true;
            }
        }
        if (corrupt)
        {
            kos::print("[pspguard] [lowband] CORRUPTED: the dispatch ran below the parked sp\n");
            return;
        }
        kos::print("[pspguard] [lowband] INTACT: the kernel wrote nothing below the parked sp\n");
        return;
#else
        kos::print("[pspguard] ERROR: the syscall trap accepted a PSP it must refuse\n");
#endif
#else
        volatile uint32_t* const addr = &g_ticks;
        uint32_t before = 0;
        uint32_t saved = 0;
        uint32_t spins = 0;
        uint32_t observed = 0;
        // Nothing may touch memory between the SP move and its restore.
        __asm volatile(
#if !defined(__ARM_ARCH) || (__ARM_ARCH < 7)
            // gcc opens every inline block .syntax divided, where Thumb-1's three-operand
            // ADDS does not assemble. The same line the two v6-M blocks below carry.
            ".syntax unified         \n\t"
#endif
#if KICKOS_PSPGUARD_MODE == 1
            "vldmia %[fl], {s0-s31}  \n\t"
#endif
#if KICKOS_PSPGUARD_MODE == 1 || KICKOS_PSPGUARD_MODE == 9
            "vmov   s16, %[ad]       \n\t" // FPCA set before the SP moves
#endif
            "mov    %[sv], sp        \n\t"
            "mov    sp, %[low]       \n\t"
            // Read once the SP is out of bounds: a tick taken before the move is a legal save.
            "ldr    %[bf], [%[ad]]   \n\t"
            "movs   %[sn], #0        \n\t"
            "1:                      \n\t"
#if KICKOS_PSPGUARD_MODE == 1 || KICKOS_PSPGUARD_MODE == 9
            "vmov   s16, %[sn]       \n\t" // FPCA must still be set when the tick lands
#endif
            "ldr    %[ob], [%[ad]]   \n\t"
            "cmp    %[ob], %[bf]     \n\t"
            "bne    2f               \n\t"
            "adds   %[sn], %[sn], #1 \n\t"
            "cmp    %[sn], %[lim]    \n\t"
            "bne    1b               \n\t"
            "2:                      \n\t"
            "mov    sp, %[sv]        \n\t"
            // "l" on Thumb-1: its cmp/adds reach the low registers only, and the generic
            // "r" lets gcc hand this block an r8-r12 it cannot encode.
#if defined(__ARM_ARCH) && (__ARM_ARCH >= 7)
            : [sv] "=&r"(saved), [sn] "=&r"(spins), [ob] "=&r"(observed), [bf] "=&r"(before)
            : [low] "r"(target), [ad] "r"(addr), [lim] "r"(SPIN_LIMIT)
#if KICKOS_PSPGUARD_MODE == 1
              , [fl] "r"(FP_LEFT_BANK.s)
#endif
#else
            : [sv] "=&l"(saved), [sn] "=&l"(spins), [ob] "=&l"(observed), [bf] "=&l"(before)
            : [low] "l"(target), [ad] "l"(addr), [lim] "l"(SPIN_LIMIT)
#endif
            : "cc", "memory"
#if KICKOS_PSPGUARD_MODE == 1
            , "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "s8", "s9", "s10", "s11", "s12",
              "s13", "s14", "s15", "s16", "s17", "s18", "s19", "s20", "s21", "s22", "s23", "s24",
              "s25", "s26", "s27", "s28", "s29", "s30", "s31"
#elif KICKOS_PSPGUARD_MODE == 9
            , "s16"
#endif
        );

        if (observed == before)
        {
            kos::print("[pspguard] ERROR: no switch landed while the PSP was out of bounds\n");
            return;
        }
        kos::print("[pspguard] ERROR: the switcher saved through a PSP it must refuse\n");
#endif
    }
#endif
}

#if KICKOS_PSPGUARD_PEER
// The wild thread's program: the arm's addresses come as hex arguments, its own ticker beside it.
int main(int argc, char** argv)
{
    if (argc < 4)
    {
        kos::print("[pspguard] ERROR: the peer was started without its arm\n");
        return 1;
    }
    Arm* arm = &g_arm;
#if KICKOS_PSPGUARD_MODE == 6
    if (argc < 5)
    {
        kos::print("[pspguard] ERROR: the peer was started without its arm block\n");
        return 1;
    }
    arm = reinterpret_cast<Arm*>(kickos::apps::hex_arg(argv[4]));
#endif
    arm->stack_lo = kickos::apps::hex_arg(argv[1]);
    arm->stack_hi = kickos::apps::hex_arg(argv[2]);
    arm->target = kickos::apps::hex_arg(argv[3]);
#if KICKOS_PSPGUARD_MODE == 9 || KICKOS_PSPGUARD_MODE == 10
    // The entry's stack ends where the argv block the kernel lays at its top begins, three words
    // under argv itself, and the arm has to straddle that end and not the block's.
    arm->stack_hi = (reinterpret_cast<uintptr_t>(argv) - 3u * sizeof(uintptr_t)) & ~uintptr_t{7};
    arm->target = arm->stack_hi + ABOVE_HI;
#endif
#if KICKOS_PSPGUARD_MODE != 2 && KICKOS_PSPGUARD_MODE != 5 && KICKOS_PSPGUARD_MODE != 7
    kos::thread::Handle const tk = kos::thread::create(ticker, nullptr, "ticker", 20);
    if (not tk.valid())
    {
        kos::print("[pspguard] ERROR: ticker spawn refused\n");
        return 1;
    }
#endif
    wild(arm);
    return 0;
}
#elif KICKOS_PSPGUARD_MODE == 8
namespace
{
    // Masked except while the waker sits in its wait, so nothing on the board fires it. The
    // gate's debugger reads it by this name.
    constexpr int RACE_LINE = KICKOS_IRQ_FREE_BASE;

    volatile uint32_t g_woke = 0;

    void waker(void*)
    {
        kos_cap_t const note = kos::child_cap(0);
        if (kos_notify_bind(note) != 0)
        {
            kos::print("[pspguard] ERROR: the waker cannot bind the notification\n");
            return;
        }
        uint32_t bits = 0;
        (void)kos_notify_wait(1u, KOS_NEVER, &bits);
        g_woke = 1u;
    }
}

int main(int, char**)
{
#if defined(PG_SVC_ABOVE)
    void* const blk_a = kos_ram_alloc(STACK_BYTES);
    void* const blk_b = kos_ram_alloc(STACK_BYTES);
    if (blk_a == nullptr or blk_b == nullptr)
    {
        kos::print("[pspguard] ERROR: arena ram_alloc refused the stack or its landing pad\n");
        return 1;
    }
    void* st = blk_a;
    void* landing = blk_b;
    if (reinterpret_cast<uintptr_t>(blk_b) < reinterpret_cast<uintptr_t>(blk_a))
    {
        st = blk_b;
        landing = blk_a;
    }
    kos_window pad = {reinterpret_cast<uintptr_t>(landing), STACK_BYTES, KOS_WINDOW_MEMORY, 0};
    uint16_t const pad_count = 1;
#else
    void* const st = kos_ram_alloc(STACK_BYTES);
    if (st == nullptr)
    {
        kos::print("[pspguard] ERROR: arena ram_alloc refused (main AUTH_MEMORY seat?)\n");
        return 1;
    }
    kos_window const* const pad_list = nullptr;
    uint16_t const pad_count = 0;
#endif
    g_arm.stack_lo =
        reinterpret_cast<uintptr_t>(st) + reinterpret_cast<uintptr_t>(__kickos_tls_carve);
    g_arm.stack_hi = reinterpret_cast<uintptr_t>(st) + STACK_BYTES;
#if defined(PG_SVC_ABOVE)
    kos_window const* const pad_list = &pad;
    g_arm.target = reinterpret_cast<uintptr_t>(landing) + STACK_BYTES;
#else
    g_arm.target = g_arm.stack_lo + SP_OFFSET;
#endif

    kos::Irq line = kos::Irq::claim(RACE_LINE);
    kos::Notification note = kos::Notification::create();
    if (not line.valid() or not note.valid())
    {
        kos::print("[pspguard] ERROR: no line or notification for the waker\n");
        return 1;
    }
    kos::Notification badged = kos::Notification::badge(note.handle(), 0);
    if (not badged.valid() or line.watch(badged.handle()) != 0)
    {
        kos::print("[pspguard] ERROR: the line cannot signal the notification\n");
        return 1;
    }
    kos_cap_grant const grant = {note.handle(), KOS_CAP_WAIT};
    kos::thread::Handle const wk =
        kos::thread::create_caps(waker, nullptr, "waker", 20, &grant, 1);
    if (not wk.valid())
    {
        kos::print("[pspguard] ERROR: waker spawn refused\n");
        return 1;
    }
    char msg[96];
    ksnprintf(msg, sizeof(msg), "[pspguard] [race] waker parked on line %d\n", RACE_LINE);
    kos::print(msg);
    kos::thread::Handle const w =
        kos::thread::create(wild, &g_arm, "wild", 10, KOS_POLICY_FIFO, std::chrono::nanoseconds{0},
                            st, STACK_BYTES, pad_list, pad_count);
    if (not w.valid())
    {
        kos::print("[pspguard] ERROR: wild spawn refused\n");
        return 1;
    }
    int wild_status = 0;
    (void)w.join(&wild_status);
    // Read before the raise below, which would otherwise answer the question it settles.
    uint32_t const woke_by_then = g_woke;
    if (woke_by_then == 0u)
    {
        (void)line.raise();
    }
    (void)wk.join();
    if (g_woke == 0u)
    {
        kos::print("[pspguard] [race] CORRUPTED: the woken waker never ran\n");
        return 1;
    }
    if (woke_by_then == 0u)
    {
        kos::print("[pspguard] [race] NOT ASSERTED: nothing raised the line during the refusal, "
                   "so main raised it\n");
    }
    else
    {
        kos::print("[pspguard] [race] INTACT: the line taken during the refusal woke the waker "
                   "before the wild thread was gone\n");
    }
    if (wild_status != KOS_EXIT_FAULT)
    {
        kos::print("[pspguard] ERROR: the wild thread did not end as a fault\n");
        return 1;
    }
    kos::print("[pspguard] contained: the wild thread was slain and main outlived it\n");
    return 0;
}
#else
int main(int, char**)
{
#if KICKOS_PSPGUARD_MODE == 10 && !PG_SPLIM
    // ONE block, so the pad lies directly above the stack: the frame's top words land in it.
    void* const blk = kos_ram_alloc(2u * STACK_BYTES);
    if (blk == nullptr)
    {
        kos::print("[pspguard] ERROR: arena ram_alloc refused the stack and its pad\n");
        return 1;
    }
    void* const st = blk;
    void* const landing = static_cast<char*>(blk) + STACK_BYTES;
#elif KICKOS_PSPGUARD_MODE == 3 || KICKOS_PSPGUARD_MODE == 4 || defined(PG_SVC_ABOVE)
    // Allocation order does not place a block: the arena fills an earlier alignment run-up
    // first. The stack and its landing pad are told apart by address.
    void* const blk_a = kos_ram_alloc(STACK_BYTES);
    void* const blk_b = kos_ram_alloc(STACK_BYTES);
    if (blk_a == nullptr or blk_b == nullptr)
    {
        kos::print("[pspguard] ERROR: arena ram_alloc refused the stack or its landing pad\n");
        return 1;
    }
    void* lower = blk_a;
    void* upper = blk_b;
    if (reinterpret_cast<uintptr_t>(blk_b) < reinterpret_cast<uintptr_t>(blk_a))
    {
        lower = blk_b;
        upper = blk_a;
    }
#if KICKOS_PSPGUARD_MODE == 3 || defined(PG_SVC_ABOVE)
    void* const st = lower;
    void* const landing = upper;
#else
    void* const st = upper;
    void* const landing = lower;
#endif
#else
    void* const st = kos_ram_alloc(STACK_BYTES);
#endif
    if (st == nullptr)
    {
        kos::print("[pspguard] ERROR: arena ram_alloc refused (main AUTH_MEMORY seat?)\n");
        return 1;
    }
    g_arm.stack_lo =
        reinterpret_cast<uintptr_t>(st) + reinterpret_cast<uintptr_t>(__kickos_tls_carve);
    g_arm.stack_hi = reinterpret_cast<uintptr_t>(st) + STACK_BYTES;

    // Granted, so hardware stacking into the pad SUCCEEDS and the push below it is refused: the
    // wild thread's own window, or the peer's block.
    void* mem = nullptr;
    uint32_t mem_size = 0;
#if KICKOS_PSPGUARD_MODE == 3 || KICKOS_PSPGUARD_MODE == 4 || defined(PG_SVC_ABOVE)
    mem = landing;
    mem_size = STACK_BYTES;
    g_arm.target = reinterpret_cast<uintptr_t>(landing) + STACK_BYTES;
#elif KICKOS_PSPGUARD_MODE == 10 && !PG_SPLIM
    mem = landing;
    mem_size = STACK_BYTES;
    g_arm.target = g_arm.stack_hi + ABOVE_HI;
#elif KICKOS_PSPGUARD_MODE == 9 || KICKOS_PSPGUARD_MODE == 10
    g_arm.target = g_arm.stack_hi + ABOVE_HI;
#else
    g_arm.target = g_arm.stack_lo + SP_OFFSET;
#endif
#if KICKOS_PSPGUARD_MODE == 6 and PG_SPLIM
    mem = kos_ram_alloc(ARM_BLOCK_BYTES);
    if (mem == nullptr)
    {
        kos::print("[pspguard] ERROR: arena ram_alloc refused the arm block\n");
        return 1;
    }
    mem_size = ARM_BLOCK_BYTES;
#endif

    if (g_arm.target == 0)
    {
        kos::print("[pspguard] ERROR: no arm target computed\n");
        return 1;
    }
#if !PG_SPLIM && KICKOS_PSPGUARD_MODE != 2 && KICKOS_PSPGUARD_MODE != 5 && KICKOS_PSPGUARD_MODE != 7
    kos::thread::Handle const tk = kos::thread::create(ticker, nullptr, "ticker", 20);
    if (not tk.valid())
    {
        kos::print("[pspguard] ERROR: ticker spawn refused\n");
        return 1;
    }
#endif
#if PG_SPLIM
    char arg_text[4][24];
    ksnprintf(arg_text[0], sizeof(arg_text[0]), "%p", reinterpret_cast<void*>(g_arm.stack_lo));
    ksnprintf(arg_text[1], sizeof(arg_text[1]), "%p", reinterpret_cast<void*>(g_arm.stack_hi));
    ksnprintf(arg_text[2], sizeof(arg_text[2]), "%p", reinterpret_cast<void*>(g_arm.target));
#if KICKOS_PSPGUARD_MODE == 6
    ksnprintf(arg_text[3], sizeof(arg_text[3]), "%p", mem);
    char const* const argv[] = {"wild", arg_text[0], arg_text[1], arg_text[2], arg_text[3],
                                nullptr};
#else
    char const* const argv[] = {"wild", arg_text[0], arg_text[1], arg_text[2], nullptr};
#endif
    kos_task_params params = {};
    params.argv = argv;
    params.block = mem;
    params.size = mem_size;
    params.stack = st;
    params.stack_size = STACK_BYTES;
    kos_task_t victim = KOS_TASK_NONE;
    if (kickos::apps::create_peer(KICKOS_PSPGUARD_PEER_NAME, params, &victim) != 0)
    {
        kos::print("[pspguard] ERROR: wild spawn refused\n");
        return 1;
    }
    int wild_status = 0;
    while (kickos::apps::wait_dead(victim, &wild_status, std::chrono::seconds{1}) == -KOS_ETIMEDOUT)
    {
    }
    (void)kos_task_slay(victim);
#if KICKOS_PSPGUARD_MODE == 6
    Arm volatile const* const back = static_cast<Arm volatile const*>(mem);
    g_arm.canary_at = back->canary_at;
    g_arm.canary_was = back->canary_was;
#endif
#else
    kos_window pad = {};
    pad.base = reinterpret_cast<uintptr_t>(mem);
    pad.size = mem_size;
    pad.kind = KOS_WINDOW_MEMORY;
    uint16_t pad_count = 0;
    if (mem != nullptr)
    {
        pad_count = 1;
    }
    kos::thread::Handle const w =
        kos::thread::create(wild, &g_arm, "wild", 10, KOS_POLICY_FIFO, std::chrono::nanoseconds{0},
                            st, STACK_BYTES, &pad, pad_count);
    if (not w.valid())
    {
        kos::print("[pspguard] ERROR: wild spawn refused\n");
        return 1;
    }
    int wild_status = 0;
    (void)w.join(&wild_status);
#endif
#if KICKOS_PSPGUARD_MODE == 5
    // Reached only because the trap was ACCEPTED: a refusal that is not contained ends the
    // system, and a contained one slays the wild thread rather than returning it here.
    return 0;
#else
#if KICKOS_PSPGUARD_MODE == 1
    // THE INNOCENT FP THREAD, spawned only once the join above says containment is done, so
    // the ordering is main's and not a race. It is granted the dead thread's stack as its
    // DOMAIN region because that is the one way to read the reservation: main has no grant on
    // it and faults (MMFSR DACCVIOL), the wild thread that owned it is gone, and the
    // reservation must live where the refused frame put it.
    kos_window stack_window = {};
    stack_window.base = reinterpret_cast<uintptr_t>(st);
    stack_window.size = STACK_BYTES;
    stack_window.kind = KOS_WINDOW_MEMORY;
    kos::thread::Handle const fc =
        kos::thread::create(fpcheck, &g_arm, "fpcheck", 10, KOS_POLICY_FIFO,
                            std::chrono::nanoseconds{0}, nullptr, 0, &stack_window, 1);
    if (not fc.valid())
    {
        kos::print("[pspguard] ERROR: fpcheck spawn refused\n");
        return 1;
    }
    fc.join();
#endif
#if KICKOS_PSPGUARD_MODE == 6
    // THE CANARY, and BOTH directions are clauses. A guard that admitted the in-block PSP wrote
    // the callee block through it, so the block's lowest word moved; a run that never reached
    // the park left canary_at at zero and has witnessed nothing.
    if (g_arm.canary_at == 0)
    {
        kos::print("[pspguard] ERROR: the wild thread never parked inside its block\n");
        return 1;
    }
    uint32_t const now = *reinterpret_cast<volatile uint32_t*>(g_arm.canary_at);
    if (now != g_arm.canary_was)
    {
        kos::print("[pspguard] [kcanary] CORRUPTED: the switcher saved through an in-block PSP\n");
        return 1;
    }
    kos::print("[pspguard] [kcanary] INTACT: the block leg refused the PSP before the save\n");
#endif
    // MAIN OUTLIVING THE REFUSAL IS THE CLAIM, and the join is what carries it: the wild
    // thread reached its death point instead of the whole system reaching one. That the
    // thread died SLAIN and not by returning normally is the wild arm's own verdicts, none of
    // which reached the wire. A backend that does not contain never gets here at all.
    if (wild_status != KOS_EXIT_FAULT)
    {
        kos::print("[pspguard] ERROR: the wild thread did not end as a fault\n");
        return 1;
    }
    kos::print("[pspguard] contained: the wild thread was slain and main outlived it\n");
    return 0;
#endif
}
#endif
