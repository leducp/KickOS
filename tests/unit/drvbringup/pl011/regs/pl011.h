// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Stands in for a chip's regs/pl011.h; the test supplies clock_hz and enable.

#ifndef KICKOS_TESTS_UNIT_DRVBRINGUP_PL011_REGS_PL011_H
#define KICKOS_TESTS_UNIT_DRVBRINGUP_PL011_REGS_PL011_H

#include <stdint.h>

#include "../../../../../arch/common/pl011_regs.h"

namespace kickos::pl011
{
    uint32_t clock_hz(uint32_t window);
    int32_t enable(uint32_t window);
}

#endif
