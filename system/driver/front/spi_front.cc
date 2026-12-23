// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The front of the SPI class <kickos/driver/spi.h> over a local engine: its open by name. The
// engine defines kos_spi_bus_open_window and the rest of the class.

#include <kickos/driver/spi.h>

#include <kickos/sys/errno.h>

#include "class_name.h"

#include <stdint.h>

extern "C"
{

int32_t kos_spi_bus_open(struct kos_spi_bus* b, char const* name,
                         struct kos_spi_bus_config const* cfg)
{
    if (b == nullptr or name == nullptr or cfg == nullptr)
    {
        return -KOS_EINVAL;
    }
    b->regs = 0u;
    b->ep = KOS_CAP_NONE;
    kickos::driver::front::Named bus;
    int32_t const found = kickos::driver::front::resolve("/dev/spi", name, &bus);
    if (found != 0)
    {
        return found;
    }
    return kos_spi_bus_open_window(b, bus.window, bus.device, cfg);
}

}
