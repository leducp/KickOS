// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The windows of the calling thread's spawn list, one or two and what a test adds, as kos_window_get and kos_grant_mmio
// answer for them. It defines both names, so one source of a test program includes it.

#ifndef KICKOS_TESTS_UNIT_DRVBRINGUP_WINDOW_FAKE_H
#define KICKOS_TESTS_UNIT_DRVBRINGUP_WINDOW_FAKE_H

#include <kickos/sys.h>
#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/table.h>

#include <stdint.h>
#include <string.h>

#include <vector>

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
    // A second window, held once a test gives it a size.
    inline WindowFake g_second;
    // Windows a test adds, each at the place it says.
    inline std::vector<WindowFake> g_added;

    inline WindowFake const* window_at(uint32_t place)
    {
        if (place == g_window.place)
        {
            return &g_window;
        }
        if (g_second.size != 0u and place == g_second.place)
        {
            return &g_second;
        }
        for (WindowFake const& w : g_added)
        {
            if (w.place == place)
            {
                return &w;
            }
        }
        return nullptr;
    }
}

extern "C"
{
    int kos_window_get(uint32_t index, struct kos_window* out)
    {
        kickos::test::WindowFake const* const w = kickos::test::window_at(index);
        if (w == nullptr)
        {
            return -KOS_EBADF;
        }
        *out = {w->base, w->size, w->kind, 0u};
        return 0;
    }

    kos_window_t kos_grant_mmio(char const* name)
    {
        std::vector<kickos::test::WindowFake const*> held = {&kickos::test::g_window, &kickos::test::g_second};
        for (kickos::test::WindowFake const& w : kickos::test::g_added)
        {
            held.push_back(&w);
        }
        for (kickos::test::WindowFake const* w : held)
        {
            if (w->size != 0u and w->granted != nullptr and strcmp(name, w->granted) == 0)
            {
                return {reinterpret_cast<void*>(w->base), w->size, static_cast<uint16_t>(w->place)};
            }
        }
        return {nullptr, 0u, KOS_TABLE_NONE};
    }
}

#endif
