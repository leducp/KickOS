// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What each task main creates tells it, in a page main lends it: its last window.

#ifndef KICKOS_USER_APPS_COMMON_DMAWIT_REPORT_H
#define KICKOS_USER_APPS_COMMON_DMAWIT_REPORT_H

#include <stdint.h>

namespace dmawit
{
    constexpr uint32_t DEVICE_PLACE = 0;

    // How long the device takes to answer a read, which the gate's QEMU arguments state
    // (tests/integration/gates/dmawit.cmake).
    constexpr uint64_t PERIOD_NS = 5000000000ull;

    struct Report
    {
        // Set last, once the rest is written.
        uint32_t done;
        int32_t rc;
        // The driver's: its block, the bytes of it that were not zero, whether the device had answered a
        // read nobody acknowledged, and when it asked for its own.
        uint64_t device;
        uint64_t size;
        uint32_t dirty;
        uint32_t late;
        uint64_t asked_ns;
        // The hog's: the frames left free, the pages it holds, when it had filled them, and how many no
        // longer held its pattern after the period.
        uint32_t free;
        uint32_t held;
        uint64_t filled_ns;
        uint32_t broken;
    };

    inline Report* report_of(void* page)
    {
        return static_cast<Report*>(page);
    }

    inline void finish(Report* r)
    {
        __atomic_store_n(&r->done, 1u, __ATOMIC_RELEASE);
    }
}

#endif
