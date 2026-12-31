// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

// Lone-TU fallback (arch/CMakeLists.txt states the rule): exactly one symbol, so a backend
// definition keeps this archive member unextracted. PMSAv7 region encoding; a chip with a
// different MPU or a v8-M core defines its own arch_mpu_encode beside its own commit.

#include <kickos/arch/arch.h>

#include "pmsa_subregion.h"
#include "regs.h"

#include <bit>
#include <stddef.h>
#include <stdint.h>

// KICKOS_ARM_MPU_PMSAV7 implies KICKOS_HAVE_MPU.
#if KICKOS_ARM_MPU == KICKOS_ARM_MPU_PMSAV7

namespace
{
    // One region as an MPU_RASR value. attr is the UNPRIVILEGED access; supervisor comes from
    // the PRIVDEFENA background. `size` is a power of two >= 32 with a naturally aligned base,
    // which is what arch_mpu_region_encodable admits.
    uint32_t mpu_rasr(size_t size, uint32_t attr)
    {
        using namespace kickos::arm;
        uint32_t const size_field = static_cast<uint32_t>(std::countr_zero(size)) - 1u;
        uint32_t rasr = MPU_RASR_ENABLE | (size_field << 1);
        if (attr & ARCH_MPU_X)
        {
            rasr |= MPU_RASR_AP_RO | MPU_RASR_MEM_NORMAL; // code: RO + executable
        }
        else if (attr & ARCH_MPU_DEV)
        {
            rasr |= MPU_RASR_AP_RW | MPU_RASR_XN | MPU_RASR_MEM_DEVICE; // MMIO
        }
        else if (attr & ARCH_MPU_NOCACHE)
        {
            rasr |= MPU_RASR_AP_RW | MPU_RASR_XN | MPU_RASR_MEM_NORMAL_NC; // bus-master shared
        }
        else
        {
            rasr |= MPU_RASR_AP_RW | MPU_RASR_XN | MPU_RASR_MEM_NORMAL; // data/stack
        }
        if ((attr & (ARCH_MPU_X | ARCH_MPU_W)) == 0)
        {
            rasr = (rasr & ~MPU_RASR_AP_RW) | MPU_RASR_AP_URO; // a read-only window
        }
        return rasr;
    }

    // RASR carries ctz(size) and RBAR masks the base down to a 32-byte boundary, so a region
    // PMSAv7 cannot name would be programmed as a window elsewhere. A privileged thread's non-pow2
    // whole-arena grant lands here and runs on the PRIVDEFENA background instead.
    void encode_slot(uintptr_t base, size_t size, uint32_t attr, struct arch_mpu_slot* out)
    {
        out->rbar = 0;
        out->rasr = 0;
        if (not arch_mpu_region_encodable(base, size))
        {
            return;
        }
        uint32_t disabled = 0;
        if (kickos::arm::subregion_run(base, size, arch_mpu_min_region()))
        {
            size_t const min = arch_mpu_min_region();
            disabled = kickos::arm::subregion_disable(base, size, min);
            base -= base % min;
            size = min;
        }
        out->rbar = static_cast<uint32_t>(base);
        out->rasr = mpu_rasr(size, attr) | disabled;
    }
}

extern "C" uint32_t arch_mpu_encode(struct arch_mpu_region const* regions, size_t n,
                                    struct arch_mpu_encoded* out)
{
    uint32_t seated = 0;
    for (size_t i = 0; i < ARCH_MPU_TASK_SLOTS; i++)
    {
        out->slot[i] = {};
        if (i < n)
        {
            encode_slot(regions[i].base, regions[i].size, regions[i].attr, &out->slot[i]);
        }
        if (arch_mpu_slot_seated(&out->slot[i]))
        {
            seated |= static_cast<uint32_t>(1) << i;
        }
    }
    return seated;
}

extern "C" void arch_mpu_encode_stack(uintptr_t base, size_t size, struct arch_mpu_slot* out)
{
    encode_slot(base, size, ARCH_MPU_R | ARCH_MPU_W, out);
}

#endif
