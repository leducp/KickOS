// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The two clients of the bus the `spi` program serves (<kickos/apps/spi_selects.h>), on the channel's
// fixed rate and its hardware chip select.

#ifndef KICKOS_USER_APPS_XMC4800_RELAX_XMCSSC_SELECTS_H
#define KICKOS_USER_APPS_XMC4800_RELAX_XMCSSC_SELECTS_H

#include <kickos/apps/spi_selects.h>

namespace
{
    // hz 0 asks for the rate the channel was brought up at, the only one it takes.
    constexpr kickos::apps::spi_selects::Profile PROFILE = {"xmcselects", 0u, "selo0"};
}

#endif
