// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#ifndef KICKOS_TESTS_INTEGRATION_DRIVER_WITNESS_TWIN_H
#define KICKOS_TESTS_INTEGRATION_DRIVER_WITNESS_TWIN_H

#include <kickos/sys.h>

#include <stdint.h>

namespace driver_witness
{
    struct TwinAnswer
    {
        uint32_t line_index;
        uint32_t answered; // the calls this instance has answered, this one included
    };
}

#endif
