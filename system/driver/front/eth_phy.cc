// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// See eth_phy.h. Registers 0 to 5 are cited from a PHY's datasheet, the DP83825I's (TI SNLS638A, 7.6.1 to
// 7.6.6). 9, 10 and 15 are those of 1000BASE-T, IEEE 802.3 22.2.4.4 and 40.5.1.1.

#include "eth_phy.h"

#include <kickos/sys/errno.h>

namespace kickos::eth::phy
{
namespace
{
    constexpr uint32_t BMCR = 0;
    constexpr uint32_t BMSR = 1;
    constexpr uint32_t ANAR = 4;
    constexpr uint32_t ANLPAR = 5;
    constexpr uint32_t GIG_CONTROL = 9;
    constexpr uint32_t GIG_STATUS = 10;
    constexpr uint32_t EXT_STATUS = 15;

    constexpr uint16_t BMCR_LOOPBACK = 1u << 14;
    constexpr uint16_t BMCR_SPEED_100 = 1u << 13;
    constexpr uint16_t BMCR_AN_ENABLE = 1u << 12;
    constexpr uint16_t BMCR_AN_RESTART = 1u << 9;
    constexpr uint16_t BMCR_FULL_DUPLEX = 1u << 8;
    // What a PHY that negotiates ignores: both speed bits and the duplex.
    constexpr int32_t BMCR_FORCED = 1 << 13 | 1 << 8 | 1 << 6;

    constexpr int32_t BMSR_EXT_STATUS = 1 << 8; // register 15 is there
    constexpr int32_t BMSR_AN_COMPLETE = 1 << 5;
    constexpr int32_t BMSR_LINK = 1 << 2;

    // ANAR and ANLPAR.
    constexpr int32_t AN_100_FULL = 1 << 8;
    constexpr int32_t AN_100_HALF = 1 << 7;
    constexpr int32_t AN_10_FULL = 1 << 6;
    constexpr int32_t AN_10_HALF = 1 << 5;
    constexpr int32_t AN_802_3 = 1;
    // BMSR says in bits 14 to 11 which of the four the PHY has, in the same order.
    constexpr int32_t BMSR_TO_AN = 6;

    constexpr int32_t GIG_ADVERTISE_FULL = 1 << 9;
    constexpr int32_t GIG_ADVERTISE_HALF = 1 << 8;
    constexpr int32_t GIG_PARTNER_FULL = 1 << 11;
    constexpr int32_t EXT_1000T_FULL = 1 << 13;

    // The data line rests high, so a read nobody answers is all ones, which BMSR never is.
    constexpr int32_t NOBODY = 0xFFFF;

    // BMSR, or a refusal.
    int32_t status(Mdio const& mdio, uint32_t address)
    {
        int32_t const bmsr = mdio.read(mdio.ctx, address, BMSR);
        if (bmsr == NOBODY)
        {
            return -KOS_ENXIO;
        }
        return bmsr;
    }

    // Register 9 as it is to be: 1000 Mbit/s full duplex advertised or nothing, its other bits the PHY's.
    // `*held` is what it holds. Or a refusal.
    int32_t gigabit_offer(Mdio const& mdio, uint32_t address, bool gigabit, int32_t* held)
    {
        *held = mdio.read(mdio.ctx, address, GIG_CONTROL);
        if (*held < 0)
        {
            return *held;
        }
        int32_t const ability = mdio.read(mdio.ctx, address, EXT_STATUS);
        if (ability < 0)
        {
            return ability;
        }
        int32_t const control = *held & ~(GIG_ADVERTISE_FULL | GIG_ADVERTISE_HALF);
        if (gigabit and (ability & EXT_1000T_FULL) != 0)
        {
            return control | GIG_ADVERTISE_FULL;
        }
        return control;
    }

    struct Way
    {
        int32_t bit;
        uint16_t mbps;
        uint8_t full_duplex;
    };

    // The best first.
    constexpr Way WAYS[] = {
        {AN_100_FULL, 100u, 1u},
        {AN_100_HALF, 100u, 0u},
        {AN_10_FULL, 10u, 1u},
        {AN_10_HALF, 10u, 0u},
    };
}

int32_t start(Mdio const& mdio, uint32_t address, bool gigabit, bool loopback)
{
    // A link that went down reads so once, whatever it is by now.
    int32_t bmsr = status(mdio, address);
    if (bmsr >= 0)
    {
        bmsr = status(mdio, address);
    }
    if (bmsr < 0)
    {
        return bmsr;
    }
    if (loopback)
    {
        return mdio.write(mdio.ctx, address, BMCR, BMCR_LOOPBACK | BMCR_SPEED_100 | BMCR_FULL_DUPLEX);
    }
    int32_t gig_held = 0;
    int32_t gig = 0;
    if ((bmsr & BMSR_EXT_STATUS) != 0)
    {
        gig = gigabit_offer(mdio, address, gigabit, &gig_held);
        if (gig < 0)
        {
            return gig;
        }
    }
    int32_t const offer = ((bmsr >> BMSR_TO_AN) & (AN_100_FULL | AN_100_HALF | AN_10_FULL | AN_10_HALF)) | AN_802_3;
    int32_t const held = mdio.read(mdio.ctx, address, ANAR);
    if (held < 0)
    {
        return held;
    }
    int32_t const bmcr = mdio.read(mdio.ctx, address, BMCR);
    if (bmcr < 0)
    {
        return bmcr;
    }
    if ((bmsr & BMSR_LINK) != 0 and (bmsr & BMSR_AN_COMPLETE) != 0 and gig == gig_held and offer == held
        and (bmcr & ~BMCR_FORCED) == BMCR_AN_ENABLE)
    {
        return 0;
    }
    // An open that dies between here and the restart leaves an offer nobody negotiated. With the negotiation off, the
    // next open does not take it for the link's.
    int32_t rc = mdio.write(mdio.ctx, address, BMCR, BMCR_SPEED_100);
    if (rc == 0 and gig != gig_held)
    {
        rc = mdio.write(mdio.ctx, address, GIG_CONTROL, static_cast<uint16_t>(gig));
    }
    if (rc == 0)
    {
        rc = mdio.write(mdio.ctx, address, ANAR, static_cast<uint16_t>(offer));
    }
    if (rc != 0)
    {
        return rc;
    }
    // Every other bit 0: no loopback, no power down and no isolation is left from a last user.
    return mdio.write(mdio.ctx, address, BMCR, BMCR_AN_ENABLE | BMCR_AN_RESTART);
}

int32_t link(Mdio const& mdio, uint32_t address, bool gigabit, struct kos_eth_link_state* out)
{
    // A link that went down reads so once, whatever it is by now.
    int32_t bmsr = status(mdio, address);
    if (bmsr >= 0)
    {
        bmsr = status(mdio, address);
    }
    if (bmsr < 0)
    {
        return bmsr;
    }
    *out = {};
    if ((bmsr & BMSR_LINK) == 0 or (bmsr & BMSR_AN_COMPLETE) == 0)
    {
        return 0;
    }
    if (gigabit and (bmsr & BMSR_EXT_STATUS) != 0)
    {
        int32_t const control = mdio.read(mdio.ctx, address, GIG_CONTROL);
        if (control < 0)
        {
            return control;
        }
        int32_t const partner = mdio.read(mdio.ctx, address, GIG_STATUS);
        if (partner < 0)
        {
            return partner;
        }
        if ((control & GIG_ADVERTISE_FULL) != 0 and (partner & GIG_PARTNER_FULL) != 0)
        {
            *out = {1u, 1u, 1000u};
            return 0;
        }
    }
    int32_t const mine = mdio.read(mdio.ctx, address, ANAR);
    if (mine < 0)
    {
        return mine;
    }
    int32_t const partner = mdio.read(mdio.ctx, address, ANLPAR);
    if (partner < 0)
    {
        return partner;
    }
    for (Way const& way : WAYS)
    {
        if ((mine & partner & way.bit) != 0)
        {
            *out = {1u, way.full_duplex, way.mbps};
            return 0;
        }
    }
    return 0;
}

}
