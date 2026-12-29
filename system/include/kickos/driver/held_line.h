// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#ifndef KICKOS_DRIVER_HELD_LINE_H
#define KICKOS_DRIVER_HELD_LINE_H

#include <stdint.h>

namespace kickos::driver
{
    // The index, among its device's lines, of the first line of `device` the calling task holds: 0 where it
    // holds none. `device` is a /raw path, or null for none, and a channel's lines are its module's.
    uint16_t held_line(char const* device);
}

#endif
