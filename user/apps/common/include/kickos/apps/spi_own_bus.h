// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The open of the SPI bus a task drives itself, the first entry of its composition's `watches`, whose
// lines so raise bit 0 of its notification.

#ifndef KICKOS_APPS_SPI_OWN_BUS_H
#define KICKOS_APPS_SPI_OWN_BUS_H

#include <kickos/driver/spi.h>
#include <kickos/sys.h>

#include <stdint.h>

namespace kickos::apps
{
    // 0, or the refusal.
    inline int32_t spi_own_bus(struct kos_spi_bus* bus, char const* name)
    {
        int const bound = kos_notify_bind(kos_grant_notify("/init/events"));
        if (bound != 0)
        {
            return bound;
        }
        struct kos_spi_bus_config cfg = {};
        cfg.events = 1u << 0;
        return kos_spi_bus_open(bus, name, &cfg);
    }
}

#endif
