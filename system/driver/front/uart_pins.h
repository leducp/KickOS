// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A UART's pins as its board row states them. The build states KICKOS_CHIP_NAMESPACE, the namespace
// the chip's generated <board_devices.h> opens.

#ifndef KICKOS_SYSTEM_DRIVER_FRONT_UART_PINS_H
#define KICKOS_SYSTEM_DRIVER_FRONT_UART_PINS_H

#include <kickos/driver/board_lookup.h>
#include <kickos/sys.h> // kos_pinmux_set
#include <kickos/sys/errno.h>

#include <board_devices.h>

#include <stdint.h>

namespace kickos::driver::front
{
    // The board row the `device` of a kos_uart_open_window names, or nullptr.
    inline KICKOS_CHIP_NAMESPACE::board::device const* uart_row(char const* device)
    {
        namespace board = KICKOS_CHIP_NAMESPACE::board;
        if (device == nullptr)
        {
            return nullptr;
        }
        if (board_text_starts(device, "/dev/"))
        {
            return board_device_named(board::devices, board::device_count, device);
        }
        return board_device_over(board::devices, board::device_count, device);
    }

    // Routes each pin of the channel's board row onto it, pad settings included. 0, also for a
    // channel no row wires, whose pins stay as they are, -KOS_ENOENT for a /dev name no row
    // carries, or what kos_pinmux_set refused.
    inline int32_t uart_pins_route(char const* device)
    {
        KICKOS_CHIP_NAMESPACE::board::device const* const row = uart_row(device);
        if (row == nullptr)
        {
            if (device != nullptr and board_text_starts(device, "/dev/"))
            {
                return -KOS_ENOENT;
            }
            return 0;
        }
        for (uint32_t i = 0u; i < row->pin_count; i++)
        {
            int32_t const rc = kos_pinmux_set(row->pins[i].pin, row->pins[i].select);
            if (rc != 0)
            {
                return rc;
            }
        }
        return 0;
    }
}

#endif
