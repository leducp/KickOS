/* SPDX-License-Identifier: CECILL-C
 * Copyright (c) 2026 Philippe Leduc
 *
 * Values assembly and C both program on the way down to EL1: preprocessor definitions only.
 */

#ifndef KICKOS_ARCH_ARM64_COMMON_EL2_H
#define KICKOS_ARCH_ARM64_COMMON_EL2_H

/* ICC_SRE_EL2 and ICC_SRE_EL3 (GIC architecture specification IHI 0069H.b, 12.2.24 and 12.2.25):
 * SRE [0], Enable [3]. */
#define KICKOS_ARM64_ICC_SRE_ON     ((1 << 3) | (1 << 0))

/* SPSR_ELx for a return to EL1h with D, A, I and F masked (DDI 0487 M.b C5.2.21): M[3:0] 0b0101,
 * F [6], I [7], A [8], D [9]. */
#define KICKOS_ARM64_SPSR_EL1H_MASKED  ((1 << 9) | (1 << 8) | (1 << 7) | (1 << 6) | 0x5)

#endif
