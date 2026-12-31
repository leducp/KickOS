// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What the composition gives a test, for a test that is nothing without it: a name it was not given ends its task.

#ifndef KICKOS_APPS_GIVEN_H
#define KICKOS_APPS_GIVEN_H

#include <kickos/kos.h>
#include <kickos/sys.h>

#include <stdlib.h>

namespace kickos::apps
{
    inline void need_given(int rc, char const* name)
    {
        if (rc != 0)
        {
            kos::print("ERROR: the composition does not give this task ");
            kos::print(name);
            kos::print("\n");
            exit(-rc);
        }
    }

    // The endpoint of a path the task calls.
    inline kos_cap_t endpoint(char const* path)
    {
        kos_cap_t cap = KOS_CAP_NONE;
        need_given(kos_find_endpoint(path, &cap), path);
        return cap;
    }

    // The endpoint of the path it serves.
    inline kos_cap_t served(char const* path)
    {
        kos_cap_t cap = KOS_CAP_NONE;
        need_given(kos_find_served(path, &cap), path);
        return cap;
    }

    inline struct kos_event event(char const* name)
    {
        struct kos_event found = {};
        need_given(kos_find_event(name, &found), name);
        return found;
    }

    inline kos_line_t line(char const* name)
    {
        kos_line_t found = {};
        need_given(kos_find_irq(name, &found), name);
        return found;
    }

    inline struct kos_window device(char const* name)
    {
        struct kos_window found = {};
        need_given(kos_find_device(name, &found), name);
        return found;
    }

    template <typename T>
    T* memory(char const* name)
    {
        struct kos_window found = {};
        need_given(kos_find_memory(name, &found), name);
        return static_cast<T*>(found.address);
    }
}

#endif
