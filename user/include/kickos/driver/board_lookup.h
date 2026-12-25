// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The lookups over the rows of a chip's generated <board_devices.h>. `Device` is that header's
// `device`: a row carries `name`, the path a class opens it as, and `device`, its /raw path.

#ifndef KICKOS_DRIVER_BOARD_LOOKUP_H
#define KICKOS_DRIVER_BOARD_LOOKUP_H

#include <stdint.h>

namespace kickos::driver
{
    constexpr bool board_text_equal(char const* a, char const* b)
    {
        while (*a != '\0' and *a == *b)
        {
            a++;
            b++;
        }
        return *a == *b;
    }

    constexpr bool board_text_starts(char const* text, char const* prefix)
    {
        while (*prefix != '\0' and *text == *prefix)
        {
            text++;
            prefix++;
        }
        return *prefix == '\0';
    }

    // The row a class opens as `path`, or nullptr.
    template <typename Device>
    constexpr Device const* board_device_named(Device const* rows, uint32_t count, char const* path)
    {
        for (uint32_t i = 0u; i < count; i++)
        {
            if (board_text_equal(rows[i].name, path))
            {
                return &rows[i];
            }
        }
        return nullptr;
    }

    // The pin a row of a class with roles wires as `role`, or nullptr.
    template <typename Device>
    constexpr auto board_pin_of(Device const& row, char const* role) -> decltype(row.pins)
    {
        for (uint32_t i = 0u; i < row.pin_count; i++)
        {
            if (row.pins[i].role != nullptr and board_text_equal(row.pins[i].role, role))
            {
                return &row.pins[i];
            }
        }
        return nullptr;
    }

    // The row wired over the raw device `raw`, a /raw path, or nullptr.
    template <typename Device>
    constexpr Device const* board_device_over(Device const* rows, uint32_t count, char const* raw)
    {
        for (uint32_t i = 0u; i < count; i++)
        {
            if (board_text_equal(rows[i].device, raw))
            {
                return &rows[i];
            }
        }
        return nullptr;
    }
}

#endif
