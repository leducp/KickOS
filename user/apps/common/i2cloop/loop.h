// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What main asks of the device on its bus, over /svc/target: one request, then one report.

#ifndef KICKOS_USER_APPS_COMMON_I2CLOOP_LOOP_H
#define KICKOS_USER_APPS_COMMON_I2CLOOP_LOOP_H

#include <stdint.h>

namespace loop
{
    constexpr uint16_t ADDRESS = 0x42u;
    constexpr uint16_t NOBODY = 0x43u;
    constexpr uint16_t UNNAMED = 0x44u;

    // Past twice the controllers' FIFOs of 64 bytes.
    constexpr uint32_t LONGEST = 150u;

    enum Op : uint32_t
    {
        ARM,        // forget the last step, and supply `count` bytes to the reads that come
        ARM_SLOW,   // the same, the first of them SLOW_MS after it is asked for
        ARM_REFUSE, // refuse what is written after a first byte
        ARM_MUTE,   // never answer a read, which holds SCL low
        REPORT      // say what the step did
    };

    constexpr uint32_t SLOW_MS = 2u;

    struct Request
    {
        uint32_t op;
        uint32_t count;
        uint8_t bytes[LONGEST];
    };

    struct Report
    {
        int32_t rc;      // the device's bring-up: 0 or a negative kos_errno
        uint32_t heard;  // bytes written to it, the first LONGEST of them in `bytes`
        uint32_t stops_before_read;
        uint32_t lost;   // receive overruns
        uint8_t bytes[LONGEST];
    };
}

#endif
