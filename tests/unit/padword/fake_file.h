// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A register file that starts at 0 and keeps the order in which its registers were first reached.

#ifndef KICKOS_TESTS_UNIT_PADWORD_FAKE_FILE_H
#define KICKOS_TESTS_UNIT_PADWORD_FAKE_FILE_H

#include <algorithm>
#include <map>
#include <stdint.h>
#include <vector>

template <typename T>
struct FakeFile
{
    static inline std::map<uintptr_t, T> file;
    static inline std::vector<uintptr_t> order;

    static void clear()
    {
        file.clear();
        order.clear();
    }

    static volatile T& at(uintptr_t address)
    {
        if (std::find(order.begin(), order.end(), address) == order.end())
        {
            order.push_back(address);
        }
        return file[address];
    }

    // Whether `a` was reached, and before `b` was.
    static bool before(uintptr_t a, uintptr_t b)
    {
        auto const first = std::find(order.begin(), order.end(), a);
        return first != order.end() and first < std::find(order.begin(), order.end(), b);
    }
};

#endif
