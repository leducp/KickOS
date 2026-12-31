// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The open by name of every class front. The build states KICKOS_CHIP_NAMESPACE, the namespace
// the chip's generated <board_devices.h> opens.

#ifndef KICKOS_SYSTEM_DRIVER_FRONT_CLASS_NAME_H
#define KICKOS_SYSTEM_DRIVER_FRONT_CLASS_NAME_H

#include <kickos/driver/board_lookup.h>

#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <board_devices.h>

#include <stdint.h>

namespace kickos::driver::front
{
    namespace board = KICKOS_CHIP_NAMESPACE::board;

    struct Named
    {
        char const* device; // the board row's /raw path
        uint32_t window;    // the place of its window in the task's window list
    };

    // The name of the i-th board row within the class whose names start with `prefix` and whose raw device
    // the caller holds a grant of, or nullptr past the last.
    inline char const* name_at(char const* prefix, uint32_t i)
    {
        for (uint32_t row = 0u; row < board::device_count; row++)
        {
            board::device const& device = board::devices[row];
            if (not board_text_starts(device.name, prefix)
                or kos_window_addr(kos_grant_mmio(device.device)) == nullptr)
            {
                continue;
            }
            if (i == 0u)
            {
                return device.name;
            }
            i--;
        }
        return nullptr;
    }

    // The board device `name` names within the class whose names start with `prefix`
    // ("/dev/uart"), and the window the caller's grant of its raw device gives. Returns 0 with
    // *out set, -KOS_ENOENT for a name of another class or one no board row carries, or
    // -KOS_EACCES for a row whose raw device the caller holds no grant of.
    inline int32_t resolve(char const* prefix, char const* name, Named* out)
    {
        if (not board_text_starts(name, prefix))
        {
            return -KOS_ENOENT;
        }
        board::device const* const row =
            board_device_named(board::devices, board::device_count, name);
        if (row == nullptr)
        {
            return -KOS_ENOENT;
        }
        kos_window_t const granted = kos_grant_mmio(row->device);
        if (kos_window_addr(granted) == nullptr)
        {
            return -KOS_EACCES;
        }
        out->device = row->device;
        out->window = kos_window_index(granted);
        return 0;
    }
}

#endif
