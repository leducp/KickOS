// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#ifndef KICKOS_DRIVER_LINE_ARM_H
#define KICKOS_DRIVER_LINE_ARM_H

#include <kickos/sys/abi.h>

#include <stdint.h>

namespace kickos::driver
{
    // Arms the lines of `device` the calling task holds that raise `given`, or were attached by the task itself
    // (kos_watch), and takes no bit. Where `given` is all zero: the lines the composition attached, *out being
    // the event of /self/events they raise, all zero for none. `device` is a /raw path, or null for none.
    // 0, or what kos_irq_ack refused.
    int32_t lines_arm(char const* device, struct kos_event const& given, struct kos_event* out);
}

#endif
