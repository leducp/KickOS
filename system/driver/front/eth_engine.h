// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What an engine of the Ethernet class <kickos/driver/eth.h> gives the front, eth_front.cc. The front has
// refused null arguments and closed handles, and checked the configuration.

#ifndef KICKOS_SYSTEM_DRIVER_FRONT_ETH_ENGINE_H
#define KICKOS_SYSTEM_DRIVER_FRONT_ETH_ENGINE_H

#include <kickos/driver/eth.h>
#include <kickos/sys/cap_index.h>

#include <stdint.h>

namespace kickos::eth
{
    // The notification of a zeroed configuration: the standard output's place, where none can be.
    constexpr kos_cap_t NOT_NAMED = KOS_CAP_STDOUT;
}

namespace kickos::eth::engine
{
    // `window` is the place of the port's registers in the thread's spawn list, `name` its board row's.
    // `e` is all zero, and the front zeroes it again after a refusal.
    int32_t open(struct kos_eth* e, uint32_t window, char const* name, struct kos_eth_config* cfg);

    int32_t rx_take(struct kos_eth* e, void const** frame);
    int32_t rx_give(struct kos_eth* e, void const* frame);
    int32_t tx_take(struct kos_eth* e, void** room);
    // `len` is 0 or a length the class sends.
    int32_t tx_give(struct kos_eth* e, void* room, uint32_t len);
    int32_t link(struct kos_eth* e, struct kos_eth_link_state* out);
    int32_t coalesce_set(struct kos_eth* e, struct kos_eth_coalesce* c);
    int32_t close(struct kos_eth* e);
}

#endif
