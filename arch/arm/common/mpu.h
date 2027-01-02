// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// ARM PMSA fixed-region seam. A chip may declare THREAD-INVARIANT MPU regions, programmed ONCE at
// init into the LOW descriptor slots; the per-thread grants (kickos_arch_mpu_load) sit ABOVE
// them and override the fixed background (PMSAv7: highest-numbered region wins). The rows carry
// raw PMSAv7 base+RASR so a chip can encode AP/type values (no-access, priv-RO, Device,
// Strongly-ordered) the portable R/W/X/DEV vocabulary cannot.

#ifndef KICKOS_ARCH_ARM_COMMON_MPU_H
#define KICKOS_ARCH_ARM_COMMON_MPU_H

#include <stddef.h>
#include <stdint.h>

extern "C"
{
    struct kickos_arm_mpu_fixed_region
    {
        uint32_t base; // region base (naturally aligned to size)
        uint32_t rasr; // fully-encoded PMSAv7 MPU_RASR (ENABLE|size|AP|TEX/C/B|XN)
    };

    // Weak chip hook: the chip's always-present regions, in the LOW slots. Defaults to none.
    size_t kickos_arm_mpu_fixed(struct kickos_arm_mpu_fixed_region const** out);

    // PMSAv7: writes the fixed regions, disables every other slot and enables the MPU for good. The
    // first step of the core's bring-up, which a chip with fixed rows calls before it enables a
    // cache.
    void kickos_arm_mpu_init(void);
}

#endif
