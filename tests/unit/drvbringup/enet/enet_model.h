// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// An ENET with its PHY, over the memory the driver gave it: what the engine (system/driver/enet/eth_enet.cc)
// may rest on, from IMX8MPRM Rev. 3, 11.6 and K64P144M120SF5RM Rev. 5, 45. Offsets and bits are written out.
//
// The controller moves frames when a case says so (receive, transmit), and at the moment a case plants: every
// access of the driver to a register, and every barrier, is a step (g_step).

#ifndef KICKOS_TESTS_UNIT_DRVBRINGUP_ENET_ENET_MODEL_H
#define KICKOS_TESTS_UNIT_DRVBRINGUP_ENET_ENET_MODEL_H

#include "../eth_phy_model.h"

#include <kickos/driver/eth.h>

#include <regs/enet.h>

#include <gtest/gtest.h>

#include <deque>
#include <functional>
#include <map>
#include <vector>

#include <stdint.h>
#include <string.h>

namespace kickos::test::enet
{
    constexpr uint32_t TXF = 1u << 27;
    constexpr uint32_t RXF = 1u << 25;
    constexpr uint32_t MII = 1u << 23;
    constexpr uint32_t EBERR = 1u << 22;

    // The status half of a received descriptor, as the block writes it.
    constexpr uint16_t BD_E = 1u << 15; // and R of a transmit one
    constexpr uint16_t BD_W = 1u << 13;
    constexpr uint16_t BD_L = 1u << 11;
    constexpr uint16_t BD_TC = 1u << 10;
    constexpr uint16_t BD_LG = 1u << 5;
    constexpr uint16_t BD_NO = 1u << 4;
    constexpr uint16_t BD_CR = 1u << 2;
    constexpr uint16_t BD_OV = 1u << 1;
    constexpr uint16_t BD_TR = 1u << 0;
    // And of its control half.
    constexpr uint16_t BDX_ME = 1u << 15;
    constexpr uint16_t BDX_PE = 1u << 10;
    constexpr uint16_t BDX_CE = 1u << 9;
    constexpr uint16_t BDX_RX_INT = 1u << 7;
    constexpr uint16_t BDX_TX_INT = 1u << 14;
    constexpr uint16_t BDX_TXE = 1u << 15; // of the half below it

    struct Bd
    {
        uint16_t len;
        uint16_t status;
        uint32_t buffer;
        uint16_t errors;
        uint16_t control;
        uint16_t checksum;
        uint16_t header;
        uint16_t rsv0;
        uint16_t update;
        uint32_t stamp;
        uint32_t rsv1[2];
    };
    static_assert(sizeof(Bd) == 32);

    struct Enet
    {
        static constexpr uint32_t DEVICE = 0x58000000u; // where the controller finds the DMA memory
        static constexpr uint32_t WINDOW = 0x1000u;
        static constexpr bool KEEPS_ADDRESS = true;
        static constexpr bool TURNS_OFF = true;
        static constexpr bool COUNTS_IN_SLOTS = not kickos::enet::COALESCES;
        static constexpr uint16_t TX_FAILS = BDX_TXE | 1u << 12;

        struct Damage
        {
            char const* what;
            uint16_t status;
            uint16_t control;
        };

        static std::vector<Damage> damages()
        {
            return {
                {"a bad FCS", BD_CR, 0u},   {"too long", BD_LG, 0u},     {"not whole octets", BD_NO, 0u},
                {"an overrun", BD_OV, 0u},  {"cut", BD_TR, 0u},          {"a MAC error", 0u, BDX_ME},
                {"a PHY error", 0u, BDX_PE}, {"a collision", 0u, BDX_CE}, {"both at once", BD_OV, BDX_ME},
            };
        }

        std::vector<uint64_t> storage;
        uint32_t memory_bytes = 0u;
        std::map<uint32_t, uint32_t> reg;
        Phy phy;

        bool on = false;      // its clock runs
        bool deaf = false;    // no store takes
        bool mdio_dead = false;
        uint32_t mdio_left = ~0u; // the accesses it answers before it dies
        uint32_t reset_takes = 0u; // the reads of ECR until a reset is over
        uint32_t reset_left = 0u;
        uint32_t rx_at = 0u; // the slot each pointer is at
        uint32_t tx_at = 0u;
        bool rx_active = false;
        bool tx_active = false;
        uint16_t rx_control = 0u; // of the descriptor the receiver waits at, read as it came to it
        std::vector<Frame> wire;
        uint32_t starts = 0u;
        uint32_t dma_while_off = 0u;

        void memory(uint32_t bytes)
        {
            memory_bytes = bytes;
            storage.assign(bytes / 8u, 0xA5A5A5A5A5A5A5A5u);
        }

        uint8_t* base() { return reinterpret_cast<uint8_t*>(storage.data()); }

        uint8_t* at(uint32_t device, uint32_t len)
        {
            if (device < DEVICE or device - DEVICE + len > memory_bytes)
            {
                ADD_FAILURE() << "the controller is sent to 0x" << std::hex << device;
                static uint8_t nowhere[4096];
                return nowhere;
            }
            return base() + (device - DEVICE);
        }

        bool enabled() { return (reg[0x24] & 2u) != 0u; }
        bool line() { return (reg[0x04] & reg[0x08]) != 0u; }

        Bd* rx_bd(uint32_t i) { return reinterpret_cast<Bd*>(at(reg[0x180] + i * 32u, 32u)); }
        Bd* tx_bd(uint32_t i) { return reinterpret_cast<Bd*>(at(reg[0x184] + i * 32u, 32u)); }

        // Whether a frame that comes now finds a buffer. One that does not waits in the FIFO.
        bool rx_ready() { return enabled() and rx_active and (rx_bd(rx_at)->status & BD_E) != 0u; }

        // A frame comes in, `status` and `control` being its error bits. False with no buffer for it.
        bool receive(Frame const& frame, uint16_t status = 0u, uint16_t control = 0u)
        {
            if (not rx_ready())
            {
                rx_active = false; // RDAR clears itself with no empty descriptor left
                return false;
            }
            Bd* const bd = rx_bd(rx_at);
            EXPECT_EQ(bd->buffer % kickos::enet::DMA_ALIGN, 0u);
            Frame whole = frame;
            whole.insert(whole.end(), {0xDE, 0xAD, 0xBE, 0xEF});
            uint32_t const room = reg[0x188];
            EXPECT_LE(whole.size(), room) << "the case sends what FTRL would cut";
            memcpy(at(bd->buffer, room), whole.data(), whole.size());
            bd->len = static_cast<uint16_t>(whole.size());
            EXPECT_EQ(bd->control, rx_control) << "a descriptor changed after the controller read it";
            bool const tells = (rx_control & BDX_RX_INT) != 0u;
            bd->control = static_cast<uint16_t>(rx_control | control);
            uint16_t const wrap = bd->status & BD_W;
            bd->update = 0x8000u;
            bd->status = static_cast<uint16_t>(wrap | BD_L | status);
            rx_at = next(rx_at, wrap);
            rx_look();
            if (tells)
            {
                reg[0x04] |= RXF;
            }
            return true;
        }

        bool receive_damaged(Frame const& frame, Damage const& d) { return receive(frame, d.status, d.control); }

        // The buffer of receive slot `i` where the controller owns it, or 0.
        uint32_t rx_armed(uint32_t i)
        {
            if ((rx_bd(i)->status & BD_E) == 0u)
            {
                return 0u;
            }
            return rx_bd(i)->buffer;
        }

        uint32_t tx_buffer(uint32_t i) { return tx_bd(i)->buffer; }

        void turn_off() { on = false; }

        void bus_error()
        {
            reg[0x04] |= EBERR;
            reg[0x24] &= ~2u;
        }

        // The station address, as a last user or a boot loader left it.
        void address_put(uint8_t const (&mac)[KOS_ETH_ADDR_LEN])
        {
            reg[0xE4] = static_cast<uint32_t>(mac[0]) << 24 | static_cast<uint32_t>(mac[1]) << 16
                        | static_cast<uint32_t>(mac[2]) << 8 | mac[3];
            reg[0xE8] = static_cast<uint32_t>(mac[4]) << 24 | static_cast<uint32_t>(mac[5]) << 16 | 0x8808u;
        }

        bool address_held(uint8_t const (&mac)[KOS_ETH_ADDR_LEN])
        {
            std::map<uint32_t, uint32_t> const held = reg;
            address_put(mac);
            bool const same = held.at(0xE4) == reg[0xE4] and held.at(0xE8) >> 16 == reg[0xE8] >> 16;
            reg = held;
            return same;
        }

        // The access under way comes to its end, with `data`.
        void mdio_ends(uint16_t data)
        {
            reg[0x40] = data;
            reg[0x04] |= MII;
        }

        // The receiver reads the descriptor it is at. RDAR clears itself at one that is not empty.
        void rx_look()
        {
            Bd const* const bd = rx_bd(rx_at);
            rx_active = (bd->status & BD_E) != 0u;
            rx_control = bd->control;
        }

        // Sends up to `frames` of those armed, each failing with `errors`. How many went.
        uint32_t transmit(uint32_t frames = ~0u, uint16_t errors = 0u)
        {
            uint32_t sent = 0u;
            while (sent < frames and enabled() and tx_active)
            {
                Bd* const bd = tx_bd(tx_at);
                if ((bd->status & BD_E) == 0u)
                {
                    tx_active = false;
                    break;
                }
                EXPECT_EQ(bd->status & (BD_L | BD_TC), BD_L | BD_TC) << "one buffer a frame, with its FCS";
                uint8_t const* const from = at(bd->buffer, bd->len);
                wire.emplace_back(from, from + bd->len);
                bd->errors = errors;
                bool const tells = (bd->control & BDX_TX_INT) != 0u;
                uint16_t const wrap = bd->status & BD_W;
                bd->update = 0x8000u;
                bd->status = static_cast<uint16_t>(bd->status & ~BD_E);
                tx_at = next(tx_at, wrap);
                if (tells)
                {
                    reg[0x04] |= TXF;
                }
                sent++;
            }
            return sent;
        }

        static uint32_t next(uint32_t i, uint16_t wrap)
        {
            if (wrap != 0u)
            {
                return 0u;
            }
            return i + 1u;
        }

        void stop()
        {
            rx_at = 0u;
            tx_at = 0u;
            rx_active = false;
            tx_active = false;
        }

        // The end of a reset: what was stored since its start is gone too.
        void wipe()
        {
            uint32_t const groups[] = {reg[0x120], reg[0x124]};
            reg.clear();
            reg[0x120] = groups[0]; // the hash tables outlive it
            reg[0x124] = groups[1];
            stop();
        }

        uint32_t read(uint32_t offset)
        {
            EXPECT_TRUE(on) << "a read of 0x" << std::hex << offset << " with the block off";
            if (deaf)
            {
                return 0u;
            }
            if (offset == 0x24 and reset_left != 0u)
            {
                reset_left--;
                if (reset_left == 0u)
                {
                    wipe();
                }
                else
                {
                    return 1u;
                }
            }
            return reg[offset];
        }

        void write(uint32_t offset, uint32_t value)
        {
            EXPECT_TRUE(on) << "a write of 0x" << std::hex << offset << " with the block off";
            if (deaf)
            {
                return;
            }
            if (not kickos::enet::COALESCES)
            {
                EXPECT_NE(offset, 0xF0u) << "it has no TXIC";
                EXPECT_NE(offset, 0x100u) << "nor RXIC";
            }
            switch (offset)
            {
                case 0x04:
                {
                    reg[offset] &= ~value;
                    return;
                }
                case 0x10:
                {
                    if (enabled() and not rx_active)
                    {
                        rx_look();
                    }
                    return;
                }
                case 0x14:
                {
                    tx_active = enabled();
                    return;
                }
                case 0x24:
                {
                    if ((value & 1u) != 0u)
                    {
                        reset_left = reset_takes;
                        if (reset_left == 0u)
                        {
                            wipe();
                        }
                        return;
                    }
                    if ((value & 2u) != 0u and not enabled())
                    {
                        EXPECT_EQ(reg[0x04] & reg[0x08], 0u) << "an event of the run before stands";
                        starts++;
                    }
                    if ((value & 2u) == 0u)
                    {
                        if (rx_active)
                        {
                            // The descriptor of a frame it cuts has arbitrary values.
                            rx_bd(rx_at)->status = static_cast<uint16_t>(BD_L | (rx_bd(rx_at)->status & BD_W));
                            rx_bd(rx_at)->len = 77u;
                        }
                        if (enabled())
                        {
                            // Seen on a K64F, and in no manual: RDSR, TDSR and MRBR are lost.
                            reg[0x180] = 0u;
                            reg[0x184] = 0u;
                            reg[0x188] = 0u;
                        }
                        stop();
                    }
                    reg[offset] = value;
                    return;
                }
                case 0x40:
                {
                    mdio(value);
                    return;
                }
                case 0x84:
                case 0xC4:
                {
                    EXPECT_FALSE(enabled()) << "RCR and TCR change with the MAC stopped";
                    reg[offset] = value;
                    return;
                }
                default:
                {
                    reg[offset] = value;
                    return;
                }
            }
        }

        void mdio(uint32_t frame)
        {
            EXPECT_EQ(frame >> 30, 1u) << "clause 22";
            EXPECT_EQ((frame >> 16) & 3u, 2u) << "the turn-around";
            EXPECT_NE(reg[0x44] & 0x7Eu, 0u) << "MDC is off";
            if (mdio_dead or mdio_left == 0u)
            {
                return;
            }
            mdio_left--;
            bool const answers = phy.answers((frame >> 23) & 31u);
            uint32_t const r = (frame >> 18) & 31u;
            if (((frame >> 28) & 3u) == 2u)
            {
                uint32_t data = 0xFFFFu;
                if (answers)
                {
                    data = phy.reg[r];
                }
                reg[0x40] = (frame & 0xFFFF0000u) | data;
            }
            else if (answers)
            {
                phy.write(r, static_cast<uint16_t>(frame));
            }
            reg[0x04] |= MII;
        }
    };
}

#endif
