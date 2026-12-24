// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// ARMv7-M arch backend: the arch.h seam parts this profile does not share with ARMv6-M.

#include <kickos/arch/arch.h>
#include "ctx_redirect.h"
#include "../common/fault_resume.h"
#if defined(__ARM_ARCH_8M_MAIN__)
#include "../common/regs_v8m.h"
#endif
#include <kickos/diag.h>
#include <kickos/units.h>

#include "regs.h"
#include <kickos/arch/armv7m_fault_frame.h>
#include "entry_fault.h"
#include <kickos/arch/armv7m_trap_stack.h>
#include <kickos/trace/record.h>

#include <stddef.h> // offsetof
#include <stdint.h>

// A mismatch mislabels every SESSION record.
static_assert(KICKOS_TRACE_ARCH == kickos::trace::ARCH_ARMV7M,
              "KICKOS_TRACE_ARCH does not match ArchId::ARCH_ARMV7M for armv7m");

// switch.S hard-codes these offsets.
static_assert(offsetof(struct arch_context, sp) == 0, "switch.S expects ctx.sp @0");
static_assert(offsetof(struct arch_context, npriv) == 4, "switch.S expects ctx.npriv @4");
static_assert(offsetof(struct arch_context, resting_npriv) == 8,
              "switch.S expects ctx.resting_npriv @8");
// The PSP bounds guard reads these as plain displacements. The telemetry field is last so no
// build posture moves them.
static_assert(offsetof(struct arch_context, stack_lo) == KICKOS_ARMV7M_CTX_OFF_STACK_LO,
              "switch.S reads ctx.stack_lo at KICKOS_ARMV7M_CTX_OFF_STACK_LO");
static_assert(offsetof(struct arch_context, stack_hi) == KICKOS_ARMV7M_CTX_OFF_STACK_HI,
              "switch.S reads ctx.stack_hi at KICKOS_ARMV7M_CTX_OFF_STACK_HI");
// Unconditional even at KICKOS_KERNEL_STACKS 0: the field is in the struct on every build.
static_assert(offsetof(struct arch_context, kernel_sp) == KICKOS_ARMV7M_CTX_OFF_KERNEL_SP,
              "SVC_Handler and PendSV_Handler load ctx.kernel_sp at F_CTX_KERNEL_SP");
static_assert(offsetof(struct arch_context, exc_return) == KICKOS_ARMV7M_CTX_OFF_EXC_RETURN,
              "every switch site saves and reloads EXC_RETURN at F_CTX_EXC_RETURN");

// gas cannot count the registers in an stmdb.
static_assert(KICKOS_ARMV7M_TRAP_FRAME == 8u * sizeof(uint32_t),
              "PSP_GUARD prices {r4-r11}: eight words");
static_assert(KICKOS_ARMV7M_TRAP_FRAME_FP == 16u * sizeof(uint32_t),
              "the FP term prices {s16-s31}: sixteen words");
static_assert(KICKOS_ARMV7M_TRAP_FRAME_MAX
                  == KICKOS_ARMV7M_TRAP_FRAME + KICKOS_ARMV7M_TRAP_FRAME_FP,
              "FRAME_MAX is the worst-case push and is what the red-zone gate scrapes");
// One hoisted guard charges both arms the same figure.
static_assert(KICKOS_ARMV7M_TRAP_NEST_SVC >= KICKOS_ARMV7M_TRAP_FRAME_MAX,
              "the SVC site must cover the fastpath arm's FP-live push, which it guards too");
// The SVC window, derived in armv7m_trap_stack.h.
static_assert(KICKOS_ARMV7M_TRAP_NEST_SVC == KICKOS_ARMV7M_TRAP_FRAME_MAX,
              "the SVC window is the PendSV block under a preempting frame of the entry's own "
              "shape, which lands on the guarded PSP");
#if !KICKOS_KERNEL_STACKS
// The gate scrapes both figures as immediates and cannot catch a drift between them.
static_assert(KICKOS_ARMV7M_TRAP_NEST_SVC_DISPATCH == KICKOS_ARMV7M_TRAP_NEST_SVC + 16 + 4,
              "the unconverted SVC window is the converted one plus the trampoline's store and "
              "the STKALIGN pad a preempting entry spends below a chain of compiler frames");
static_assert(KICKOS_MAX_SPAWN_GRANTS <= 9,
              "KICKOS_ARMV7M_TRAP_KERNEL_DEPTH_SVC holds a spawn staging 9 grants on the "
              "caller's stack, and 10 measure past it: re-measure with "
              "tests/static/check_trap_redzone.sh and raise the figure first");
#endif
#if KICKOS_KERNEL_STACKS
static_assert(KICKOS_ARMV7M_TRAP_NEST_SVCK
                  == 24 + 4 + 104 + KICKOS_ARMV7M_TRAP_FRAME_MAX,
              "the SVCK structural half is the continuation header, the STKALIGN pad, a "
              "preempting hardware frame and the PendSV block that tail-chains below it");
// SVCK counts the panic tail SVC excludes, so it cannot be the smaller; the gate scrapes
// both as immediates.
static_assert(KICKOS_ARMV7M_TRAP_KERNEL_DEPTH_SVCK >= KICKOS_ARMV7M_TRAP_KERNEL_DEPTH_SVC,
              "the tail-counted dispatch depth is below the tail-excluded one");
#if KICKOS_TELEMETRY
static_assert(KICKOS_MAX_SPAWN_GRANTS <= 9,
              "KICKOS_ARMV7M_TRAP_KERNEL_DEPTH_SVCK was measured at a spawn staging 9 grants on "
              "the kernel block: re-measure with tests/static/check_trap_redzone.sh first");
#else
static_assert(KICKOS_MAX_SPAWN_GRANTS <= 12,
              "KICKOS_ARMV7M_TRAP_KERNEL_DEPTH_SVCK was measured at a spawn staging 12 grants on "
              "the kernel block: re-measure with tests/static/check_trap_redzone.sh first");
#endif
#endif
// Handler mode forces SP_main, so everything PendSV_Handler calls runs on the MSP.
static_assert(KICKOS_ARMV7M_TRAP_KERNEL_DEPTH_PENDSV == 0,
              "a nonzero PendSV descent needs roots in tests/static/trap_redzone_roots.txt");
static_assert(KICKOS_ARMV7M_TRAP_NEED_SVC > KICKOS_ARMV7M_TRAP_NEED_PENDSV,
              "the SVC site must charge more than the switcher: its return window stacks on the "
              "PSP privileged");
// The floor must DOMINATE the worst-case red zone, or a thread spawned at the floor passes
// the spawn check and is refused by the guard on every syscall. The hardware spends the entry
// frame ABOVE the PSP before any handler runs, so a floor-sized empty stack offers the guard
// only KICKOS_MIN_STACK_SIZE minus that frame. The guard asks for NEED_SVC unconditionally,
// so the FP-live 104 binds, 72 bytes stricter than needed: the price of not branching on
// FPCA at the SVC site.
static_assert(KICKOS_MIN_STACK_SIZE
                  >= KICKOS_ARMV7M_TRAP_NEED_SVC + KICKOS_ARMV7M_TRAP_ENTRY_FRAME,
              "KICKOS_MIN_STACK_SIZE is below the armv7m syscall red zone plus the "
              "exception frame entry spends above it: raise the per-arch default in "
              "Kconfig, never the red zone, which is a measurement");

static_assert(KICKOS_PANIC_STACK_SIZE >= KICKOS_ARMV7M_PANIC_FRAME + KICKOS_ARMV7M_PANIC_DEPTH,
              "KICKOS_PANIC_STACK_SIZE is below what this arch's panic reporter descends");

#if KICKOS_ARMV7M_SPLIM
static_assert(KICKOS_ARMV7M_IDLE_FRAME
                  == 4 + KICKOS_ARMV7M_TRAP_ENTRY_FRAME + KICKOS_ARMV7M_SPLIM_ROOM,
              "idle's frame term is the STKALIGN pad, a hardware frame and the limit's room");
#elif defined(__ARM_FP)
static_assert(KICKOS_ARMV7M_IDLE_FRAME
                  == 4 + KICKOS_ARMV7M_TRAP_ENTRY_FRAME + KICKOS_ARMV7M_TRAP_FRAME_MAX,
              "idle's frame term is the STKALIGN pad, a hardware frame and the PendSV block");
#else
static_assert(KICKOS_ARMV7M_IDLE_FRAME
                  == 4 + KICKOS_ARMV7M_TRAP_ENTRY_FRAME + KICKOS_ARMV7M_TRAP_FRAME,
              "idle's frame term is the STKALIGN pad, a hardware frame and the PendSV block");
#endif
static_assert(KICKOS_IDLE_STACK_SIZE % 8 == 0,
              "arch_context_init rounds the stack top down to 8, which the idle figure does "
              "not price");
static_assert(KICKOS_IDLE_STACK_SIZE >= KICKOS_ARMV7M_IDLE_FRAME + KICKOS_ARMV7M_IDLE_DEPTH,
              "KICKOS_IDLE_STACK_SIZE cannot hold an interrupt and the switch it pends below "
              "idle's own frames");

static_assert(KICKOS_KERNEL_STACK_SIZE % 8 == 0,
              "KICKOS_KERNEL_STACK_SIZE must be a multiple of 8 on this arch, or a "
              "kernel stack's top does not land on the alignment every frame on it "
              "assumes");
#if KICKOS_KERNEL_STACKS
// PendSV_Handler loads the size with movw.
static_assert(KICKOS_KERNEL_STACK_SIZE <= 0xFFFF,
              "PendSV_Handler's kernel-block leg loads KICKOS_KERNEL_STACK_SIZE with movw");
// The lowest word of the block is the overflow canary (kernel/thread/thread.cc), so the
// requirement must fit ABOVE it. Both sides resolve per KICKOS_TELEMETRY; a board raising one
// without the other fails here.
//
// EXITK is the fault and slay stubs on the kernel block. The kstacks=0 fallback below must
// stay outside this #if: it is false on the boards that fallback describes.
static_assert(KICKOS_KERNEL_STACK_SIZE - sizeof(uint32_t)
                  >= KICKOS_ARMV7M_TRAP_NEST_EXIT + KICKOS_ARMV7M_TRAP_KERNEL_DEPTH_EXITK,
              "the kernel block cannot hold the relocated death path plus its canary word");
static_assert(KICKOS_KERNEL_STACK_SIZE - sizeof(uint32_t) >= KICKOS_ARMV7M_TRAP_NEED_SVCK,
              "KICKOS_KERNEL_STACK_SIZE is below the armv7m syscall kernel-stack "
              "requirement plus its canary word: raise the per-arch default in Kconfig, "
              "never the depth, which is a measurement");
// The PSP PendSV sees under the deepest dispatch: the continuation header, the dispatch, the
// STKALIGN pad and the FP-extended hardware frame of the interrupt that preempted it.
static_assert(KICKOS_ARMV7M_BLOCK_PSP_MAX_DROP
                  >= 24 + KICKOS_ARMV7M_TRAP_KERNEL_DEPTH_SVCK + 4 + 104,
              "PendSV's block leg refuses a PSP the deepest legal dispatch preempted reaches");
#endif
#if !KICKOS_KERNEL_STACKS
static_assert(KICKOS_MIN_STACK_SIZE
                  >= KICKOS_ARMV7M_TRAP_NEST_EXIT + KICKOS_ARMV7M_TRAP_KERNEL_DEPTH_EXIT,
              "the spawn floor cannot hold the death path where no kernel block is seated");
#endif
static_assert(KICKOS_ARMV7M_RESULT_DEFERRED == ARCH_USER_STORE_CHECKED,
              "arch_ctx_set_syscall_result defers exactly where the switch-in seats");
#if KICKOS_ARMV7M_RESULT_DEFERRED
static_assert(offsetof(struct arch_context, result) == KICKOS_ARMV7M_CTX_OFF_RESULT
                  and offsetof(struct arch_context, result_owed)
                          == KICKOS_ARMV7M_CTX_OFF_RESULT_OWED,
              "switch.S seats a deferred result from F_CTX_RESULT under F_CTX_RESULT_OWED");
#endif
#if defined(KICKOS_TELEMETRY) && KICKOS_TELEMETRY
static_assert(offsetof(struct arch_context, trace_tid) == KICKOS_ARMV7M_CTX_OFF_TRACE_TID,
              "switch.S telemetry hook reads ctx.trace_tid at F_CTX_TRACE_TID");
#endif
#if KICKOS_ARMV7M_SPLIM != (defined(__ARM_ARCH_8M_MAIN__) || defined(__ARM_ARCH_8_1M_MAIN__))
#error "the chip file's stack_limit disagrees with the compiler's ARMv8-M Mainline target"
#endif
#if KICKOS_ARMV7M_SPLIM
static_assert(offsetof(struct arch_context, splim) == KICKOS_ARMV7M_CTX_OFF_SPLIM,
              "switch.S saves and restores PSPLIM at F_CTX_SPLIM");
static_assert(KICKOS_ARMV7M_SPLIM_ROOM >= KICKOS_ARMV7M_TRAP_FRAME_MAX + sizeof(uint32_t)
                  and KICKOS_ARMV7M_SPLIM_ROOM % 8 == 0,
              "a limit must leave the unchecked PendSV block and the kernel block's canary "
              "above the base, on the registers' 8-byte granule");
static_assert(KICKOS_KERNEL_STACK_SIZE - KICKOS_ARMV7M_SPLIM_ROOM <= 0xFFFF,
              "SVC_Handler loads the block's limit offset with movw");
#endif
static_assert(kickos::armv7m::PRIO_LOCK_BASEPRI == 0x20,
              "SVC_Handler's fastpath raises this level as a literal");

namespace
{
    using namespace kickos::arm;
    using namespace kickos::armv7m;
}

extern "C"
{
    // An unprivileged thread whose entry returns cannot run kickos_thread_return: with
    // nPRIV=1 the BASEPRI write in IrqLock is a no-op and the SCS write in arch_switch
    // BusFaults. This one traps out via the exit syscall.
    extern void (*kickos_image_thread_return)(void);

    extern uint32_t SystemCoreClock;
}

namespace
{
    using namespace kickos::units; // _s == 1e9 ns

    inline uint64_t ns_to_cycles(uint64_t ns)
    {
        uint64_t f = SystemCoreClock;
        return (ns * f) / 1_s;
    }
}

extern "C"
{

// --- Context init: fabricate a first-switch-in frame -----------------------
void arch_context_init(struct arch_context* ctx,
                       void (*entry)(void*), void* arg,
                       void* stack_base, size_t stack_size,
                       int privileged)
{
    uintptr_t top = reinterpret_cast<uintptr_t>(stack_base) + stack_size;
    top &= ~static_cast<uintptr_t>(7); // AAPCS: 8-byte aligned stack
    uint32_t* sp = reinterpret_cast<uint32_t*>(top);

    uint32_t ret = reinterpret_cast<uint32_t>(kickos_thread_return);
    if (not privileged)
    {
        ret = reinterpret_cast<uint32_t>(kickos_image_thread_return);
    }

    *(--sp) = 0x01000000u;                                    // xPSR (Thumb bit)
    *(--sp) = reinterpret_cast<uint32_t>(entry) & ~1u;        // PC = entry
    *(--sp) = ret;                                            // LR: entry returns here
    *(--sp) = 0;                                              // r12
    *(--sp) = 0;                                              // r3
    *(--sp) = 0;                                              // r2
    *(--sp) = 0;                                              // r1
    *(--sp) = reinterpret_cast<uint32_t>(arg);               // r0 = arg

    for (int i = 0; i < 8; i++)
    {
        *(--sp) = 0; // r11..r4
    }

    ctx->sp = reinterpret_cast<uint32_t>(sp);
    ctx->exc_return = 0xFFFFFFFDu; // thread mode, PSP, non-FP frame
    // CONTROL.nPRIV: 0 = privileged, 1 = unprivileged.
    uint32_t npriv = 1;
    if (privileged)
    {
        npriv = 0;
    }
    ctx->npriv = npriv;
    ctx->resting_npriv = npriv;
#if KICKOS_ARMV7M_RESULT_DEFERRED
    ctx->result_owed = 0;
#endif

    // The PSP guard in PendSV and SVC_Handler checks against these; `top` is the aligned
    // high edge.
    ctx->stack_lo = reinterpret_cast<uint32_t>(stack_base);
    ctx->stack_hi = static_cast<uint32_t>(top);
#if KICKOS_ARMV7M_SPLIM
    ctx->splim = ((ctx->stack_lo + 7u) & ~7u) + KICKOS_ARMV7M_SPLIM_ROOM;
#endif

    // ctx->kernel_sp IS UNTOUCHED: thread_create seats it before this call, and zero is its
    // no-block marker.
}

// The rebuilt context carries EXC_RETURN 0xFFFFFFFD (thread mode, PSP, NON-FP frame), so
// the rebuild also RESETS the frame format: a thread that had an extended FP frame stacked
// resumes on a plain 8-word one. Sound only because every frame it held is discarded here.
void arch_ctx_redirect(struct arch_context* ctx, void (*entry)(void* arg),
                       void* stack_base, size_t stack_size)
{
    arch_ctx_redirect_to_block(ctx, entry, stack_base, stack_size);
}

// --- Critical section: raise BASEPRI to the kernel lock threshold -----------
[[gnu::hot]]
arch_irq_state_t arch_irq_save(void)
{
    uint32_t prev;
    __asm volatile("mrs %0, basepri" : "=r"(prev));
    // A lower BASEPRI masks more, 0 masks nothing. Already at least as strong as the lock:
    // skip the write; a weaker prev (a device band 0x30) still raises to the lock.
    if (prev != 0 and prev <= PRIO_LOCK_BASEPRI)
    {
        return prev;
    }
    __asm volatile("msr basepri, %0" ::"r"(PRIO_LOCK_BASEPRI) : "memory");
    // Raising BASEPRI is not self-synchronizing: an interrupt could otherwise be taken under
    // the OLD mask.
    __asm volatile("dsb" ::: "memory");
    __asm volatile("isb" ::: "memory");
    return prev;
}

// --- Monotonic clock ---------------------------------------------------------
// arch_clock_now is the chip's, over a dedicated peripheral timer: the DWT is debug-domain
// (gated by DEMCR.TRCENA, lockable on Cortex-M7, absent under QEMU). A board omitting it fails
// at link time rather than hanging on its first sleep.

// --- Fault reporting ----------------------------------------------------------
#ifndef KICKOS_PANIC_DUMP
#define KICKOS_PANIC_DUMP 1
#endif
}

namespace kickos
{
    void kprintf(char const* fmt, ...);
    void kpanic(char const* msg) __attribute__((noreturn));
}
extern "C" void kpanic_enter(void);
extern "C" void kfault_terminate(void) __attribute__((noreturn));
#if defined(KICKOS_SPLIM_PLANT_MSP)
extern "C" void kickos_splim_plant_report(void);
#endif

extern "C"
{

// Whether the frame the fault left may be read: stacked whole, inside the thread's own stack.
static bool armv7m_user_frame_trusted(void const* frame, uint32_t cfsr)
{
#if KICKOS_ARMV7M_SPLIM
    uint32_t psplim;
    __asm volatile("mrs %0, psplim" : "=r"(psplim));
    if (armv7m_stkof_frame_clamped(cfsr, reinterpret_cast<uintptr_t>(frame), psplim))
    {
        return false;
    }
#endif
    // Neither test subsumes the other: the CFSR bits catch a stacking abort whose SP was still
    // in range, the bounds a frame written in full at a wild SP, which sets no CFSR bit at all.
    return armv7m_fault_frame_readable(cfsr)
        and kickos_fault_frame_trusted(frame, ARMV7M_BASIC_FRAME_BYTES);
}

// CONTROL.nPRIV and NOT ctx.resting_npriv: syscall dispatch runs PRIVILEGED in thread mode
// (switch.S svc_trampoline) on behalf of a user thread, so a fault there is a kernel bug.
// Exception entry does not modify CONTROL, so reading it here gives the privilege at fault
// time. Thread mode on the PSP is the reporter's EXC_RETURN test, never the stacked IPSR.
//
// The frame is never what decides: the exit is built whole at kickos_fault_stack_top. A null
// frame is a fault taken from Non-secure state, whose frame went to a stack the thread's Secure
// context does not name.
bool arch_fault_is_user_thread(void* frame)
{
    uint32_t control;
    __asm volatile("mrs %0, control" : "=r"(control));
    if ((control & 1u) == 0u)
    {
        return false;
    }
    (void)frame;
    return kickos_arm_fault_exit_top() != 0;
}

// The address a fault's record names, and the unit that latched it where the core did not.
static char const* armv7m_fault_addr(uint32_t cfsr, uintptr_t* addr, int* addr_valid)
{
    *addr = 0;
    *addr_valid = 0;
    // Taken whatever the core latched: a chip latch left set labels the NEXT thread's fault.
    uintptr_t chip_addr = 0;
    char const* const chip_unit = arch_fault_chip_addr(&chip_addr);
    // MMFAR/BFAR hold a stale address unless the matching VALID bit is set.
    if (cfsr & ARMV7M_CFSR_MMARVALID)
    {
        *addr = kickos::arm::reg32(SCB_MMFAR);
        *addr_valid = 1;
    }
    else if (cfsr & ARMV7M_CFSR_BFARVALID)
    {
        *addr = kickos::arm::reg32(SCB_BFAR);
        *addr_valid = 1;
    }
    else if (chip_unit != nullptr and armv7m_chip_addr_explains(cfsr))
    {
        *addr = chip_addr;
        *addr_valid = 1;
        return chip_unit;
    }
    return nullptr;
}

void arch_fault_redirect_to_exit(void* frame)
{
    uint32_t const cfsr = kickos::arm::reg32(SCB_CFSR);
    uint32_t const hfsr = kickos::arm::reg32(SCB_HFSR);
    uintptr_t addr = 0;
    int addr_valid = 0;
    char const* const addr_unit = armv7m_fault_addr(cfsr, &addr, &addr_valid);
    uint32_t* const f = static_cast<uint32_t*>(frame);
    if (frame == nullptr)
    {
#if defined(__ARM_ARCH_8M_MAIN__)
        // The Non-secure MPU refused it, its fault escalated here, or a Secure attribution did.
        // The SFSR is no witness of which: this entry's own stacking to a Non-secure stack in
        // Secure memory sets AUVIOL beside a Non-secure fault too.
        uint32_t const sfsr = kickos::arm::reg32(ARMV8M_SFSR);
        uint32_t const cfsr_ns = kickos::arm::reg32(ARMV8M_CFSR_NS);
        if (cfsr_ns != 0u)
        {
            kickos_fault_record_no_pc("CFSR_NS", cfsr_ns, 0, 0);
        }
        else
        {
            uintptr_t sfar = 0;
            int sfar_valid = 0;
            if ((sfsr & ARMV8M_SFSR_SFARVALID) != 0u)
            {
                sfar = kickos::arm::reg32(ARMV8M_SFAR);
                sfar_valid = 1;
            }
            kickos_fault_record_no_pc("SFSR", sfsr, sfar, sfar_valid);
        }
        kickos::arm::reg32(ARMV8M_CFSR_NS) = cfsr_ns;
#endif
    }
    else if (armv7m_user_frame_trusted(frame, cfsr))
    {
        if ((cfsr & ARMV7M_CFSR_IMPRECISERR) != 0u) // the stacked PC is past the faulting store
        {
            kickos_fault_record_unverified_pc("CFSR", cfsr, f[6], addr, addr_valid);
        }
        else
        {
            kickos_fault_record("CFSR", cfsr, f[6], addr, addr_valid);
        }
    }
    else
    {
        kickos_fault_record_no_pc("CFSR", cfsr, addr, addr_valid);
    }
    if (addr_unit != nullptr)
    {
        kickos_fault_record_addr_unit(addr_unit);
    }
    // A stacking abort leaves the derived fault or the original exception pending (ARMv7-M ARM
    // B1.5.11, DerivedLateArrival), and an imprecise BusFault taken over an SVC's entry leaves the
    // SVCall pending; either would be taken on the exit's frame, privileged. Every fault runs at
    // priority 0 and only thread code executes SVC, so whatever is pending here is the dying
    // thread's own.
    uint32_t const shcsr = kickos::arm::reg32(SCB_SHCSR);
    if ((shcsr & SHCSR_SVCALLPENDED) != 0u)
    {
        kickos_fault_record_svc_dropped();
    }
    kickos::arm::reg32(SCB_SHCSR) = shcsr & ~(SHCSR_USGFAULTPENDED | SHCSR_MEMFAULTPENDED
                                              | SHCSR_BUSFAULTPENDED | SHCSR_SVCALLPENDED);
    // Write-1-to-clear and sticky: a bit left set mislabels the NEXT thread's fault.
    kickos::arm::reg32(SCB_CFSR) = cfsr;
    kickos::arm::reg32(SCB_HFSR) = hfsr;
#if defined(__ARM_ARCH_8M_MAIN__)
    if (security_extension_implemented())
    {
        kickos::arm::reg32(ARMV8M_SFSR) = kickos::arm::reg32(ARMV8M_SFSR);
    }
#endif

    uint32_t const top = kickos_arm_fault_exit_top();
#if defined(__ARM_FP)
    // The built frame is a basic one, so a lazy save this thread left pending at FPCAR
    // would fire later through a pointer into its user stack.
    kickos::arm::reg32(FPU_FPCCR) &= ~FPU_FPCCR_LSPACT;
    __asm volatile("dsb\n\tisb" ::: "memory");
    // The exit carries no FP state, so no switch away from it clears the dead thread's.
    __asm volatile("mov r12, #0\n\t"
                   "vmov s0, s1, r12, r12\n\t"
                   "vmov s2, s3, r12, r12\n\t"
                   "vmov s4, s5, r12, r12\n\t"
                   "vmov s6, s7, r12, r12\n\t"
                   "vmov s8, s9, r12, r12\n\t"
                   "vmov s10, s11, r12, r12\n\t"
                   "vmov s12, s13, r12, r12\n\t"
                   "vmov s14, s15, r12, r12\n\t"
                   "vmov s16, s17, r12, r12\n\t"
                   "vmov s18, s19, r12, r12\n\t"
                   "vmov s20, s21, r12, r12\n\t"
                   "vmov s22, s23, r12, r12\n\t"
                   "vmov s24, s25, r12, r12\n\t"
                   "vmov s26, s27, r12, r12\n\t"
                   "vmov s28, s29, r12, r12\n\t"
                   "vmov s30, s31, r12, r12\n\t"
                   "vmsr fpscr, r12\n\t"
                   :
                   :
                   : "r12", "memory");
#endif
#if KICKOS_ARMV7M_SPLIM
    uint32_t limit;
    __asm volatile("mrs %0, psplim" : "=r"(limit));
    if (kickos_fault_frame_on_kernel_stack(reinterpret_cast<void const*>(top - 4u), 4u))
    {
        limit = top - KICKOS_KERNEL_STACK_SIZE + KICKOS_ARMV7M_SPLIM_ROOM;
    }
    __asm volatile("msr psplim, %0" ::"r"(limit) : "memory");
#endif
    kickos_arm_fault_frame_at(top);
    kickos_arm_fault_resume_privileged();
}

// Nonzero once a deferred fault owes the running thread's claim, which PendSV_Handler fires and
// clears after it saves that thread's context.
volatile uint32_t g_arch_fault_owed = 0;

// A fault over an entry that ran only its barrier, from the unprivileged thread on the PSP, is
// that thread's: recorded against it and its death deferred, so the entry it preempted finishes.
// `frame` is the preempted handler's, on the MSP.
static bool armv7m_defer_entry_fault(uint32_t const* frame)
{
    uint32_t const cfsr = kickos::arm::reg32(SCB_CFSR);
    uint32_t const hfsr = kickos::arm::reg32(SCB_HFSR);
    uint32_t control;
    __asm volatile("mrs %0, control" : "=r"(control));
    uint32_t const ipsr = frame[7] & 0x1FFu;
    if (ipsr < ARMV7M_EXC_SVCALL or ipsr >= 16u + KICKOS_MAX_IRQ)
    {
        return false;
    }
    uint32_t const entry =
        reinterpret_cast<uint32_t const*>(kickos::arm::reg32(SCB_VTOR))[ipsr];
    if (entry == 0u)
    {
        return false;
    }
    uint16_t const* const code = reinterpret_cast<uint16_t const*>(entry & ~1u);
    uint32_t const entry_code =
        static_cast<uint32_t>(code[0]) | (static_cast<uint32_t>(code[1]) << 16);
    if (not armv7m_entry_fault_is_threads(cfsr, hfsr, control, ipsr, frame[6], frame[5], entry,
                                          entry_code))
    {
        return false;
    }
    // Ahead of the record, whose address read consumes a chip latch the panic dump would print.
    if (not kickos_fault_defer_kill())
    {
        return false;
    }
    uintptr_t addr = 0;
    int addr_valid = 0;
    char const* const addr_unit = armv7m_fault_addr(cfsr, &addr, &addr_valid);
    uint32_t psp;
    __asm volatile("mrs %0, psp" : "=r"(psp));
    uint32_t const* const thread_frame = reinterpret_cast<uint32_t const*>(psp);
    if (armv7m_user_frame_trusted(thread_frame, cfsr))
    {
        kickos_fault_record("CFSR", cfsr, thread_frame[6], addr, addr_valid);
    }
    else
    {
        kickos_fault_record_no_pc("CFSR", cfsr, addr, addr_valid);
    }
    if (addr_unit != nullptr)
    {
        kickos_fault_record_addr_unit(addr_unit);
    }
    kickos_fault_record_at_entry(ipsr);
    // Write-1-to-clear and sticky: a bit left set mislabels the NEXT thread's fault.
    kickos::arm::reg32(SCB_CFSR) = cfsr;
    g_arch_fault_owed = 1u;
    kickos::arm::reg32(SCB_ICSR) = ICSR_PENDSVSET;
    return true;
}

// `frame` points at the hardware-stacked exception frame {r0,r1,r2,r3,r12,lr,pc,xPSR};
// `exc_return` is the EXC_RETURN in LR, whose bit 2 selects the pre-fault stack.
// Returns only when the faulting thread was contained, with the EXC_RETURN its handler's
// exception return must take.
#if KICKOS_ARMV7M_SPLIM
// `limit` is that stack's limit register as the fault found it.
uint32_t kickos_armv7m_fault_report(uint32_t* frame, uint32_t exc_return, uint32_t limit)
#else
uint32_t kickos_armv7m_fault_report(uint32_t* frame, uint32_t exc_return)
#endif
{
    // Nothing may print above this: kpanic_enter's console reclaim is permanent and this fault
    // is survivable.
    // From Non-secure state the core stacked on a Non-secure stack, which `frame` does not name.
    bool const frame_read = armv7m_fault_frame_readable(kickos::arm::reg32(SCB_CFSR))
        and not kickos_arm_exc_return_from_nonsecure(exc_return);
#if KICKOS_ARMV7M_SPLIM
    bool const unverified = armv7m_stkof_frame_clamped(kickos::arm::reg32(SCB_CFSR),
                                                       reinterpret_cast<uintptr_t>(frame), limit);
#endif
    if (kickos_arm_exc_return_from_nonsecure(exc_return))
    {
        // Only a thread's BXNS or BLXNS reaches Non-secure state, so the fault is the running
        // thread's whatever mode or stack EXC_RETURN names.
        if (kickos_fault_kill_thread(nullptr))
        {
            return KICKOS_ARM_FAULT_EXIT_EXC_RETURN;
        }
    }
    else if (kickos_arm_exc_return_thread_psp(exc_return))
    {
        if (kickos_fault_kill_thread(frame))
        {
            return KICKOS_ARM_FAULT_EXIT_EXC_RETURN;
        }
    }
    else if (frame_read and armv7m_defer_entry_fault(frame))
    {
        return exc_return;
    }
    kickos_fault_report_begin();
    kpanic_enter();
#if KICKOS_PANIC_DUMP
    uint32_t cfsr = kickos::arm::reg32(SCB_CFSR);
    uint32_t hfsr = kickos::arm::reg32(SCB_HFSR);
    char const* stk = "MSP";
    if (exc_return & 0x4u)
    {
        stk = "PSP";
    }
    char const* label = "HARD FAULT";
    if (cfsr & ARMV7M_CFSR_MMFSR)
    {
        label = "MPU FAULT";
    }
    else if (cfsr & ARMV7M_CFSR_BFSR)
    {
        label = "BUS FAULT";
    }
    else if (cfsr & ARMV7M_CFSR_UFSR)
    {
        label = "USAGE FAULT";
    }
    ::kickos::kprintf("\n=== %s ===\n", label);
    if (frame_read)
    {
#if KICKOS_ARMV7M_SPLIM
        if (unverified)
        {
            ::kickos::kprintf(KDIAG_F_ARM_UNVERIFIED, reinterpret_cast<uint32_t>(frame), stk);
        }
#endif
        ::kickos::kprintf(KDIAG_F_ARM_REGS1, frame[6], frame[5], frame[7], stk);
        ::kickos::kprintf(KDIAG_F_ARM_REGS2, frame[0], frame[1], frame[2], frame[3], frame[4]);
    }
    else
    {
        ::kickos::kprintf(KDIAG_F_ARM_NOFRAME, reinterpret_cast<uint32_t>(frame), stk);
    }
    ::kickos::kprintf(KDIAG_F_ARM_CFSR, cfsr, hfsr);
    if (cfsr & ARMV7M_CFSR_IMPRECISERR) // the stacked PC is past the faulting store
    {
        ::kickos::kprintf(KDIAG_F_ARM_IMPRECISE);
    }
    // MMFAR/BFAR are stale unless the matching CFSR VALID bit is set.
    if (cfsr & ARMV7M_CFSR_MMARVALID)
    {
        ::kickos::kprintf(KDIAG_F_ARM_MMFAR, kickos::arm::reg32(SCB_MMFAR));
    }
    if (cfsr & ARMV7M_CFSR_BFARVALID)
    {
        ::kickos::kprintf(KDIAG_F_ARM_BFAR, kickos::arm::reg32(SCB_BFAR));
    }
    arch_fault_report_extra(); // chip hook: e.g. K64F SYSMPU error capture
#else
    (void)frame;
    (void)exc_return;
    (void)frame_read;
#if KICKOS_ARMV7M_SPLIM
    (void)unverified;
#endif
    ::kickos::kprintf("\n=== HARD FAULT ===\n");
#endif
#if defined(KICKOS_SPLIM_PLANT_MSP)
    kickos_splim_plant_report();
#endif
    kfault_terminate();
}

// A lazy FP save left pending at FPCAR fires on the first FP instruction the report chain
// runs, through a frame the thread chose, inside this handler.
#if defined(__ARM_FP)
#define KICKOS_ARMV7M_LSPACT_CLEAR                                                                 \
    "ldr r3, =0xE000EF34 \n"                                                                      \
    "ldr r12, [r3]       \n"                                                                      \
    "bic r12, r12, #1    \n"                                                                      \
    "str r12, [r3]       \n"                                                                      \
    "dsb                 \n"                                                                      \
    "isb                 \n"
#else
#define KICKOS_ARMV7M_LSPACT_CLEAR ""
#endif

// Naked so no prologue perturbs SP before it is read. The chip vector tables point the fault
// vectors all here.
__attribute__((naked)) void HardFault_Handler(void)
{
#if KICKOS_ARMV7M_SPLIM
    __asm volatile(
        KICKOS_ARMV7M_LSPACT_CLEAR
        "tst lr, #4          \n"
        "itete eq            \n"
        "mrseq r0, msp       \n"
        "mrsne r0, psp       \n"
        "mrseq r2, msplim    \n"
        "mrsne r2, psplim    \n"
        "mov r1, lr          \n"
        "ldr r3, =0xE000ED28 \n"
        "ldr r3, [r3]        \n"
        "tst r3, #0x100000   \n"
        "bne kickos_armv7m_stkof \n"
        "bl kickos_armv7m_fault_report \n"
        "bx r0               \n");
#else
    __asm volatile(
        KICKOS_ARMV7M_LSPACT_CLEAR
        "tst lr, #4          \n"
        "ite eq              \n"
        "mrseq r0, msp       \n"
        "mrsne r0, psp       \n"
        "mov r1, lr          \n"
        "bl kickos_armv7m_fault_report \n"
        "bx r0               \n");
#endif
}

#if KICKOS_ARMV7M_SPLIM
#define KICKOS_ARMV7M_STKOF_STACK_SIZE                                                             \
    ((KICKOS_ARMV7M_STKOF_FRAME + KICKOS_ARMV7M_STKOF_DEPTH + 7) & ~7)
#define KICKOS_ARMV7M_STR2(x) #x
#define KICKOS_ARMV7M_STR(x) KICKOS_ARMV7M_STR2(x)

static_assert(KICKOS_KERNEL_CORES == 1, "the main stack's overflow report has one array per image");

// Kernel .bss, below the app window and the arena: no grant reaches it.
__attribute__((used, aligned(8))) unsigned char kickos_armv7m_stkof_stack[KICKOS_ARMV7M_STKOF_STACK_SIZE];

__attribute__((noreturn)) void kickos_armv7m_stkof_report(uint32_t* frame, uint32_t exc_return,
                                                          uint32_t limit)
{
    // Off the array, an exception return would pop a frame that is not there.
    (void)kickos_armv7m_fault_report(frame, exc_return, limit);
    kfault_terminate();
}

// A violation at entry leaves a lazy FP save pending at FPCAR, under the limit. CFSR.STKOF stays
// set through the report, so any fault inside the MSP report comes back here and restarts at the
// array's top, which the reporter takes as a second arrival.
__attribute__((naked)) void kickos_armv7m_stkof(void)
{
    __asm volatile(
#if defined(__ARM_FP)
        "ldr r3, =0xE000EF34 \n"
        "ldr r12, [r3]       \n"
        "bic r12, r12, #1    \n"
        "str r12, [r3]       \n"
        "dsb                 \n"
        "isb                 \n"
#endif
        "tst lr, #4          \n"
        "beq 1f              \n"
        "bl kickos_armv7m_fault_report \n"
        "bx r0               \n"
        "1:                  \n"
        "ldr r3, =kickos_armv7m_stkof_stack \n"
        "ldr r12, =kickos_armv7m_stkof_stack + " KICKOS_ARMV7M_STR(KICKOS_ARMV7M_STKOF_STACK_SIZE) " \n"
        "msr msplim, r3      \n"
        "mov sp, r12         \n"
        "b kickos_armv7m_stkof_report \n");
}
#endif

#if defined(KICKOS_SPLIM_PLANT_MSP) || defined(KICKOS_SPLIM_PLANT_KBLOCK)
// Test-only (KICKOS_SPLIM_PLANT): a privileged recursion off the stack it starts on. `prev`
// keeps one live frame per level at -Os.
static __attribute__((noinline)) unsigned splim_plant_burn(unsigned depth, volatile unsigned* prev)
{
    volatile unsigned pad[32];
    for (unsigned i = 0; i < 32; i++)
    {
        pad[i] = depth + i;
    }
    if (prev != nullptr)
    {
        pad[0] = prev[31];
    }
    if (depth == 0)
    {
        return pad[0];
    }
    return pad[31] + splim_plant_burn(depth - 1, pad);
}

#if defined(KICKOS_SPLIM_PLANT_MSP)
// The arena's top, just below the main stack's base, which no part of the MSP report may reach.
static constexpr uint32_t SPLIM_PLANT_CANARY = 0x5AC0FFEEu;
static constexpr uint32_t SPLIM_PLANT_CANARY_WORDS = KICKOS_ARMV7M_STKOF_STACK_SIZE / 4u;

static uint32_t volatile* splim_plant_canary(void)
{
    extern char __kickos_ram_end[];
    return reinterpret_cast<uint32_t volatile*>(reinterpret_cast<uintptr_t>(__kickos_ram_end)
                                                - SPLIM_PLANT_CANARY_WORDS * 4u);
}

// Called by the report, on its own array: checks the canary, then overflows that array too.
extern "C" void kickos_splim_plant_report(void)
{
    uint32_t const volatile* const canary = splim_plant_canary();
    uint32_t lost = 0;
    for (uint32_t i = 0; i < SPLIM_PLANT_CANARY_WORDS; i++)
    {
        if (canary[i] != SPLIM_PLANT_CANARY)
        {
            lost++;
        }
    }
    if (lost == 0u)
    {
        ::kickos::kprintf("splim plant: arena canary intact (%u words)\n", SPLIM_PLANT_CANARY_WORDS);
    }
    else
    {
        ::kickos::kprintf("splim plant: arena canary overwritten (%u of %u words)\n", lost,
                          SPLIM_PLANT_CANARY_WORDS);
    }
    (void)splim_plant_burn(1u << 20, nullptr);
}
#endif

extern "C" void kickos_splim_plant(void)
{
#if defined(KICKOS_SPLIM_PLANT_MSP)
    uint32_t volatile* const canary = splim_plant_canary();
    for (uint32_t i = 0; i < SPLIM_PLANT_CANARY_WORDS; i++)
    {
        canary[i] = SPLIM_PLANT_CANARY;
    }
#endif
#if defined(KICKOS_SPLIM_PLANT_UNLIMITED)
    // The red control: the live stack's limit lifted, so nothing stops the recursion.
    uint32_t const zero = 0;
    uint32_t control;
    __asm volatile("mrs %0, control" : "=r"(control));
    if ((control & 2u) != 0u)
    {
        __asm volatile("msr psplim, %0" ::"r"(zero));
    }
    else
    {
        __asm volatile("msr msplim, %0" ::"r"(zero));
    }
#endif
    (void)splim_plant_burn(1u << 20, nullptr);
}
#endif

// --- One-time core bring-up ------------------------------------------------
// Called by every Reset_Handler before any code that may access unaligned.
void kickos_armv7m_ccr_init(void)
{
    reg32(SCB_CCR) = ccr_at_bringup(reg32(SCB_CCR));
}

void kickos_armv7m_init(void)
{
    reg32(SCB_SHCSR) |= SHCSR_USGFAULTENA | SHCSR_BUSFAULTENA;
#if defined(__ARM_ARCH_8M_MAIN__)
    // BXNS and BLXNS need no privilege, so Non-secure state is left with no privilege and no
    // reset request; kickos_arm_pmsav8_init takes its memory.
    if (security_extension_implemented())
    {
        __asm volatile("msr control_ns, %0" ::"r"(1u) : "memory");
        reg32(SCB_AIRCR) = AIRCR_VECTKEY | (reg32(SCB_AIRCR) & AIRCR_LOW_HALF & ~AIRCR_BFHFNMINS)
                         | AIRCR_SYSRESETREQS;
        __asm volatile("dsb\n\tisb" ::: "memory");
        uint32_t control_ns;
        __asm volatile("mrs %0, control_ns" : "=r"(control_ns));
        uint32_t const aircr = reg32(SCB_AIRCR) & (AIRCR_SYSRESETREQS | AIRCR_BFHFNMINS);
        if ((control_ns & 1u) == 0u or aircr != AIRCR_SYSRESETREQS)
        {
            ::kickos::kpanic(::kickos::diag::kNonSecureOpen);
        }
    }
#endif
#if KICKOS_ARMV7M_SPLIM
    {
        extern char __kickos_ram_end[];
        uint32_t const lim = reinterpret_cast<uint32_t>(__kickos_ram_end);
        __asm volatile("msr msplim, %0" ::"r"(lim));
    }
#endif

    // SHPR2[31:24] = SVCall (#11); SHPR3[23:16] = PendSV (#14), [31:24] = SysTick.
    reg32(SCB_SHPR2) = (reg32(SCB_SHPR2) & 0x00FFFFFFu) | (PRIO_SVCALL << 24);
    uint32_t shpr3 = reg32(SCB_SHPR3) & 0x0000FFFFu;
    shpr3 |= (PRIO_PENDSV << 16) | (PRIO_SYSTICK << 24);
    reg32(SCB_SHPR3) = shpr3;

    reg32(DCB_DEMCR) |= DEMCR_TRCENA;
    reg32(DWT_CYCCNT) = 0;
    reg32(DWT_CTRL) |= DWT_CTRL_CYCCNTENA;
#if defined(KICKOS_SPLIM_PLANT_MSP)
    kickos_splim_plant();
#endif
}

}
