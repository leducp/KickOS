// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// PMSAv7 (ARMv7-M ARM B3.5): the highest-numbered enabled region matching an address decides
// it, and an address no region matches is privileged-only.

#undef KICKOS_ARM_MPU
#define KICKOS_ARM_MPU KICKOS_ARM_MPU_PMSAV7
#define arch_mpu_encode hw_pmsav7_encode
#define arch_mpu_apply hw_pmsav7_apply_unused
#define arch_mpu_apply_now hw_pmsav7_apply_now_unused
#define arch_mpu_encoded hw_pmsav7_encoded
#define arch_mpu_slot hw_pmsav7_slot
#define arch_mpu_slot_seated hw_pmsav7_slot_seated
#define arch_mpu_encode_stack hw_pmsav7_encode_stack
#define arch_mpu_encoded_seated hw_pmsav7_seated
#define arch_mpu_region_encodable hw_pmsav7_encodable
#define arch_mpu_min_region hw_pmsav7_min_region

#include "arch/arm/armv7m/include/kickos/arch/mpu_encoded.h"
#include "hw.h"

#include "arch/arm/common/arch_mpu_encode_default.cc"

static size_t g_min_region = 32u;

extern "C" size_t hw_pmsav7_min_region(void)
{
    return g_min_region;
}

extern "C" bool hw_pmsav7_encodable(uintptr_t base, size_t size)
{
    return kickos::arm::region_encodable(base, size, g_min_region, true);
}

bool hw_armv7m_pmsav7_stack_seated(uintptr_t base, size_t size)
{
    // Not zeroed: the encoder owes every word.
    hw_pmsav7_slot own = {~0u, ~0u};
    hw_pmsav7_encode_stack(base, size, &own);
    return hw_pmsav7_slot_seated(&own) or (own.rasr & 1u) != 0;
}

bool hw_armv6m_pmsav7_stack_seated(uintptr_t base, size_t size)
{
    g_min_region = 256u;
    bool const seated = hw_armv7m_pmsav7_stack_seated(base, size);
    g_min_region = 32u;
    return seated;
}

HwAccess hw_armv6m_pmsav7(arch_mpu_region const* regions, size_t n, uintptr_t addr,
                          uint32_t* seated, arch_mpu_region const* stack)
{
    g_min_region = 256u;
    HwAccess const got = hw_armv7m_pmsav7(regions, n, addr, seated, stack);
    g_min_region = 32u;
    return got;
}

HwAccess hw_armv7m_pmsav7(arch_mpu_region const* regions, size_t n, uintptr_t addr,
                          uint32_t* seated, arch_mpu_region const* stack)
{
    hw_pmsav7_encoded img = {};
    *seated = hw_pmsav7_encode(regions, n, &img);
    hw_pmsav7_slot own = {};
    if (stack != nullptr)
    {
        hw_pmsav7_encode_stack(stack->base, stack->size, &own);
    }
    hw_pmsav7_slot slots[ARCH_MPU_ENCODED_SLOTS];
    hw_slots(img, own, slots);
    int ap = -1;
    // A region below the part's floor, or a subregion disabled in one, is UNPREDICTABLE there.
    for (unsigned i = 0; i < ARCH_MPU_ENCODED_SLOTS; i++)
    {
        uint64_t const size = uint64_t(1) << (((slots[i].rasr >> 1) & 0x1Fu) + 1u);
        if ((slots[i].rasr & 1u) != 0 and (size < g_min_region or (size < 256u and (slots[i].rasr & 0xFF00u) != 0)))
        {
            *seated = 0;
        }
    }
    for (unsigned i = 0; i < ARCH_MPU_ENCODED_SLOTS; i++)
    {
        uint32_t const rasr = slots[i].rasr;
        if ((rasr & 1u) == 0)
        {
            continue;
        }
        uint64_t const size = uint64_t(1) << (((rasr >> 1) & 0x1Fu) + 1u);
        uint64_t const base = slots[i].rbar & ~uint64_t(0x1F) & ~(size - 1u);
        if (addr < base or addr - base >= size)
        {
            continue;
        }
        if (size >= 256u and ((rasr >> (8u + (addr - base) / (size / 8u))) & 1u) != 0)
        {
            continue;
        }
        ap = static_cast<int>((rasr >> 24) & 7u);
    }
    // AP: 2 user read-only, 3 user read/write, 6 and 7 read-only; the rest user no access.
    HwAccess got = {false, false};
    if (ap == 2 or ap == 3 or ap == 6 or ap == 7)
    {
        got.read = true;
    }
    if (ap == 3)
    {
        got.write = true;
    }
    return got;
}
