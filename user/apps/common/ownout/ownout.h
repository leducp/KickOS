// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What ownout's programs tell each other.

#ifndef KICKOS_USER_APPS_COMMON_OWNOUT_OWNOUT_H
#define KICKOS_USER_APPS_COMMON_OWNOUT_OWNOUT_H

#include <kickos/sys/abi.h>

#include <stdint.h>

namespace ownout
{
    // One writer's record, in the order its fields are written.
    struct Record
    {
        int32_t flushed; // what its first drain answered
        uint32_t wrote;  // 1: its first lines went
        int32_t late;    // what write(1) returned for its late line, and its errno
        int32_t error;
        uint32_t ended; // 1: the two above are there
    };

    struct Shared
    {
        Record writer[2];
        uint32_t go; // 1, by main: write the late line
    };

    // The first byte of a call to a logger, past every operation of <kickos/sys/uart.h>.
    constexpr char TEXT = 'T'; // answers the text it holds
    constexpr char END = 'E';  // answers nothing and ends

    constexpr uint32_t TEXT_MAX = KOS_EP_MSG_MAX;
}

#endif
