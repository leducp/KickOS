// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// An Ethernet PHY by its standard registers alone, those of IEEE 802.3 clause 22, over the MDIO of
// whichever controller an engine drives. What is one PHY's own is not here.

#ifndef KICKOS_SYSTEM_DRIVER_FRONT_ETH_PHY_H
#define KICKOS_SYSTEM_DRIVER_FRONT_ETH_PHY_H

#include <kickos/driver/eth.h>

#include <stdint.h>

namespace kickos::eth::phy
{
    // One MDIO access of the controller at `ctx`: the 16 bits read or 0, or a negative kos_errno.
    struct Mdio
    {
        void const* ctx;
        int32_t (*read)(void const* ctx, uint32_t address, uint32_t reg);
        int32_t (*write)(void const* ctx, uint32_t address, uint32_t reg, uint16_t value);
    };

    // Has the PHY at `address` negotiate, whatever its last user made of it, offering 10 and 100 Mbit/s and,
    // for `gigabit`, 1000 full duplex. A link that is up on the same offer stays up. With `loopback` it returns
    // what it is sent instead, at 100 Mbit/s full duplex. 0, -KOS_ENXIO where nothing answers, or the MDIO's
    // refusal.
    int32_t start(Mdio const& mdio, uint32_t address, bool gigabit, bool loopback);

    // The link as it is now, and what both ends agreed on: down until the negotiation is over. As start.
    int32_t link(Mdio const& mdio, uint32_t address, bool gigabit, struct kos_eth_link_state* out);
}

#endif
