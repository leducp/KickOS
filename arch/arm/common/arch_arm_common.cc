// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The arch.h seam parts that are identical on ARMv6-M and ARMv7-M, compiled into both
// kickos_arch_armv6m and kickos_arch_armv7m. What differs per profile arrives through
// <arm_isa.h>, one copy per ISA directory.

#include <kickos/arch/arch.h>
#include <kickos/chip_limits.h> // KICKOS_MAX_IRQ: the NVIC line count

#include <kickos/sys/atomic.h>
#include <kickos/units.h> // _s literal (== 1e9 ns) for the ns/cycle conversions

#include <arm_isa.h> // per-profile: the panic banners, the device-priority write, the frame fields

#include "ctx_redirect.h"
#include "pmsa_subregion.h"
#include "regs.h"

#include <stddef.h>

// 0 keeps only the one-line fault marker.
#ifndef KICKOS_PANIC_DUMP
#define KICKOS_PANIC_DUMP 1
#endif

namespace
{
    using namespace kickos::arm;
    using namespace kickos::units; // _s == 1e9 ns

    using kickos::Atomic;
    using kickos::Order;
}

namespace kickos
{
    void kprintf(char const* fmt, ...);
}
extern "C" void kpanic_enter(void);
extern "C" void kfault_terminate(void) __attribute__((noreturn));

extern "C"
{

    extern uint32_t SystemCoreClock;
    // An unprivileged thread whose entry returns cannot run kickos_thread_return, so this one
    // traps out via the exit syscall.
    extern void (*kickos_image_thread_return)(void);

    Atomic<struct arch_context*, Order::RELAXED> g_arch_current = nullptr;
    Atomic<struct arch_context*, Order::RELAXED> g_arch_next = nullptr;

    // switch.S loads each as a plain word at offset 0. Nothing else enforces the layout.
    static_assert(sizeof(g_arch_current) == sizeof(struct arch_context*), "asm reads one word");
    static_assert(sizeof(g_arch_next) == sizeof(struct arch_context*), "asm reads one word");
    static_assert(alignof(decltype(g_arch_current)) == alignof(struct arch_context*), "asm reads it naturally aligned");
}

// ===========================================================================
extern "C"
{

// Anything file-local below is `static`, never an anonymous namespace: C language
// linkage overrides the namespace, so an anonymous namespace nested in this block
// emits an unmangled GLOBAL symbol.

// --- Context init: fabricate a first-switch-in frame -----------------------
void arch_context_init(struct arch_context* ctx,
                       void (*entry)(void*), void* arg,
                       void* stack_base, size_t stack_size,
                       int privileged)
{
    uintptr_t top = reinterpret_cast<uintptr_t>(stack_base) + stack_size;
    top &= ~static_cast<uintptr_t>(7);
    uint32_t* sp = reinterpret_cast<uint32_t*>(top);

    uint32_t ret = reinterpret_cast<uint32_t>(kickos_thread_return);
    if (not privileged)
    {
        ret = reinterpret_cast<uint32_t>(kickos_image_thread_return);
    }

    *(--sp) = 0x01000000u;                              // xPSR (Thumb bit)
    *(--sp) = reinterpret_cast<uint32_t>(entry) & ~1u;  // PC = entry
    *(--sp) = ret;                                      // LR: entry returns here
    *(--sp) = 0;                                        // r12
    *(--sp) = 0;                                        // r3
    *(--sp) = 0;                                        // r2
    *(--sp) = 0;                                        // r1
    *(--sp) = reinterpret_cast<uint32_t>(arg);          // r0 = arg
    for (size_t i = 0; i < KICKOS_ARM_CALLEE_FRAME / sizeof(uint32_t); i++)
    {
        *(--sp) = 0; // r11..r4
    }

    ctx->sp = reinterpret_cast<uint32_t>(sp);
    uint32_t npriv = 1;
    if (privileged)
    {
        npriv = 0;
    }
    ctx->npriv = npriv;
    ctx->resting_npriv = npriv;

    // The PSP guards in switch.S check against these; `top` is the aligned high edge.
    ctx->stack_lo = reinterpret_cast<uint32_t>(stack_base);
    ctx->stack_hi = static_cast<uint32_t>(top);
    kickos_arm_ctx_profile_init(ctx);

    // ctx->kernel_sp IS UNTOUCHED: thread_create seats it before this call, and zero is its
    // no-block marker.
}

void arch_ctx_redirect(struct arch_context* ctx, void (*entry)(void* arg),
                       void* stack_base, size_t stack_size)
{
    arch_ctx_redirect_to_block(ctx, entry, stack_base, stack_size);
}

// PMSAv7, PMSAv8 and SYSMPU name 32 bytes at the least; PMSAv6 names 256 (RASR SIZE >= 7, RBAR
// bits 7:5 reserved).
static_assert(KICKOS_CHIP_REGION_GRANULE == 0 or KICKOS_CHIP_REGION_GRANULE == 32
                  or KICKOS_CHIP_REGION_GRANULE == 256,
              "the chip file's protection granule is not one an ARM region unit names");

bool arch_mpu_region_encodable(uintptr_t base, size_t size)
{
    return kickos::arm::region_encodable(base, size, arch_mpu_min_region(), arch_mpu_region_pow2() != 0);
}

#if KICKOS_KERNEL_STACKS
// A trap prologue refused the running thread's live SP. Contain the thread instead of ending
// the system: the kernel slays it and hands back the context to run instead, which this seats
// for the restore half the caller in switch.S branches to. Returns 1 when contained, 0 when
// the caller must terminate.
static int kickos_arm_contain_wild_sp(char const* why, char const* site, uint32_t psp,
                                      uint32_t need, uint32_t lo, uint32_t hi)
{
    // Masked from the booking through the store: an interrupt taken in between books its own
    // switch into g_arch_next, which the store would then overwrite.
    arch_irq_state_t const irq = arch_irq_save();
    // g_arch_current, not the scheduler's current: this one tracks the PHYSICAL switch, so it
    // names the thread whose pointer was refused even when a booked switch has already
    // published another one as current.
    struct arch_context* const next = kickos_fault_contain_wild_psp(
        g_arch_current, KICKOS_ARM_BANNER_WILD_PSP_CONTAINED, why, site, psp, need, lo, hi);
    // g_arch_current is written by the restore half itself, so only the target is set here.
    if (next != nullptr)
    {
        g_arch_next = next;
    }
    arch_irq_restore(irq);
    if (next == nullptr)
    {
        return 0;
    }
    return 1;
}
#endif

// --- Switch: always deferred to PendSV (the outgoing ctx is g_arch_current) --
[[gnu::hot]]
void arch_switch(struct arch_context* from, struct arch_context* to)
{
    (void)from; // PendSV saves g_arch_current; `from` is always that thread
    g_arch_next = to;
    reg32(SCB_ICSR) = ICSR_PENDSVSET;
    __asm volatile("dsb" ::: "memory");
    __asm volatile("isb" ::: "memory");
}

// ctx->sp is the base of the PendSV-pushed block, whose first word reloads r4. r4, not the
// AAPCS r0, is the register the trap's own ABI answers in (arch_syscall_reg in switch.S).
[[gnu::hot]]
void arch_ctx_set_syscall_result(struct arch_context* ctx, uint32_t result)
{
#if ARCH_USER_STORE_CHECKED
    // The parked thread's own stack, which the thread switching away may hold read-only: the
    // switch-in seats the result instead, under the parked thread's own regions.
    ctx->result_owed = 0;
    if (not arch_mpu_loaded_writable(ctx->sp, sizeof(uint32_t)))
    {
        ctx->result = result;
        ctx->result_owed = 1;
        return;
    }
#endif
    reinterpret_cast<uint32_t*>(ctx->sp)[0] = result;
}

[[gnu::hot]]
int arch_in_isr(void)
{
    uint32_t ipsr;
    __asm volatile("mrs %0, ipsr" : "=r"(ipsr));
    // The 9-bit v7-M IPSR mask is correct on v6-M too: its IPSR never exceeds 0x3F.
    uint32_t const exc = ipsr & 0x1FFu;
    // 11 is SVCall. Asked whether a switch requested here would DEFER: inside the syscall
    // trap it would not, the IPC fastpath blocks and switches there on the issuing thread's
    // behalf. Not gated on the IPC fastpath: the answer must not vary per build knob.
    if (exc == 11u)
    {
        return 0;
    }
    return exc != 0;
}

uint64_t arch_cpu_clock_hz(void)
{
    return SystemCoreClock;
}

// --- One-shot timer (SysTick). arch_clock_now is the chip's. -------------------
// RELOADS UNCONDITIONALLY: writing SYST_CVR resets the countdown, so a far deadline would
// starve under threads switching faster than it expires. kickos::ktime_rearm skips the call
// when the programmed deadline is already the one held.
void arch_timer_arm(uint64_t deadline_ns)
{
    uint64_t now = arch_clock_now();
    uint64_t delta_ns = 0;
    if (deadline_ns > now)
    {
        delta_ns = deadline_ns - now;
    }
    // Clamp BEFORE converting, so a far-future or UINT64_MAX deadline cannot overflow the
    // ns*freq product; a clamped deadline fires early and the kernel re-arms the remainder.
    // max_delta_ns depends only on the clock, so the 64-bit divide is cached.
    uint64_t f = SystemCoreClock;
    static uint64_t cached_f = 0;
    static uint64_t cached_max_delta = ~0ull;
    if (f != cached_f)
    {
        if (f != 0)
        {
            cached_max_delta = (static_cast<uint64_t>(SYST_RVR_MAX) * 1_s) / f;
        }
        else
        {
            cached_max_delta = ~0ull;
        }
        cached_f = f;
    }
    uint64_t max_delta_ns = cached_max_delta;
    uint64_t cyc;
    if (delta_ns >= max_delta_ns)
    {
        cyc = SYST_RVR_MAX;
    }
    else
    {
        cyc = (delta_ns * f) / 1_s;
    }
    if (cyc == 0)
    {
        cyc = 1; // never program 0 (fires immediately / not at all)
    }
    reg32(SYST_CSR) = 0;                        // disable while reprogramming
    reg32(SCB_ICSR) = ICSR_PENDSTCLR;           // drop any pend latched while masked
    reg32(SYST_RVR) = static_cast<uint32_t>(cyc);
    reg32(SYST_CVR) = 0;                        // clear -> reload on next tick
    reg32(SYST_CSR) = SYST_CSR_CLKSOURCE | SYST_CSR_TICKINT | SYST_CSR_ENABLE;
}

void arch_timer_disarm(void)
{
    reg32(SYST_CSR) = 0;
    // A SysTick pended while masked would otherwise fire once on lock release.
    reg32(SCB_ICSR) = ICSR_PENDSTCLR;
}

// --- MPU ---------------------------------------------------------------------
// The stash and the two apply entries are arch/common/arch_mpu_stash.cc.

// --- Interrupt controller (NVIC) --------------------------------------------
[[gnu::hot]]
void arch_irq_mask(int line)
{
    if (line < 0)
    {
        return;
    }
    unsigned l = static_cast<unsigned>(line);
    reg32(NVIC_ICER0 + (l >> 5) * 4) = 1u << (l & 31);
}

[[gnu::hot]]
void arch_irq_unmask(int line)
{
    if (line < 0)
    {
        return;
    }
    unsigned l = static_cast<unsigned>(line);
    // AHEAD OF THE ENABLE, never after: on a profile that bands device lines, a line enabled
    // at the controller's reset priority preempts an IrqLock-held section until this lands.
    kickos_arm_irq_line_prio(l);
    // A pending bit latched while the line was masked survives the enable and fires the
    // instant ISER is set. The dsb drains a preceding device-flag clear, whose W1C may
    // still sit in the write buffer (exception entry does not order device writes), so a
    // level source that is genuinely deasserted does not re-latch.
    __asm volatile("dsb" ::: "memory");
    reg32(NVIC_ISER0 + (l >> 5) * 4) = 1u << (l & 31);
}

void arch_irq_clear_pending(int line)
{
    if (line < 0)
    {
        return;
    }
    unsigned l = static_cast<unsigned>(line);
    // Drain a preceding device-flag clear before dropping the latched pending bit.
    __asm volatile("dsb" ::: "memory");
    reg32(NVIC_ICPR0 + (l >> 5) * 4) = 1u << (l & 31);
}

bool arch_irq_inject(int irq)
{
    if (irq < 0 or irq >= KICKOS_MAX_IRQ)
    {
        return false;
    }
    unsigned l = static_cast<unsigned>(irq);
    // ISPR pends independently of ISER, so a raise on a masked line latches: write it
    // unconditionally.
    reg32(NVIC_ISPR0 + (l >> 5) * 4) = 1u << (l & 31);
    return true;
}

// --- Kernel-facing ISR entries ----------------------------------------------
// No disarm here: ktime_on_timer disarms before it reads the queue, and arch_timer_disarm
// writes this same SYST_CSR = 0 plus the PENDSTCLR that only it ever wrote.
void SysTick_Handler(void)
{
    kickos_isr_timer();
}

// IPSR holds 16 + the external line.
[[gnu::hot]]
void kickos_arm_default_irq(void)
{
    uint32_t ipsr;
    __asm volatile("mrs %0, ipsr" : "=r"(ipsr));
    int line = static_cast<int>(ipsr & 0x1FFu) - 16;
    if (line >= 0)
    {
        kickos_isr_irq(line);
    }
}

// --- Refusals raised by switch.S --------------------------------------------
// From switch.S (PendSV and the SVC entry), when the running thread's live PSP lacks room
// BELOW it for the callee block about to be pushed there. Runs in handler mode on the MSP.
//
// RETURNS TO RESUME ANOTHER THREAD when the offending one could be contained; only the thread
// that chose the pointer dies. CONTAINS BEFORE REPORTING because kpanic_enter is one-way: it
// masks this core's IRQs and never restores them, so a system resumed after it has no timer.
void kickos_arm_bad_psp(uint32_t psp, uint32_t need, uint32_t lo, uint32_t hi)
{
    // Re-derived rather than passed: one guard serves every leg.
    char const* why = "no room below";
    if (psp < lo)
    {
        why = "under stack_lo";
    }
    else if (psp >= hi)
    {
        why = "at or above stack_hi";
    }
    else if (psp - lo >= need)
    {
        why = "frame crosses stack_hi";
    }
    // Which guarded push refused: nothing in the arguments separates the sites, so it comes
    // from ICSR.VECTACTIVE.
    uint32_t const vect = reg32(SCB_ICSR) & 0x1FFu;
    char const* site = "handler";
    if (vect == 11u)
    {
        site = "SVCall";
    }
    else if (vect == 14u)
    {
        site = "PendSV";
    }
#if KICKOS_KERNEL_STACKS
    // Nothing prints before this: the slain thread's exit prints the refusal.
    if (kickos_arm_contain_wild_sp(why, site, psp, need, lo, hi) != 0)
    {
        return;
    }
#endif
    // NO BLOCK TO REBUILD ON without the blocks: arch_ctx_redirect would fabricate the
    // privileged exit frame on the thread's OWN USER STACK, the write the guard refuses.
    kpanic_enter();
#if KICKOS_PANIC_DUMP
    ::kickos::kprintf(KICKOS_ARM_BANNER_WILD_PSP_WHY, why);
    ::kickos::kprintf("  in %s PSP=0x%x need=%u stack=[0x%x,0x%x)\n", site,
                      static_cast<unsigned>(psp), static_cast<unsigned>(need),
                      static_cast<unsigned>(lo), static_cast<unsigned>(hi));
#else
    (void)why;
    (void)site;
    (void)psp;
    (void)need;
    (void)lo;
    (void)hi;
    ::kickos::kprintf(KICKOS_ARM_BANNER_WILD_PSP);
#endif
    kfault_terminate();
}

#if KICKOS_KERNEL_STACKS
// From the SVC handler, when the calling thread has no kernel block seated, in handler mode on
// the MSP. `psp` is the one the thread would have resumed on.
void kickos_arm_no_kernel_stack(uint32_t psp)
{
    kpanic_enter();
    ::kickos::kprintf(KICKOS_ARM_BANNER_NO_KERNEL_STACK);
#if KICKOS_PANIC_DUMP
    ::kickos::kprintf("  in SVCall PSP=0x%x\n", static_cast<unsigned>(psp));
#else
    (void)psp;
#endif
    kfault_terminate();
}
#endif

}
