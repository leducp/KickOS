// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The engine of a chip that has none: no bus opens on a window here, so the calls past the open are
// reached with a closed one alone. A bus another task serves opens as on any chip.

#include "spi_engine.h"

#include <kickos/sys/errno.h>
#include <kickos/sys/table.h> // KOS_TABLE_NONE

namespace kickos::spi::engine
{

int32_t bus_open_window(struct kos_spi_bus* b, uint32_t, char const*, struct kos_spi_bus_config const* cfg)
{
    if (b == nullptr or cfg == nullptr)
    {
        return -KOS_EINVAL;
    }
    *b = {};
    b->window = KOS_TABLE_NONE;
    b->ep = KOS_CAP_NONE;
    return -KOS_ENOTSUP;
}

int32_t device_open(struct kos_spi_device*, struct kos_spi_bus*, struct kos_spi_device_config const*)
{
    return -KOS_EINVAL;
}

int32_t transfer(struct kos_spi_device*, struct kos_bus_seg const*, uint8_t, unsigned char*, uint32_t)
{
    return -KOS_EINVAL;
}

int32_t bus_close(struct kos_spi_bus*)
{
    return 0;
}

}
