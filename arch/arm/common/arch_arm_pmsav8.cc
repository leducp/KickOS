// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// PMSAv8 MPU backend for Cortex-M33. Overrides the shared ARM commit and
// region-encoding functions. PMSAv8 uses RBAR/RLAR with 32-byte-aligned
// base/limit ranges; PMSAv7 RASR encoding is incompatible.
// arch_mpu_apply stores the incoming set. PendSV commits it after switching.
// Selected through KICKOS_ARM_PMSAV8_SOURCE, from the chip file's pmsav8 unit.

#include <kickos/arch/arch.h>
#include <kickos/diag.h>
#include <kickos/klink.h>

#include "mpu.h"
#include "pmsav8_encode.h"
#include "regs_v8m.h"

#include <stddef.h>
#include <stdint.h>

#if KICKOS_HAVE_MPU

using namespace kickos::arm;

namespace kickos
{
    void kpanic(char const* msg) __attribute__((noreturn));
}

extern "C"
{

#if ARCH_USER_STORE_CHECKED
extern unsigned char __kickos_code_start[] KICKOS_LINK_BOUND;
extern unsigned char __kickos_code_end[] KICKOS_LINK_BOUND;
#endif

// The shared stash arch_mpu_apply writes (arch/common/arch_mpu_stash.cc).
struct arch_mpu_encoded const* kickos_arm_mpu_pending(void);

// The descriptor words this core's MPU holds, and whether that record may be believed.
// A commit programs only the slots whose words differ from it, so anything that writes a
// descriptor outside the loop below must invalidate it first: a partial commit leaves a
// disagreement standing where a total one erased it. The MPU is per-core banked, hence one
// record per core rather than one per image.
//
// Not the pending image POINTER: MpuSet re-encodes in place and thread slots come from a
// static pool, so a pointer that was programmed once can address different words later.
static struct arch_mpu_encoded g_mpu_held[KICKOS_NUM_CORES];
static bool g_mpu_held_valid[KICKOS_NUM_CORES];
#if ARCH_USER_STORE_CHECKED
static_assert(ARCH_MPU_ENCODED_SLOTS <= 32, "one bit per slot in g_mpu_held_ro");
// The slots of g_mpu_held that are enabled, read-only and execute-never. Only the code region is
// execute-allowed (arch_mpu_encode), and user_range_ok refuses every store destination in it.
static uint32_t g_mpu_held_ro[KICKOS_NUM_CORES];
#endif

// One-time PMSAv8 setup: the MAIR attribute indirection and MemManage enable. Runs once PER
// CORE (the MPU is banked), before the scheduler starts.
//
// LINK ANCHOR: the chip file's arch_init references this symbol, defined only here, so GNU ld
// pulls this member and kickos_arch_mpu_commit / arch_mpu_region_encodable resolve to the
// overrides below. Without the reference the fallback TU answers first and the board
// silently declines.
void kickos_arm_pmsav8_init(void)
{
    // kickos_arch_mpu_commit zeroes MPU_CTRL and reprograms per-thread rows ONLY, so a chip
    // fixed row would be dropped on every switch and never rewritten. Refuse such a chip at
    // boot rather than dropping it silently, spinning as kickos_arm_mpu_fixed_init does:
    // the arch path has no kernel assert to raise.
    struct kickos_arm_mpu_fixed_region const* fixed = nullptr;
    if (kickos_arm_mpu_fixed(&fixed) != 0)
    {
        while (true)
        {
            __asm volatile("wfi");
        }
    }

    // The per-thread rows the commit programs must EXIST in this part, or the slots above
    // DREGION would be dropped and the grants in them silently lost. Same refusal and the
    // same reason as PMSAv7's (arch_arm_mpu_pmsav7.cc): a part too narrow to hold a full
    // per-thread set is refused, never truncated. No fixed count to add, the refusal above
    // having just excluded one.
    size_t const hw_regions = (reg32(MPU_TYPE) >> 8) & 0xFFu;
    if (ARCH_MPU_ENCODED_SLOTS > hw_regions)
    {
        while (true)
        {
            __asm volatile("wfi");
        }
    }

    // This core's descriptors stand at their reset values here, and the MAIR indirection
    // below changes what an already-programmed AttrIndx would have meant.
    g_mpu_held_valid[arch_cpu_id()] = false;
#if ARCH_USER_STORE_CHECKED
    g_mpu_held_ro[arch_cpu_id()] = 0;
#endif

    // slot0 Normal cacheable, slot1 Device, slot2 Normal non-cacheable
    reg32(MPU_MAIR0) =
        MAIR_NORMAL_WBWA | (MAIR_DEVICE_nGnRE << 8) | (MAIR_NORMAL_NC << 16);
    reg32(MPU_MAIR1) = 0;
    reg32(SCB_SHCSR) |= SHCSR_MEMFAULTENA; // MPU violation -> MemManage, not escalated HardFault
    // Non-secure state, which a thread's BXNS reaches, gets an MPU with no region: it reaches
    // no memory. The commit programs only the Secure MPU.
    if (security_extension_implemented())
    {
        uint32_t const ns_regions = (reg32(MPU_TYPE_NS) >> 8) & 0xFFu;
        if (ns_regions == 0u)
        {
            ::kickos::kpanic(::kickos::diag::kNonSecureNoMpu);
        }
        reg32(MPU_CTRL_NS) = 0u;
        for (uint32_t n = 0; n < ns_regions; n++)
        {
            reg32(MPU_RNR_NS) = n;
            reg32(MPU_RLAR_NS) = 0u;
        }
        reg32(MPU_CTRL_NS) = MPU_CTRL_ENABLE;
        __asm volatile("dsb\n\tisb" ::: "memory");
        if (reg32(MPU_CTRL_NS) != MPU_CTRL_ENABLE)
        {
            ::kickos::kpanic(::kickos::diag::kNonSecureOpen);
        }
    }
    __asm volatile("dsb" ::: "memory");
    __asm volatile("isb" ::: "memory");
    // MPU left DISABLED here; the first context switch's commit enables it with
    // PRIVDEFENA. Until then the privileged boot runs on the default memory map.
}

uint32_t arch_mpu_encode(struct arch_mpu_region const* regions, size_t n,
                         struct arch_mpu_encoded* out)
{
#if ARCH_USER_STORE_CHECKED
    uintptr_t const code = reinterpret_cast<uintptr_t>(__kickos_code_start);
    size_t const code_size = reinterpret_cast<uintptr_t>(__kickos_code_end) - code;
    for (size_t i = 0; i < n; i++)
    {
        if ((regions[i].attr & ARCH_MPU_X) != 0
            and (regions[i].base != code or regions[i].size != code_size))
        {
            kickos::kpanic(kickos::diag::kMpuExecWindow);
        }
    }
#endif
    return pmsav8_encode(regions, n, out);
}

// Programs the running thread's regions from the stash into RBAR/RLAR and disables the rest up
// to MPU_TYPE.DREGION. Runs AFTER the physical swap. cpsid brackets the disable/reprogram/
// re-enable: PendSV is lowest priority, so a device IRQ could otherwise preempt a
// half-programmed MPU, the caller's BASEPRI IrqLock having lapsed by then. Every descriptor
// here is a per-thread grant, which is what makes the MPU_CTRL zeroing below sound.
[[gnu::hot]]
void kickos_arch_mpu_commit(void)
{
    struct arch_mpu_encoded const* const img = kickos_arm_mpu_pending();
    if (img == nullptr)
    {
        return;
    }
    uint32_t const core = arch_cpu_id();
    struct arch_mpu_encoded* const held = &g_mpu_held[core];
    bool const total = not g_mpu_held_valid[core];
    uint32_t primask;
    __asm volatile("mrs %0, primask" : "=r"(primask));
    __asm volatile("cpsid i" ::: "memory");

    // Zeroing MPU_CTRL also suspends any chip fixed row for the whole reprogram window, and
    // the loop below rewrites per-thread rows only. Sound because every row on this backend
    // is per-thread, which kickos_arm_pmsav8_init enforces. PMSAv7 must NOT do this
    // (imxrt1062's anti-speculation wrap).
    //
    // The disable/re-enable pair is per COMMIT and cannot be skipped the way a descriptor can:
    // this revision has no way to move one row with the MPU live. Only the loop shortens.
    reg32(MPU_CTRL) = 0; // disable while reprogramming (a switch must take effect atomically)
    __asm volatile("dsb" ::: "memory");

    // DREGION is silicon config (the M33 on RP2350 implements 8); read it, never hard-code.
    size_t const hw_regions = (reg32(MPU_TYPE) >> 8) & 0xFFu;
    for (size_t i = 0; i < hw_regions; i++)
    {
        if (i >= ARCH_MPU_ENCODED_SLOTS)
        {
            // Past the image: disabled by the total commit and never written again, no
            // image reaching this far.
            if (not total)
            {
                continue;
            }
            reg32(MPU_RNR) = static_cast<uint32_t>(i);
            reg32(MPU_RLAR) = 0; // EN=0: disable the descriptor
            continue;
        }
        if (not total and held->rbar[i] == img->rbar[i] and held->rlar[i] == img->rlar[i])
        {
            continue;
        }
        reg32(MPU_RNR) = static_cast<uint32_t>(i);
        reg32(MPU_RBAR) = img->rbar[i];
        reg32(MPU_RLAR) = img->rlar[i];
        held->rbar[i] = img->rbar[i];
        held->rlar[i] = img->rlar[i];
#if ARCH_USER_STORE_CHECKED
        uint32_t const bit = 1u << i;
        g_mpu_held_ro[core] = g_mpu_held_ro[core] & ~bit;
        if ((img->rlar[i] & RLAR_EN) != 0
            and (img->rbar[i] & (RBAR_AP_RO | RBAR_XN)) == (RBAR_AP_RO | RBAR_XN))
        {
            g_mpu_held_ro[core] = g_mpu_held_ro[core] | bit;
        }
#endif
    }
    g_mpu_held_valid[core] = true;

    __asm volatile("dsb" ::: "memory");
    reg32(MPU_CTRL) = MPU_CTRL_ENABLE | MPU_CTRL_PRIVDEFENA; // priv uses default map
    __asm volatile("dsb" ::: "memory");
    __asm volatile("isb" ::: "memory");
    __asm volatile("msr primask, %0" ::"r"(primask) : "memory");
}

#if ARCH_USER_STORE_CHECKED
bool arch_mpu_loaded_writable(uintptr_t base, size_t n)
{
    if (n == 0)
    {
        return true;
    }
    uintptr_t const last = base + (n - 1u);
    if (last < base)
    {
        return false;
    }
    bool writable = true;
    arch_irq_state_t const irq = arch_irq_save();
    uint32_t const core = arch_cpu_id();
    struct arch_mpu_encoded const* const held = &g_mpu_held[core];
    uint32_t ro = g_mpu_held_ro[core];
    while (ro != 0)
    {
        uint32_t const i = static_cast<uint32_t>(__builtin_ctz(ro));
        ro = ro & (ro - 1u);
        uintptr_t const lo = held->rbar[i] & RBAR_BASE_MASK;
        uintptr_t const hi = (held->rlar[i] & RLAR_LIMIT_MASK) | ~RLAR_LIMIT_MASK;
        if (base <= hi and lo <= last)
        {
            writable = false;
        }
    }
    arch_irq_restore(irq);
    return writable;
}
#endif

// PMSAv8 is byte-granular on a 32-byte page: a window is encodable EXACTLY iff base and
// base+size both land on a 32-byte boundary, any multiple of the granule being nameable.
bool arch_mpu_region_encodable(uintptr_t base, size_t size)
{
    if (size < 32u)
    {
        return false;
    }
    return (base & 31u) == 0 and (size & 31u) == 0;
}

}

#endif // KICKOS_HAVE_MPU
