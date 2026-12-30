// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Each backend's real encoder, and the access its hardware grants user mode at one address,
// decoded out of the image that encoder wrote. Each hw_<backend>.cc includes its own
// mpu_encoded.h ahead of this header, so the struct this header's arch.h names is that backend's.

#ifndef KICKOS_TESTS_UNIT_MPUOVERLAP_HW_H
#define KICKOS_TESTS_UNIT_MPUOVERLAP_HW_H

#include <kickos/arch/arch.h>

#include <stddef.h>
#include <stdint.h>

struct HwAccess
{
    bool read;
    bool write;
};

// A task's regions in slot order through the backend's encoder, with a thread's stack, null for
// none, in its own slot; answers the user access at `addr` and the encoder's seating of the regions.
using HwRun = HwAccess (*)(arch_mpu_region const* regions, size_t n, uintptr_t addr,
                           uint32_t* seated, arch_mpu_region const* stack);

HwAccess hw_armv7m_pmsav7(arch_mpu_region const*, size_t, uintptr_t, uint32_t*,
                          arch_mpu_region const* stack = nullptr);
// The same encoder told an ARMv6-M's floor, a region of 256 bytes.
HwAccess hw_armv6m_pmsav7(arch_mpu_region const*, size_t, uintptr_t, uint32_t*,
                          arch_mpu_region const* stack = nullptr);
HwAccess hw_armv7m_pmsav8(arch_mpu_region const*, size_t, uintptr_t, uint32_t*,
                          arch_mpu_region const* stack = nullptr);
HwAccess hw_armv7m_sysmpu(arch_mpu_region const*, size_t, uintptr_t, uint32_t*,
                          arch_mpu_region const* stack = nullptr);
HwAccess hw_rv32imac(arch_mpu_region const*, size_t, uintptr_t, uint32_t*,
                          arch_mpu_region const* stack = nullptr);
HwAccess hw_rv32imac_code_window(arch_mpu_region const*, size_t, uintptr_t base, uintptr_t top,
                                 uintptr_t at, bool* exec);
HwAccess hw_rxv3(arch_mpu_region const*, size_t, uintptr_t, uint32_t*,
                          arch_mpu_region const* stack = nullptr);
HwAccess hw_sim(arch_mpu_region const*, size_t, uintptr_t, uint32_t*,
                          arch_mpu_region const* stack = nullptr);

// Whether the backend's encoder seats a descriptor of a thread's own for the stack region.
using HwStackSeated = bool (*)(uintptr_t base, size_t size);

bool hw_armv7m_pmsav7_stack_seated(uintptr_t base, size_t size);
bool hw_armv6m_pmsav7_stack_seated(uintptr_t base, size_t size);
bool hw_armv7m_pmsav8_stack_seated(uintptr_t base, size_t size);
bool hw_armv7m_sysmpu_stack_seated(uintptr_t base, size_t size);
bool hw_rv32imac_stack_seated(uintptr_t base, size_t size);
bool hw_rxv3_stack_seated(uintptr_t base, size_t size);

#ifdef ARCH_MPU_STACK_SLOT
// The descriptors in the order of their hardware numbers.
template <class Image, class Slot>
void hw_slots(Image const& task, Slot const& stack, Slot (&out)[ARCH_MPU_ENCODED_SLOTS])
{
    unsigned from = 0;
    for (unsigned i = 0; i < ARCH_MPU_ENCODED_SLOTS; i++)
    {
        if (i == ARCH_MPU_STACK_SLOT)
        {
            out[i] = stack;
            continue;
        }
        out[i] = task.slot[from];
        from++;
    }
}
#endif

// What every encoder here is told it can name: a power of two of at least 32 bytes on its own
// alignment, which each backend's own rule admits too.
inline bool hw_encodable(uintptr_t base, size_t size)
{
    return size >= 32u and (size & (size - 1u)) == 0 and (base & (size - 1u)) == 0;
}

#endif
