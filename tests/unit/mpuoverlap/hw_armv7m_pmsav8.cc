// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// PMSAv8 (ARMv8-M ARM, MPU region matching): an address two enabled regions match faults, and
// one no region matches is privileged-only.

#undef KICKOS_ARM_MPU
#define KICKOS_ARM_MPU KICKOS_ARM_MPU_PMSAV8
#define arch_mpu_encode hw_pmsav8_encode_unused
#define arch_mpu_apply hw_pmsav8_apply_unused
#define arch_mpu_apply_now hw_pmsav8_apply_now_unused
#define arch_mpu_encoded hw_pmsav8_encoded
#define arch_mpu_slot hw_pmsav8_slot
#define arch_mpu_slot_seated hw_pmsav8_slot_seated
#define arch_mpu_encode_stack hw_pmsav8_encode_stack
#define arch_mpu_encoded_seated hw_pmsav8_seated
#define arch_mpu_region_encodable hw_pmsav8_encodable

#include "arch/arm/armv7m/include/kickos/arch/mpu_encoded.h"
#include "hw.h"

#include "arch/arm/common/pmsav8_encode.h"

extern "C" bool hw_pmsav8_encodable(uintptr_t base, size_t size)
{
    return hw_encodable(base, size);
}

bool hw_armv7m_pmsav8_stack_seated(uintptr_t base, size_t size)
{
    // Not zeroed: the encoder owes every word.
    hw_pmsav8_slot own = {~0u, ~0u};
    kickos::arm::pmsav8_encode_slot(base, size, ARCH_MPU_R | ARCH_MPU_W, &own);
    return hw_pmsav8_slot_seated(&own) or (own.rlar & 1u) != 0;
}

HwAccess hw_armv7m_pmsav8(arch_mpu_region const* regions, size_t n, uintptr_t addr,
                          uint32_t* seated, arch_mpu_region const* stack)
{
    hw_pmsav8_encoded img = {};
    *seated = kickos::arm::pmsav8_encode(regions, n, &img);
    hw_pmsav8_slot own = {};
    if (stack != nullptr)
    {
        kickos::arm::pmsav8_encode_slot(stack->base, stack->size, ARCH_MPU_R | ARCH_MPU_W, &own);
    }
    hw_pmsav8_slot slots[ARCH_MPU_ENCODED_SLOTS];
    hw_slots(img, own, slots);
    unsigned matches = 0;
    uint32_t ap = 0;
    for (unsigned i = 0; i < ARCH_MPU_ENCODED_SLOTS; i++)
    {
        if ((slots[i].rlar & 1u) == 0)
        {
            continue;
        }
        uint64_t const base = slots[i].rbar & ~uint32_t(0x1F);
        uint64_t const limit = slots[i].rlar | uint32_t(0x1F);
        if (addr >= base and addr <= limit)
        {
            matches++;
            ap = (slots[i].rbar >> 1) & 3u;
        }
    }
    // AP: 1 read/write at any privilege, 3 read-only at any privilege; 0 and 2 privileged-only.
    HwAccess got = {false, false};
    if (matches == 1 and (ap == 1 or ap == 3))
    {
        got.read = true;
        got.write = (ap == 1);
    }
    return got;
}
