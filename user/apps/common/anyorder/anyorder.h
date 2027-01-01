// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What /shm/anyorder holds: what each call of each task answered, which main reads.

#ifndef KICKOS_USER_APPS_COMMON_ANYORDER_ANYORDER_H
#define KICKOS_USER_APPS_COMMON_ANYORDER_ANYORDER_H

#include <stdint.h>

namespace anyorder
{
    constexpr uint32_t CALLS = 5u;
    constexpr uint32_t ROWS = 5u;

    // One task writes it, over all its starts.
    struct Row
    {
        uint32_t starts;
        uint32_t calls;
        int32_t answer[CALLS];
    };

    struct Shared
    {
        Row row[ROWS];
    };
}

#endif
