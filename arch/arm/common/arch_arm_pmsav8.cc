// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// PMSAv8 MPU backend for Cortex-M33. Overrides the shared ARM region-encoding functions. PMSAv8
// uses RBAR/RLAR with 32-byte-aligned base/limit ranges; PMSAv7 RASR encoding is incompatible.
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

// One-time PMSAv8 setup: the MAIR attribute indirection and MemManage enable. Runs once PER
// CORE (the MPU is banked), before the scheduler starts.
void kickos_arm_pmsav8_init(void)
{
    // kickos_arch_mpu_load zeroes MPU_CTRL and writes per-thread rows ONLY, so a chip fixed row
    // would be off at every switch. Refuse such a chip at boot, spinning as kickos_arm_mpu_init
    // does: the arch path has no kernel assert to raise.
    struct kickos_arm_mpu_fixed_region const* fixed = nullptr;
    if (kickos_arm_mpu_fixed(&fixed) != 0)
    {
        while (true)
        {
            __asm volatile("wfi");
        }
    }

    // Same refusal and the same reason as PMSAv7's (arch_arm_mpu_pmsav7.cc): a part too narrow to
    // hold a full per-thread set would silently lose a grant.
    size_t const hw_regions = (reg32(MPU_TYPE) >> 8) & 0xFFu;
    if (ARCH_MPU_ENCODED_SLOTS > hw_regions)
    {
        while (true)
        {
            __asm volatile("wfi");
        }
    }

    // Off, with every row disabled: arch_mpu_loaded_writable reads them before the first load, a
    // load writes only the rows of a set, and a boot ROM may have left any of them enabled.
    reg32(MPU_CTRL) = 0;
    __asm volatile("dsb" ::: "memory");
    for (size_t i = 0; i < hw_regions; i++)
    {
        reg32(MPU_RNR) = static_cast<uint32_t>(i);
        reg32(MPU_RLAR) = 0;
    }

    // slot0 Normal cacheable, slot1 Device, slot2 Normal non-cacheable
    reg32(MPU_MAIR0) =
        MAIR_NORMAL_WBWA | (MAIR_DEVICE_nGnRE << 8) | (MAIR_NORMAL_NC << 16);
    reg32(MPU_MAIR1) = 0;
    reg32(SCB_SHCSR) |= SHCSR_MEMFAULTENA; // MPU violation -> MemManage, not escalated HardFault
    // Non-secure state, which a thread's BXNS reaches, gets an MPU with no region: it reaches
    // no memory. The load programs only the Secure MPU.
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
    // MPU left DISABLED here; the first load enables it with PRIVDEFENA. Until then the
    // privileged boot runs on the default memory map.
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

void arch_mpu_encode_stack(uintptr_t base, size_t size, struct arch_mpu_slot* out)
{
    pmsav8_encode_slot(base, size, ARCH_MPU_R | ARCH_MPU_W, out);
}

// MPU_CTRL is zeroed meanwhile, as an address that two enabled rows match faults at any privilege:
// with the unit on, a row just moved could meet one not yet written. Every row here is a thread's,
// which kickos_arm_pmsav8_init enforces.
[[gnu::hot]]
void kickos_arch_mpu_load(struct arch_mpu_encoded const* image, struct arch_mpu_slot const* stack)
{
    reg32(MPU_CTRL) = 0;
    __asm volatile("dsb" ::: "memory");
    static_assert(ARCH_MPU_STACK_SLOT == ARCH_MPU_TASK_SLOTS, "the stack's row is the last");
    for (uint32_t i = 0; i < ARCH_MPU_TASK_SLOTS; i++)
    {
        reg32(MPU_RNR) = i;
        reg32(MPU_RBAR) = image->slot[i].rbar;
        reg32(MPU_RLAR) = image->slot[i].rlar;
    }
    reg32(MPU_RNR) = ARCH_MPU_STACK_SLOT;
    reg32(MPU_RBAR) = stack->rbar;
    reg32(MPU_RLAR) = stack->rlar;
    __asm volatile("dsb" ::: "memory");
    reg32(MPU_CTRL) = MPU_CTRL_ENABLE | MPU_CTRL_PRIVDEFENA; // priv uses default map
    __asm volatile("dsb" ::: "memory");
    __asm volatile("isb" ::: "memory");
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
    // Masked: a load moves MPU_RNR.
    arch_irq_state_t const irq = arch_irq_save();
    for (uint32_t i = 0; i < ARCH_MPU_ENCODED_SLOTS; i++)
    {
        reg32(MPU_RNR) = i;
        uint32_t const rbar = reg32(MPU_RBAR);
        uint32_t const rlar = reg32(MPU_RLAR);
        uintptr_t const lo = rbar & RBAR_BASE_MASK;
        uintptr_t const hi = (rlar & RLAR_LIMIT_MASK) | ~RLAR_LIMIT_MASK;
        if ((rlar & RLAR_EN) != 0 and (rbar & RBAR_AP_RO) != 0 and base <= hi and lo <= last)
        {
            writable = false;
        }
    }
    arch_irq_restore(irq);
    return writable;
}
#endif

}

#endif // KICKOS_HAVE_MPU
