// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The one window of the calling thread's spawn list, as kos_window_get and kos_grant_mmio answer
// for it. It defines both names, so one source of a test program includes it.

#ifndef KICKOS_TESTS_UNIT_DRVBRINGUP_WINDOW_FAKE_H
#define KICKOS_TESTS_UNIT_DRVBRINGUP_WINDOW_FAKE_H

#include <kickos/sys.h>
#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/table.h>

#include <stdint.h>
#include <string.h>

namespace kickos::test
{
    struct WindowFake
    {
        uint32_t place = 0u;
        uintptr_t base = 0u;
        uint32_t size = 0u;
        uint8_t kind = KOS_WINDOW_DEVICE;
        // The /raw path the thread holds a grant of, nullptr for none.
        char const* granted = nullptr;
    };

    inline WindowFake g_window;
}

extern "C"
{
    int kos_window_get(uint32_t index, struct kos_window* out)
    {
        kickos::test::WindowFake const& w = kickos::test::g_window;
        if (index != w.place)
        {
            return -KOS_EBADF;
        }
        *out = {w.base, w.size, w.kind, 0u};
        return 0;
    }

    kos_window_t kos_grant_mmio(char const* name)
    {
        kickos::test::WindowFake const& w = kickos::test::g_window;
        if (w.granted == nullptr or strcmp(name, w.granted) != 0)
        {
            return {nullptr, 0u, KOS_TABLE_NONE};
        }
        return {reinterpret_cast<void*>(w.base), w.size, static_cast<uint16_t>(w.place)};
    }
}

#endif
