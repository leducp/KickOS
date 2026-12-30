// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What a TI DP83825I needs beside clause 22, where the controller gives it the clock of the RMII (SNLS638A, Rev. A).

#ifndef KICKOS_SYSTEM_DRIVER_FRONT_ETH_PHY_DP83825_H
#define KICKOS_SYSTEM_DRIVER_FRONT_ETH_PHY_DP83825_H

#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include "eth_phy.h"

#include <stdint.h>

namespace kickos::eth::phy::dp83825
{
    constexpr uint32_t BISCR = 22;
    constexpr int32_t BISCR_LOOPS = 0x1F;
    constexpr int32_t BISCR_DIGITAL = 0x04; // which its loopback bit of BMCR needs too, at 100 Mbit/s (Table 13)
    constexpr uint32_t RCSR = 23;
    constexpr int32_t RCSR_CLOCK_50M = 1 << 7; // what it takes at its clock pin: 25 MHz with no strap (Table 36)

    // From its reset pin going high to its first MDIO access (6.6, T2).
    constexpr int64_t SETTLE_US = 2000;

    // Has the digital side of the PHY loop, or nothing of it.
    inline int32_t loops_set(Mdio const& mdio, uint32_t address, int32_t loops)
    {
        int32_t const test = mdio.read(mdio.ctx, address, BISCR);
        if (test < 0 or (test & BISCR_LOOPS) == loops)
        {
            return test;
        }
        return mdio.write(mdio.ctx, address, BISCR, static_cast<uint16_t>((test & ~BISCR_LOOPS) | loops));
    }

    // phy::start for this PHY. One that is as it should be is only read, so its link stays up.
    inline int32_t start(Mdio const& mdio, uint32_t address, bool loopback)
    {
        kos_sleep_for(kos_us(SETTLE_US));
        int32_t const clock = mdio.read(mdio.ctx, address, RCSR);
        if (clock < 0)
        {
            return clock;
        }
        if (clock == 0xFFFF)
        {
            return -KOS_ENXIO; // nobody drives the data line
        }
        int32_t rc = 0;
        if ((clock & RCSR_CLOCK_50M) == 0)
        {
            rc = mdio.write(mdio.ctx, address, RCSR, static_cast<uint16_t>(clock | RCSR_CLOCK_50M));
        }
        if (rc == 0 and not loopback)
        {
            rc = loops_set(mdio, address, 0);
        }
        if (rc >= 0)
        {
            rc = phy::start(mdio, address, false, loopback);
        }
        // It takes a loop of its own only once it no longer negotiates (7.3.14.1).
        if (rc == 0 and loopback)
        {
            rc = loops_set(mdio, address, BISCR_DIGITAL);
        }
        if (rc < 0)
        {
            return rc;
        }
        return 0;
    }
}

#endif
