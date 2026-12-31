// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The two clients of the bus the `spi` program serves (<kickos/apps/spi_selects.h>), with no chip select
// and no part on the bus.

#ifndef KICKOS_USER_APPS_FRDMK64F_K64DSPI_SELECTS_H
#define KICKOS_USER_APPS_FRDMK64F_K64DSPI_SELECTS_H

#include <kickos/apps/spi_selects.h>

namespace
{
    constexpr kickos::apps::spi_selects::Profile PROFILE = {"k64selects", 1000000u, "PTC4"};
}

#endif
