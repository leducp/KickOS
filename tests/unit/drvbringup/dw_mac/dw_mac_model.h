// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A DesignWare MAC with its PHY, over the memory the driver gave it: what the engine
// (system/driver/dw_mac/eth_dw_mac.cc) may rest on, from the XMC4700/XMC4800 Reference Manual V1.3, chapter 15, and
// from the board where that is silent. Offsets and bits are written out.
//
// The controller moves frames when a case says so (receive, transmit), and at the moment a case plants. The watchdog
// runs when a case says time passes.

#ifndef KICKOS_TESTS_UNIT_DRVBRINGUP_DW_MAC_DW_MAC_MODEL_H
#define KICKOS_TESTS_UNIT_DRVBRINGUP_DW_MAC_DW_MAC_MODEL_H

#include "../eth_phy_model.h"

#include <kickos/driver/eth.h>

#include <gtest/gtest.h>

#include <deque>
#include <map>
#include <vector>

#include <stdint.h>
#include <string.h>

namespace kickos::test::dw_mac
{
    constexpr uint32_t TI = 1u << 0;
    constexpr uint32_t TU = 1u << 2;
    constexpr uint32_t RI = 1u << 6;
    constexpr uint32_t RU = 1u << 7;
    constexpr uint32_t FBI = 1u << 13;
    constexpr uint32_t AIS = 1u << 15;
    constexpr uint32_t NIS = 1u << 16;
    constexpr uint32_t EMI = 1u << 27;
    constexpr uint32_t NORMAL = TI | TU | RI | 1u << 14;
    constexpr uint32_t ABNORMAL = 0x27BAu; // the others of bits 13:0

    constexpr uint32_t OWN = 1u << 31;
    constexpr uint32_t ES = 1u << 15;
    constexpr uint32_t RX_FS = 1u << 9;
    constexpr uint32_t RX_LS = 1u << 8;
    constexpr uint32_t RX_DIC = 1u << 31;

    struct Bd
    {
        uint32_t status;
        uint32_t control;
        uint32_t buffer;
        uint32_t next;
    };
    static_assert(sizeof(Bd) == 16);

    // The two descriptors of the block: the enhanced one (Tables 15-19 to 15-28) and the default one (Tables 15-4 to
    // 15-12).
    struct Enhanced
    {
        static constexpr uint32_t RX_RER = 1u << 15;
        static constexpr uint32_t TX_IC = 1u << 30;
        static constexpr uint32_t TX_LS = 1u << 29;
        static constexpr uint32_t TX_FS = 1u << 28;
        static constexpr uint32_t TX_TER = 1u << 21;
        static constexpr uint32_t TX_LENGTH = 0x1FFFu;

        static uint32_t tx_word(Bd const& bd)
        {
            return bd.status;
        }
    };

    struct Default
    {
        static constexpr uint32_t RX_RER = 1u << 25;
        static constexpr uint32_t TX_IC = 1u << 31;
        static constexpr uint32_t TX_LS = 1u << 30;
        static constexpr uint32_t TX_FS = 1u << 29;
        static constexpr uint32_t TX_TER = 1u << 25;
        static constexpr uint32_t TX_LENGTH = 0x7FFu;

        static uint32_t tx_word(Bd const& bd)
        {
            return bd.control;
        }
    };

    // Limits asked for, what they become, and the steps of the timer that is.
    struct Rounded
    {
        uint32_t frames;
        uint32_t usecs;
        uint32_t is_frames;
        uint32_t is_usecs;
        uint32_t steps;
    };

    // What the parts were measured to do.
    struct xmc4800
    {
        using Layout = Enhanced;
        static constexpr uint32_t CLOCK_HZ = 144000000u;
        static constexpr uint32_t CLOCK_MIN_HZ = 100000000u;
        static constexpr uint32_t WATCHDOG_CLOCKS = 512u;
        static constexpr bool RESET_BY_KERNEL = true; // by kos_periph_disable, else it runs on
        static constexpr bool PHY_ALWAYS_CLOCKS = false; // powered down too
        static constexpr bool PHY_INSIDE = false;
        static constexpr uint32_t BUS_MODE = 1u << 16 | 32u << 8;

        // Steps of 3.56 us.
        static std::vector<Rounded> rounded()
        {
            return {{0u, 0u, 0u, 0u, 0u},        {1u, 0u, 0u, 0u, 0u},       {1u, 500u, 0u, 0u, 0u},
                    {8u, 3u, 0u, 0u, 0u},        {8u, 4u, 8u, 4u, 1u},       {0u, 100u, 0u, 100u, 28u},
                    {5u, 100u, 5u, 100u, 28u},   {5u, 0u, 5u, 0u, 0u},       {99u, 906u, 8u, 904u, 254u},
                    {0u, 907u, 0u, 907u, 255u},  {0u, 4000000000u, 0u, 907u, 255u}};
        }
    };

    struct cv1800b
    {
        using Layout = Default;
        static constexpr uint32_t CLOCK_HZ = 300000000u;
        static constexpr uint32_t CLOCK_MIN_HZ = 1u;
        static constexpr uint32_t WATCHDOG_CLOCKS = 256u;
        static constexpr bool RESET_BY_KERNEL = false;
        static constexpr bool PHY_ALWAYS_CLOCKS = true;
        static constexpr bool PHY_INSIDE = true;
        static constexpr uint32_t BUS_MODE = 32u << 8;

        // Steps of 0.853 us.
        static std::vector<Rounded> rounded()
        {
            return {{0u, 0u, 0u, 0u, 0u},        {1u, 0u, 0u, 0u, 0u},       {1u, 500u, 0u, 0u, 0u},
                    {8u, 1u, 8u, 1u, 1u},        {8u, 3u, 8u, 3u, 3u},       {0u, 100u, 0u, 100u, 117u},
                    {5u, 100u, 5u, 100u, 117u},  {5u, 0u, 5u, 0u, 0u},       {99u, 217u, 8u, 217u, 254u},
                    {0u, 218u, 0u, 218u, 255u},  {0u, 4000000000u, 0u, 218u, 255u}};
        }
    };

    using Chip = KICKOS_TEST_DW_MAC_CHIP;
    using Layout = Chip::Layout;

    struct DwMac
    {
        static constexpr uint32_t DEVICE = 0x58000000u; // where the controller finds the DMA memory
        static constexpr uint32_t WINDOW = 0x4000u;
        static constexpr bool COUNTS_IN_SLOTS = true;
        static constexpr bool KEEPS_ADDRESS = not Chip::RESET_BY_KERNEL; // past a kos_periph_disable
        static constexpr bool TURNS_OFF = Chip::RESET_BY_KERNEL;
        static constexpr uint32_t TX_FAILS = ES | 1u << 1;

        struct Damage
        {
            char const* what;
            uint32_t status;
        };

        static std::vector<Damage> damages()
        {
            return {
                {"a bad FCS", ES | 1u << 1},      {"a PHY error", ES | 1u << 3}, {"over 2048 bytes", ES | 1u << 4},
                {"a late collision", ES | 1u << 6}, {"too long", ES | 1u << 7},  {"an overrun", ES | 1u << 11},
                {"cut", ES | 1u << 14},
            };
        }

        std::vector<uint64_t> storage;
        uint32_t memory_bytes = 0u;
        std::map<uint32_t, uint32_t> reg = registers();
        Phy phy;
        uint16_t phy_page = 0u;
        uint16_t phy_power = 0x0C7Fu; // register 16 of page 5, as a loader that starts the PHY leaves it
        uint32_t phy_misses = 0u;     // the accesses it loses, just out of its reset

        bool on = false;
        bool deaf = false;
        bool mdio_dead = false;
        uint32_t mdio_left = ~0u;  // the accesses it answers before it dies
        uint32_t reset_takes = 0u; // the reads of BUS_MODE until a reset is over
        uint32_t reset_left = 0u;
        bool resetting = false;
        uint32_t wire_takes = 0u; // the reads of STATUS until a stopped transmission is over
        uint32_t wire_left = 0u;
        uint32_t reception_takes = 0u; // and a stopped reception
        uint32_t reception_left = 0u;
        bool mii_busy = false; // a frame moves through the MII and does not end
        bool faulted = false; // a bus error stopped the DMA

        uint32_t rx_at = 0u; // the slot each engine is at
        uint32_t tx_at = 0u;
        Bd rx_read = {};           // the descriptor at rx_at, as the engine read it
        bool tx_suspended = true;  // until a poll demand
        bool tx_dry = false;       // it told of the end of the armed ones
        std::deque<Frame> fifo;    // came with the receive DMA stopped, or with no buffer
        std::vector<Frame> wire;
        uint32_t watchdog_clocks = 0u; // left until it raises RI, 0 for not running
        uint32_t starts = 0u;

        static std::map<uint32_t, uint32_t> registers()
        {
            return {{0x0000u, 0x8000u}, {0x0040u, 0x8000FFFFu}, {0x0044u, 0xFFFFFFFFu}, {0x1000u, 0x00020100u}};
        }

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

        bool rx_runs() { return (reg[0x1018] & 2u) != 0u and not faulted; }
        bool tx_runs() { return (reg[0x1018] & 1u << 13) != 0u and not faulted; }
        bool rx_hears() { return (reg[0x0000] & 1u << 2) != 0u; }
        bool tx_sends() { return (reg[0x0000] & 1u << 3) != 0u; }
        bool enabled() { return rx_runs() and tx_runs() and rx_hears() and tx_sends(); }

        // The summaries are sticky, and come back while an event they sum up stands.
        void summarise()
        {
            if ((reg[0x1014] & reg[0x101C] & NORMAL) != 0u)
            {
                reg[0x1014] |= NIS;
            }
            if ((reg[0x1014] & reg[0x101C] & ABNORMAL) != 0u)
            {
                reg[0x1014] |= AIS;
            }
        }

        void raise(uint32_t events)
        {
            reg[0x1014] |= events;
            summarise();
        }

        bool line() { return (reg[0x1014] & reg[0x101C] & (NIS | AIS)) != 0u or (reg[0x1014] & EMI) != 0u; }

        Bd* rx_bd(uint32_t i) { return reinterpret_cast<Bd*>(at(reg[0x100C] + i * 16u, 16u)); }
        Bd* tx_bd(uint32_t i) { return reinterpret_cast<Bd*>(at(reg[0x1010] + i * 16u, 16u)); }

        uint32_t rx_armed(uint32_t i)
        {
            if ((rx_bd(i)->status & OWN) == 0u)
            {
                return 0u;
            }
            return rx_bd(i)->buffer;
        }

        uint32_t tx_buffer(uint32_t i) { return tx_bd(i)->buffer; }

        // Whether a frame that comes now finds a buffer. A frame has the receiver read its descriptor again where that
        // was not its own (15.2.3.3).
        bool rx_ready()
        {
            if (not rx_runs() or not rx_hears())
            {
                return false;
            }
            if ((rx_read.status & OWN) == 0u)
            {
                rx_read = *rx_bd(rx_at);
            }
            return (rx_read.status & OWN) != 0u;
        }

        // A frame comes in, `errors` being the bits of its status. False with no buffer for it, which loses it.
        bool receive(Frame const& frame, uint32_t errors = 0u)
        {
            if (rx_hears() and not faulted and not rx_runs())
            {
                return fifo_takes(frame);
            }
            if (not rx_ready())
            {
                return false;
            }
            Frame whole = frame;
            whole.insert(whole.end(), {0xDE, 0xAD, 0xBE, 0xEF});
            uint32_t const total = static_cast<uint32_t>(whole.size());
            uint32_t from = 0u;
            uint32_t first = RX_FS;
            while (true)
            {
                Bd const read = rx_read;
                EXPECT_EQ(rx_bd(rx_at)->control, read.control) << "a descriptor changed after the controller read it";
                EXPECT_EQ(rx_bd(rx_at)->buffer, read.buffer);
                uint32_t const room = read.control & 0x1FFFu;
                EXPECT_EQ(room % 4u, 0u);
                uint32_t const part = std::min(room, total - from);
                memcpy(at(read.buffer, part), whole.data() + from, part);
                from += part;
                Bd* const bd = rx_bd(rx_at);
                rx_at = next(rx_at, (read.control & Layout::RX_RER) != 0u);
                // Read ahead of the end of the last one (Table 15-4, p.15-42), so a ring of one reads itself.
                rx_read = *rx_bd(rx_at);
                if (from < total and (rx_read.status & OWN) != 0u)
                {
                    bd->status = from << 16 | first;
                    first = 0u;
                    continue;
                }
                uint32_t cut = 0u;
                if (from < total)
                {
                    cut = ES | 1u << 14;
                }
                bd->status = total << 16 | first | RX_LS | errors | cut;
                if ((read.control & RX_DIC) == 0u)
                {
                    watchdog_clocks = 0u;
                    raise(RI);
                }
                else if (watchdog_clocks == 0u)
                {
                    watchdog_clocks = reg[0x1024] * Chip::WATCHDOG_CLOCKS;
                }
                break;
            }
            if ((rx_read.status & OWN) == 0u)
            {
                raise(RU);
            }
            return true;
        }

        // The receive FIFO holds 2048 bytes (15.1.3, p.15-3), each frame whole, with its FCS and a word of status. One
        // it has no room for is lost.
        bool fifo_takes(Frame const& frame)
        {
            size_t held = 0u;
            for (Frame const& waiting : fifo)
            {
                held += (waiting.size() + 7u) / 4u * 4u + 4u;
            }
            if (held + (frame.size() + 7u) / 4u * 4u + 4u > 2048u)
            {
                return false;
            }
            fifo.push_back(frame);
            return true;
        }

        // As receive, but a frame with no buffer waits in the FIFO, which OPERATION_MODE.DFF has it do.
        void arrive(Frame const& frame)
        {
            if (not receive(frame))
            {
                (void)fifo_takes(frame);
            }
        }

        // The frames that waited go to memory, as far as there are buffers.
        void fifo_empties()
        {
            std::deque<Frame> const waiting = std::move(fifo);
            fifo.clear();
            for (Frame const& frame : waiting)
            {
                arrive(frame);
            }
        }

        bool receive_damaged(Frame const& frame, Damage const& d) { return receive(frame, d.status); }

        void clocks_pass(uint32_t clocks)
        {
            if (watchdog_clocks == 0u)
            {
                return;
            }
            if (clocks >= watchdog_clocks)
            {
                watchdog_clocks = 0u;
                raise(RI);
                return;
            }
            watchdog_clocks -= clocks;
        }

        // Sends up to `frames` of those armed, each failing with `errors`. How many went.
        uint32_t transmit(uint32_t frames = ~0u, uint32_t errors = 0u)
        {
            uint32_t sent = 0u;
            while (sent < frames and tx_runs() and tx_sends() and not tx_suspended)
            {
                Bd* const bd = tx_bd(tx_at);
                if ((bd->status & OWN) == 0u)
                {
                    tx_suspended = true;
                    break;
                }
                uint32_t const word = Layout::tx_word(*bd);
                EXPECT_EQ(word & (Layout::TX_LS | Layout::TX_FS), Layout::TX_LS | Layout::TX_FS) << "one buffer a frame";
                uint32_t const len = bd->control & Layout::TX_LENGTH;
                uint8_t const* const from = at(bd->buffer, len);
                wire.emplace_back(from, from + len);
                uint32_t const status = bd->status;
                bd->status = (status & ~OWN) | errors;
                tx_at = next(tx_at, (word & Layout::TX_TER) != 0u);
                if ((word & Layout::TX_IC) != 0u)
                {
                    raise(TI);
                }
                sent++;
                // With OSF two frames are in the FIFO as it looks for a third (measured).
                uint32_t ahead = 0u;
                if ((reg[0x1018] & 4u) != 0u)
                {
                    ahead = 2u;
                }
                if (not tx_dry and tx_armed() <= ahead)
                {
                    tx_dry = true;
                    raise(TU);
                }
            }
            return sent;
        }

        uint32_t tx_armed()
        {
            uint32_t n = 0u;
            uint32_t i = tx_at;
            while ((tx_bd(i)->status & OWN) != 0u)
            {
                i = next(i, (Layout::tx_word(*tx_bd(i)) & Layout::TX_TER) != 0u);
                n++;
                if (i == tx_at)
                {
                    break;
                }
            }
            return n;
        }

        static uint32_t next(uint32_t i, bool last)
        {
            if (last)
            {
                return 0u;
            }
            return i + 1u;
        }

        void bus_error()
        {
            faulted = true;
            raise(FBI);
        }

        void address_put(uint8_t const (&mac)[KOS_ETH_ADDR_LEN])
        {
            reg[0x0044] = static_cast<uint32_t>(mac[3]) << 24 | static_cast<uint32_t>(mac[2]) << 16
                          | static_cast<uint32_t>(mac[1]) << 8 | mac[0];
            reg[0x0040] = 1u << 31 | static_cast<uint32_t>(mac[5]) << 8 | mac[4];
        }

        bool address_held(uint8_t const (&mac)[KOS_ETH_ADDR_LEN])
        {
            std::map<uint32_t, uint32_t> const held = reg;
            address_put(mac);
            bool const same = held.at(0x0044) == reg[0x0044] and (held.at(0x0040) & 0xFFFFu) == (reg[0x0040] & 0xFFFFu);
            reg = held;
            return same;
        }

        void mdio_ends(uint16_t data)
        {
            reg[0x0014] = data;
            reg[0x0010] &= ~1u;
        }

        // The PHY makes the clock of the RMII, and none while it is absent, or powered down on some chips, or with its
        // analog part off where it is inside the chip (measured).
        bool clocked()
        {
            return phy.present and phy_power == 0x0C7Fu
                   and (Chip::PHY_ALWAYS_CLOCKS or (phy.reg[0] & 1u << 11) == 0u);
        }

        // The PHY as its own reset leaves it, `misses` accesses ahead of the first it takes (measured).
        void phy_reset(uint32_t misses)
        {
            phy_page = 0u;
            phy_power = 0x3F00u;
            phy_misses = misses;
        }

        uint16_t& phy_register(uint32_t r)
        {
            if (r == 31u)
            {
                return phy_page;
            }
            if (phy_page == 0x0500u and r == 16u)
            {
                return phy_power;
            }
            EXPECT_EQ(phy_page, 0u) << "register " << r << " of a page that is not the standard one";
            EXPECT_LT(r, 16u) << "a register that is not a standard one";
            return phy.reg[r];
        }

        // kos_periph_disable: a reset of the block, or nothing.
        void turn_off()
        {
            if (Chip::RESET_BY_KERNEL)
            {
                wipe();
                on = false;
            }
        }

        // Whether the DMA may be on the bus. One that never stops waits for the wire, off it.
        bool dma_moves()
        {
            bool const sends = tx_runs() or (wire_left != 0u and wire_takes != ~0u);
            bool const receives = rx_runs() or (reception_left != 0u and reception_takes != ~0u);
            return not faulted and (sends or receives);
        }

        void wipe()
        {
            reg = registers();
            resetting = false;
            faulted = false;
            rx_at = 0u;
            tx_at = 0u;
            rx_read = {};
            tx_suspended = true;
            watchdog_clocks = 0u;
            wire_left = 0u;
            reception_left = 0u;
            fifo.clear();
        }

        uint32_t read(uint32_t offset)
        {
            EXPECT_TRUE(on) << "a read of 0x" << std::hex << offset << " with the block off";
            if (deaf)
            {
                return 0u;
            }
            if (offset == 0x1000 and resetting)
            {
                if (not clocked())
                {
                    return reg[offset] | 1u;
                }
                if (reset_left != 0u)
                {
                    reset_left--;
                    return reg[offset] | 1u;
                }
                wipe();
            }
            if (offset == 0x1014)
            {
                uint32_t state = 0u;
                if (rx_runs() or reception_left != 0u)
                {
                    state |= 3u << 17;
                }
                if (reception_left != 0u)
                {
                    reception_left--;
                }
                if (tx_runs() or wire_left != 0u)
                {
                    state |= 6u << 20;
                }
                if (wire_left != 0u)
                {
                    wire_left--;
                }
                return reg[offset] | state;
            }
            if (offset == 0x24 and mii_busy)
            {
                return 1u << 16;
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
            switch (offset)
            {
                case 0x0000:
                {
                    constexpr uint32_t RUNS = 1u << 3 | 1u << 2;
                    EXPECT_TRUE((reg[offset] & RUNS) == 0u or ((reg[offset] ^ value) & ~RUNS) == 0u)
                        << "the speed changes with the MAC stopped";
                    reg[offset] = value;
                    return;
                }
                case 0x0010:
                {
                    if ((reg[offset] & 1u) == 0u) // ignored while an access is under way (15.2.8.2)
                    {
                        reg[offset] = value;
                        mdio(value);
                    }
                    return;
                }
                case 0x0040:
                {
                    reg[offset] = value | 1u << 31;
                    return;
                }
                case 0x1000:
                {
                    if ((value & 1u) != 0u)
                    {
                        EXPECT_FALSE(dma_moves()) << "a reset under a transfer hangs some chips";
                        resetting = true;
                        faulted = true; // nothing moves from here on
                        reset_left = reset_takes;
                        return;
                    }
                    reg[offset] = value;
                    return;
                }
                case 0x1004:
                {
                    tx_suspended = not tx_runs();
                    tx_dry = false;
                    return;
                }
                case 0x1008:
                {
                    if (rx_runs() and (rx_read.status & OWN) == 0u)
                    {
                        rx_read = *rx_bd(rx_at);
                        fifo_empties();
                    }
                    return;
                }
                case 0x100C:
                {
                    EXPECT_FALSE(rx_runs()) << "the list moves with the DMA stopped";
                    reg[offset] = value;
                    rx_at = 0u;
                    return;
                }
                case 0x1010:
                {
                    EXPECT_FALSE(tx_runs()) << "the list moves with the DMA stopped";
                    reg[offset] = value;
                    tx_at = 0u;
                    return;
                }
                case 0x1014:
                {
                    reg[offset] &= ~(value & 0x1FFFFu);
                    summarise();
                    return;
                }
                case 0x1018:
                {
                    operate(value);
                    return;
                }
                case 0x101C:
                {
                    reg[offset] = value;
                    summarise();
                    return;
                }
                default:
                {
                    reg[offset] = value;
                    return;
                }
            }
        }

        void operate(uint32_t value)
        {
            uint32_t const was = reg[0x1018];
            if ((was & 1u << 13) != 0u and (value & 1u << 13) == 0u)
            {
                wire_left = wire_takes;
            }
            if ((was & 2u) != 0u and (value & 2u) == 0u)
            {
                reception_left = reception_takes;
            }
            EXPECT_TRUE((was & 1u << 13) == 0u or ((was ^ value) & (1u << 21 | 1u << 2)) == 0u)
                << "TSF and OSF change with the transmission stopped";
            reg[0x1018] = value;
            if ((value & 2u) != 0u and (was & 2u) == 0u)
            {
                EXPECT_NE(value & 1u << 25, 0u) << "a frame read as it comes may corrupt others";
                EXPECT_NE(value & 1u << 24, 0u) << "a frame with no buffer is dropped at once";
                starts++;
                rx_read = *rx_bd(rx_at); // where it stopped, and read anew (measured)
                fifo_empties();
            }
            if ((value & 1u << 13) != 0u and (was & 1u << 13) == 0u)
            {
                tx_suspended = false;
                tx_dry = false;
            }
        }

        void mdio(uint32_t access)
        {
            if (mdio_dead or mdio_left == 0u)
            {
                return;
            }
            mdio_left--;
            reg[0x0010] &= ~1u;
            bool answers = phy.present and not phy.mute and ((access >> 11) & 31u) == phy.address;
            uint16_t silence = 0xFFFFu;
            if (phy_misses != 0u)
            {
                phy_misses--;
                answers = false;
                silence = 0u; // measured
            }
            uint32_t const r = (access >> 6) & 31u;
            if ((access & 2u) == 0u)
            {
                reg[0x0014] = silence;
                if (answers)
                {
                    reg[0x0014] = phy_register(r);
                }
            }
            else if (answers and Chip::PHY_INSIDE and (r == 31u or phy_page != 0u))
            {
                phy_register(r) = static_cast<uint16_t>(reg[0x0014]);
            }
            else if (answers)
            {
                EXPECT_LT(r, 16u) << "a register that is not a standard one";
                phy.write(r, static_cast<uint16_t>(reg[0x0014]));
            }
        }
    };
}

#endif
