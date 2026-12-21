// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The front of the UART class <kickos/driver/uart.h>: its open by name, over the image's one
// engine, which defines kos_uart_open_window. The build states KICKOS_CHIP_NAMESPACE, the
// namespace the chip's generated <board_devices.h> opens.

#include <kickos/driver/uart.h>

#include <kickos/sys/errno.h>

#include "class_name.h"

#include <stdint.h>

extern "C"
{

int32_t kos_uart_open(struct kos_uart* u, char const* name, struct kos_uart_config const* cfg)
{
    if (u == nullptr or name == nullptr or cfg == nullptr)
    {
        return -KOS_EINVAL;
    }
    u->regs = 0u;
    kickos::driver::front::Named uart;
    int32_t const found = kickos::driver::front::resolve("/dev/uart", name, &uart);
    if (found != 0)
    {
        return found;
    }
    return kos_uart_open_window(u, uart.window, uart.device, cfg);
}

}
