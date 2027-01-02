// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A PMSAv7 MPU the host can look inside, standing in for the silicon one under
// KICKOS_ARM_REGS_FROM_SEAM. The backend under test writes the REAL register addresses out
// of arch/arm/common/regs.h; this file is the window they land in, so the register map is
// never copied and a moved address is a failed lookup here rather than a silent pass.
//
// Descriptor banking is modelled, not faked: a write to MPU_RBAR/MPU_RASR lands in the
// descriptor MPU_RNR last selected, exactly as the hardware routes it.

#ifndef KICKOS_TESTS_UNIT_MPULOAD_ARM_REGS_SEAM_H
#define KICKOS_TESTS_UNIT_MPULOAD_ARM_REGS_SEAM_H

#include <stddef.h>
#include <stdint.h>

#include "mpu.h" // kickos_arm_mpu_fixed_region, the chip hook this seam answers

namespace kickos
{
    namespace testfix
    {
        // The widest part in the fleet (the Cortex-M7 on imxrt1062).
        constexpr size_t MPU_HW_SLOTS = 16;
        constexpr int SPIN_EXIT = 3;

        struct FakeDescriptor
        {
            uint32_t rbar;
            uint32_t rasr;
            unsigned touches; // accesses to its RBAR or RASR
        };

        struct FakeMpu
        {
            FakeDescriptor desc[MPU_HW_SLOTS];
            uint32_t rnr;
            uint32_t ctrl;
            uint32_t shcsr;
            unsigned dregion; // MPU_TYPE DREGION, the descriptors this part implements
            unsigned ctrl_touches;
            unsigned live_moves; // a base accessed while its descriptor was enabled
            // Every descriptor write so far was followed by a DSB and then an ISB.
            bool in_force;
            bool dsb_since_write;
            unsigned unknown; // accesses to an address or a descriptor the part does not have
        };

        extern FakeMpu g_mpu;

        // The MPU off, each descriptor holding an enabled stale region, as RASR resets UNKNOWN.
        void mpu_reset(unsigned dregion, struct kickos_arm_mpu_fixed_region const* rows, size_t n);

        // Zeroes the counts alone.
        void mpu_clear_trace();
    }
}

#endif
