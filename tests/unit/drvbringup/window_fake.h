// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The windows of the calling task, one or two and what a test adds, as kos_window_get and kos_find_device
// answer for them. It defines both names, so one source of a test program includes it.

#ifndef KICKOS_TESTS_UNIT_DRVBRINGUP_WINDOW_FAKE_H
#define KICKOS_TESTS_UNIT_DRVBRINGUP_WINDOW_FAKE_H

#include <kickos/driver/line_arm.h>
#include <kickos/sys.h>
#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/table.h>

#include <stdint.h>
#include <string.h>

#include <functional>
#include <map>
#include <string>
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

    // What the composition raises for each path the task watches, and for the lines of each /raw device.
    inline std::map<std::string, struct kos_event> g_events;
    // Each arming an open asked for, what it answers, and what a test does then.
    struct Arm
    {
        std::string device;
        uint32_t bits;
    };
    inline std::vector<Arm> g_arms;
    inline int32_t g_arm_rc = 0;
    inline std::function<void()> g_on_arm;

    // What a test does at each call below that enters the kernel.
    inline std::function<void()> g_on_window_call;

    inline void events_reset()
    {
        g_events.clear();
        g_arms.clear();
        g_arm_rc = 0;
        g_on_arm = nullptr;
    }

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
        if (kickos::test::g_on_window_call)
        {
            kickos::test::g_on_window_call();
        }
        kickos::test::WindowFake const* const w = kickos::test::window_at(index);
        if (w == nullptr)
        {
            return -KOS_EBADF;
        }
        *out = {reinterpret_cast<void*>(w->base), w->size, static_cast<uint16_t>(index), w->kind, 0u};
        return 0;
    }

    int kos_find_device(char const* name, struct kos_window* out)
    {
        if (kickos::test::g_on_window_call)
        {
            kickos::test::g_on_window_call();
        }
        std::vector<kickos::test::WindowFake const*> held = {&kickos::test::g_window, &kickos::test::g_second};
        for (kickos::test::WindowFake const& w : kickos::test::g_added)
        {
            held.push_back(&w);
        }
        *out = {};
        for (kickos::test::WindowFake const* w : held)
        {
            if (w->size != 0u and w->granted != nullptr and strcmp(name, w->granted) == 0)
            {
                *out = {reinterpret_cast<void*>(w->base), w->size, static_cast<uint16_t>(w->place), w->kind, 0u};
                return 0;
            }
        }
        return -KOS_EACCES;
    }

    int kos_find_event(char const* name, struct kos_event* out)
    {
        *out = {};
        auto const found = kickos::test::g_events.find(name);
        if (found == kickos::test::g_events.end())
        {
            return -KOS_ENOENT;
        }
        *out = found->second;
        return 0;
    }
}

namespace kickos::driver
{
    int32_t lines_arm(char const* device, struct kos_event const& given, struct kos_event* out)
    {
        struct kos_event event = given;
        auto const raised = kickos::test::g_events.find(device);
        if (given.bits == 0u and raised != kickos::test::g_events.end())
        {
            event = raised->second;
        }
        *out = event;
        if (event.bits == 0u)
        {
            return 0;
        }
        kickos::test::g_arms.push_back({device, event.bits});
        if (kickos::test::g_on_arm)
        {
            kickos::test::g_on_arm();
        }
        return kickos::test::g_arm_rc;
    }
}

#endif
