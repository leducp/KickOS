// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What the models of the Ethernet controllers share: a frame, and the PHY at the far end of their MDIO.

#ifndef KICKOS_TESTS_UNIT_DRVBRINGUP_ETH_PHY_MODEL_H
#define KICKOS_TESTS_UNIT_DRVBRINGUP_ETH_PHY_MODEL_H

#include <stdint.h>

#include <functional>
#include <utility>
#include <vector>

namespace kickos::test
{
    using Frame = std::vector<uint8_t>;

    // The clause 22 registers of a PHY.
    struct Phy
    {
        uint32_t address = 5u;
        bool present = true;
        bool mute = false; // gives its clock and does not answer yet
        uint16_t reg[32] = {};
        std::vector<std::pair<uint32_t, uint16_t>> writes;
        bool has_own = false;          // has registers past the 16 standard ones
        std::function<bool()> settled; // whether it is far enough out of its reset, where a case asks

        bool answers(uint32_t to) const { return present and to == address and (not settled or settled()); }

        Phy()
        {
            reg[1] = 0x7949; // 10 and 100 both ways, register 15, negotiates
            reg[2] = 0x2000;
            reg[3] = 0xA140;
            reg[9] = 0x0700; // a preference of its own, and both 1000 abilities
            reg[15] = 0x3000;
        }

        // The other end offers `partner` (ANLPAR) and `gig` (register 10), and the negotiation is over.
        void link_up(uint16_t partner, uint16_t gig = 0u)
        {
            reg[5] = partner;
            reg[10] = gig;
            reg[1] |= (1u << 5) | (1u << 2);
        }

        // What a write of `value` to register `r` does.
        void write(uint32_t r, uint16_t value)
        {
            writes.emplace_back(r, value);
            reg[r] = value;
            if (r == 0u and (value & 1u << 9) != 0u)
            {
                reg[0] = static_cast<uint16_t>(reg[0] & ~(1u << 9)); // clears itself
                link_down();
            }
        }

        void link_down() { reg[1] = static_cast<uint16_t>(reg[1] & ~((1u << 5) | (1u << 2))); }
    };
}

#endif
