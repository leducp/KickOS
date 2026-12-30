// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What /shm/starts holds: latecon writes it over its instances, and main reads it.

#ifndef KICKOS_USER_APPS_COMMON_DRVREADY_STARTS_H
#define KICKOS_USER_APPS_COMMON_DRVREADY_STARTS_H

#include <stdint.h>

namespace drvready
{
    struct Starts
    {
        uint32_t count;
        uint32_t ready; // 1 from just before the first receive
    };
}

#endif
