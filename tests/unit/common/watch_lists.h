// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The watches of a task as its list holds them (kernel/task/task_watch.cc): a link is a task slot
// plus one in its high byte and a capability index in its low one, 0 for none; an entry's obj_gen
// holds its previous link in the high half and its next in the low one.

#ifndef KICKOS_TESTS_UNIT_COMMON_WATCH_LISTS_H
#define KICKOS_TESTS_UNIT_COMMON_WATCH_LISTS_H

#include <gtest/gtest.h>

#include <kickos/cap.h>
#include <kickos/instance.h>
#include <kickos/kernel.h>
#include <kickos/task.h>

#include <stdint.h>

#include <algorithm>
#include <vector>

namespace kickos::testfix
{
    // The CAP_WATCH of `t` that `link` names, or null where it names none.
    inline CapEntry const* watch_entry_of(uint16_t link, Task const* t)
    {
        int const slot = (link >> 8) - 1;
        uint32_t const index = link & 0xFFu;
        PoolSpan<Task> const tasks = kernel().tasks();
        if (slot < 0 or slot >= tasks.size())
        {
            return nullptr;
        }
        CapTable const& table = tasks[slot].caps;
        if (index < KICKOS_CAP_FIRST_DYNAMIC or index >= table.width)
        {
            return nullptr;
        }
        CapEntry const* const e = cap_slot(table.chunks, index);
        if (e->type != static_cast<uint8_t>(CapType::CAP_WATCH) or &tasks[e->watched] != t)
        {
            return nullptr;
        }
        return e;
    }

    // `t`'s list from its head, each entry's link. A link that names no watch of `t`, a back link
    // that disagrees with the walk, or an entry listed twice fails the test and ends the walk.
    inline std::vector<uint16_t> watch_list(Task const* t)
    {
        std::vector<uint16_t> out;
        uint16_t prev = 0;
        for (uint16_t x = t->watches; x != 0;)
        {
            CapEntry const* const e = watch_entry_of(x, t);
            if (e == nullptr or (e->obj_gen >> 16) != prev or std::find(out.begin(), out.end(), x) != out.end())
            {
                ADD_FAILURE() << "the watch list is broken at link " << x;
                break;
            }
            out.push_back(x);
            prev = x;
            x = static_cast<uint16_t>(e->obj_gen & 0xFFFFu);
        }
        return out;
    }
}

#endif
