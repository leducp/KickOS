// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What the Ethernet class promises whichever its engine, over a model of the block: the seam the engine and the front
// call, a port, and the cases every engine is held to. The source that includes it says which model first, as `Mac`:
//   - memory(), base(), line(), enabled(), `on`, `deaf`, `wire`, `phy` and the MDIO's `mdio_dead` and `mdio_left`;
//   - receive() and transmit(), which move frames when a case says so, and receive_damaged();
//   - what a case may not know the layout of: rx_armed(), tx_buffer(), bus_error(), address_put(), address_held(),
//     mdio_ends(), and Mac::TX_FAILS, Mac::WINDOW and Mac::damages();
//   - turn_off(), what kos_periph_disable does to the block, Mac::TURNS_OFF, whether that leaves it off, and
//     Mac::KEEPS_ADDRESS, whether an address outlives it;
//   - KICKOS_TEST_PHY_INSIDE, 1 where the PHY is the chip's own, so that no board wires another;
//   - Mac::COUNTS_IN_SLOTS, where the slots of the receive ring count the frames of one interrupt.
// Every access of the driver to a register, and every barrier, is a step (g_step), at which a case may have the model
// move a frame.
//
// What this cannot witness: that the block does what its manual says, a data cache, and the barriers, a host
// showing the model every store at once.

#ifndef KICKOS_TESTS_UNIT_DRVBRINGUP_ETH_PORT_CASES_H
#define KICKOS_TESTS_UNIT_DRVBRINGUP_ETH_PORT_CASES_H

#include "eth_phy_model.h"
#include "window_fake.h"

#include <kickos/driver/eth.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <deque>
#include <functional>
#include <random>
#include <set>
#include <vector>

#include <stdint.h>
#include <string.h>

using kickos::test::Frame;
using kickos::test::Phy;

namespace eth_port
{
    constexpr uint32_t PLACE = 3u;
    constexpr uintptr_t REGS_AT = 0x30BE0000u;
    constexpr uint32_t CLOCK_HZ = 266666666u;
    constexpr kos_cap_t EVENTS_CAP = 40u;
    constexpr kos_cap_t BIT_CAP = 41u;
    constexpr uint32_t BIT = 4u;
    constexpr uint16_t FULL_100 = 1u << 8;
    constexpr uint16_t HALF_100 = 1u << 7;
    constexpr uint16_t FULL_10 = 1u << 6;
    constexpr uint16_t HALF_10 = 1u << 5;
    constexpr uint8_t MAC[] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};

    Mac* g_mac = nullptr;
    int64_t g_now = 0;
    uint32_t g_step = 0;    // accesses and barriers so far
    uint32_t g_plant = ~0u; // the step just ahead of which g_planted runs
    std::function<void()> g_planted;
    std::function<void()> g_off_core; // runs at the next reading of the clock, once

    char const* g_watched = nullptr; // what the caller watches, at BIT
    bool g_raised = false; // the caller's bit
    uint32_t g_raises = 0;
    int g_badge_rc = 0;
    int g_notify_rc = 0;
    int g_enable_rc = 0;
    int64_t g_enabled_at = 0;
    int g_disable_rc = 0;
    int g_dma_rc = 0;
    uint64_t g_device = Mac::DEVICE;
    uint32_t g_clock_hz = CLOCK_HZ;
    uint32_t g_dma_asked = 0;
    bool g_dma_stopped = false; // the block was stopped at the call
    std::vector<kos_pin_t> g_muxed;
    kos_pin_t g_refused_pin = 0xFFFFu;
    std::vector<kos_cap_t> g_closed;
    uint32_t g_minted = 0;

    void step()
    {
        if (g_step == g_plant)
        {
            g_plant = ~0u;
            g_planted();
        }
        g_step++;
    }

    // Whether a kos_notify_wait of the caller's bit returns now. The line is a level, handed back on entry.
    bool wakes()
    {
        bool const woken = g_raised or g_mac->line();
        g_raised = false;
        return woken;
    }

    Frame pattern(uint32_t len, uint32_t seed)
    {
        Frame f(len);
        for (uint32_t i = 0; i < len; i++)
        {
            f[i] = static_cast<uint8_t>(seed * 31u + i * 7u + (i >> 8));
        }
        return f;
    }

    struct kos_eth_config config()
    {
        struct kos_eth_config cfg = {};
        cfg.notify = EVENTS_CAP;
        cfg.notify_bit = BIT;
        cfg.rx_count = 4u;
        cfg.tx_count = 3u;
        memcpy(cfg.mac, MAC, sizeof(MAC));
        return cfg;
    }
}

using namespace eth_port;

uint32_t mmio_read(uintptr_t addr, uint32_t width)
{
    EXPECT_EQ(width, 4u);
    step();
    return g_mac->read(static_cast<uint32_t>(addr - REGS_AT));
}

void mmio_write(uintptr_t addr, uint32_t width, uint32_t value)
{
    EXPECT_EQ(width, 4u);
    step();
    g_mac->write(static_cast<uint32_t>(addr - REGS_AT), value);
}

void dma_order()
{
    step();
}

extern "C"
{
    int64_t kickos_monotonic_now(void)
    {
        if (g_off_core)
        {
            std::function<void()> const away = std::move(g_off_core);
            g_off_core = nullptr;
            away();
        }
        g_now += 100;
        return g_now;
    }

    void kos_sleep_for(kos_duration_t d) { g_now += d.ns; }

    uint32_t kos_grant_watch(char const* name)
    {
        if (g_watched == nullptr or strcmp(name, g_watched) != 0)
        {
            return 0u;
        }
        return 1u << BIT;
    }

    kos_cap_t kos_grant_notify(char const* name)
    {
        EXPECT_STREQ(name, "/init/events");
        return EVENTS_CAP;
    }

    int kos_notify_badge(kos_cap_t source, uint32_t bit, kos_cap_t* out)
    {
        EXPECT_EQ(source, EVENTS_CAP);
        EXPECT_EQ(bit, BIT);
        if (g_badge_rc == 0)
        {
            *out = BIT_CAP;
            g_minted++;
        }
        return g_badge_rc;
    }

    int kos_notify(kos_cap_t cap)
    {
        EXPECT_EQ(cap, BIT_CAP);
        if (g_notify_rc != 0)
        {
            return g_notify_rc;
        }
        g_raises++;
        if (g_raised)
        {
            return -KOS_EALREADY;
        }
        g_raised = true;
        return 0;
    }

    int kos_handle_close(kos_cap_t cap)
    {
        g_closed.push_back(cap);
        return 0;
    }

    uint32_t kos_periph_clock_hz(uint32_t window)
    {
        EXPECT_EQ(window, PLACE);
        return g_clock_hz;
    }

    int kos_periph_enable(uint32_t window)
    {
        EXPECT_EQ(window, PLACE);
        if (g_enable_rc == 0)
        {
            g_mac->on = true;
            g_enabled_at = g_now;
        }
        return g_enable_rc;
    }

    int kos_periph_disable(uint32_t window)
    {
        EXPECT_EQ(window, PLACE);
        if (g_disable_rc == 0)
        {
            g_mac->turn_off();
        }
        return g_disable_rc;
    }

    int kos_pinmux_set(kos_pin_t pin, uint32_t)
    {
        if (pin == g_refused_pin)
        {
            return -KOS_EACCES;
        }
        g_muxed.push_back(pin);
        return 0;
    }

    int kos_dma_get(uint32_t window, size_t size, struct kos_dma_block* out)
    {
        EXPECT_EQ(window, PLACE);
        g_dma_asked = static_cast<uint32_t>(size);
        g_dma_stopped = not g_mac->enabled();
        if (g_dma_rc != 0)
        {
            return g_dma_rc;
        }
        if (size > g_mac->memory_bytes)
        {
            return -KOS_EINVAL;
        }
        *out = {};
        out->at = g_mac->base();
        out->device = g_device;
        out->size = g_mac->memory_bytes;
        return 0;
    }
}

namespace eth_port
{
    class EthPort : public ::testing::Test
    {
    protected:
        Mac mac;
        struct kos_eth port = {};

        void SetUp() override
        {
            g_mac = &mac;
            mac = Mac{};
            mac.memory(32768u);
            port = {};
            g_now = 0;
            g_step = 0;
            g_plant = ~0u;
            g_off_core = nullptr;
            g_watched = nullptr;
            g_raised = false;
            g_raises = 0;
            g_badge_rc = 0;
            g_notify_rc = 0;
            g_enable_rc = 0;
            g_disable_rc = 0;
            g_dma_rc = 0;
            g_device = Mac::DEVICE;
            g_clock_hz = CLOCK_HZ;
            g_muxed.clear();
            g_refused_pin = 0xFFFFu;
            g_closed.clear();
            g_minted = 0;
            kickos::test::g_window = {PLACE, REGS_AT, Mac::WINDOW, KOS_WINDOW_DEVICE, "/raw/enet1"};
            kickos::test::g_second = {};
            kickos::test::g_added.clear();
        }

        int32_t open(struct kos_eth_config cfg = config(), char const* name = "/dev/eth0")
        {
            return kos_eth_open(&port, name, &cfg);
        }

        // An open port whose link is up at 100 Mbit/s full duplex, with nothing owed to the caller.
        void up(struct kos_eth_config cfg = config())
        {
            ASSERT_EQ(open(cfg), 0);
            mac.phy.link_up(FULL_100 | HALF_100 | FULL_10 | HALF_10);
            struct kos_eth_link_state link = {};
            ASSERT_EQ(kos_eth_link(&port, &link), 0);
            ASSERT_EQ(link.up, 1u);
            ASSERT_EQ(rx(), Frame{});
            (void)wakes();
            ASSERT_FALSE(wakes());
        }

        // The next received frame, copied, or an empty one for -KOS_EAGAIN.
        Frame rx()
        {
            Frame buf(2000u);
            int32_t const n = kos_eth_receive(&port, buf.data(), static_cast<uint32_t>(buf.size()));
            if (n == -KOS_EAGAIN)
            {
                return {};
            }
            EXPECT_GT(n, 0);
            buf.resize(static_cast<size_t>(n));
            return buf;
        }

        int32_t send(Frame const& f) { return kos_eth_send(&port, f.data(), static_cast<uint32_t>(f.size())); }

        // Every buffer is in one slot of its ring or lent to the caller, and in no two places.
        void expect_no_buffer_twice(uint32_t rx_lent, uint32_t tx_lent, std::vector<void*> const& rooms = {})
        {
            std::set<uint32_t> armed;
            for (uint32_t i = 0; i < port.rx.count; i++)
            {
                uint32_t const buffer = mac.rx_armed(i);
                if (buffer != 0u)
                {
                    EXPECT_TRUE(armed.insert(buffer).second) << "slot " << i;
                }
            }
            EXPECT_EQ(armed.size(), port.rx.count - rx_lent);
            EXPECT_EQ(port.rx.lent, rx_lent);
            ASSERT_EQ(port.tx.lent, tx_lent);
            for (uint32_t i = 0; i < port.tx.count - tx_lent; i++)
            {
                uint32_t const slot = (port.tx.next + i) % port.tx.count;
                EXPECT_TRUE(armed.insert(mac.tx_buffer(slot)).second) << "transmit slot " << slot;
            }
            for (void const* p : rooms)
            {
                uint32_t const at = static_cast<uint32_t>(static_cast<uint8_t const*>(p) - mac.base());
                EXPECT_TRUE(armed.insert(Mac::DEVICE + at).second) << "a room lent and in a slot";
            }
        }
    };
}

TEST_F(EthPort, the_phy_negotiates_anew_whatever_its_last_user_left)
{
    mac.phy.reg[0] = 0x4C00u; // looped back, powered down and isolated
    ASSERT_EQ(open(), 0);
    EXPECT_EQ(mac.phy.writes.back(), std::make_pair(uint32_t{0u}, uint16_t{0x1200u}));
    EXPECT_EQ(mac.phy.reg[4], FULL_100 | HALF_100 | FULL_10 | HALF_10 | 1u);
    EXPECT_EQ(mac.phy.reg[9], 0x0400u) << "RMII carries no gigabit, and the other bits are the PHY's";
    ASSERT_EQ(kos_eth_close(&port), 0);

    mac.phy.reg[1] = 0x3849u; // no 100 full, no register 15
    mac.phy.writes.clear();
    ASSERT_EQ(open(), 0);
    EXPECT_EQ(mac.phy.reg[4], HALF_100 | FULL_10 | HALF_10 | 1u) << "only what the PHY has";
    for (std::pair<uint32_t, uint16_t> const& w : mac.phy.writes)
    {
        EXPECT_NE(w.first, 9u);
    }
}

TEST_F(EthPort, a_link_that_is_up_on_the_same_offer_outlives_its_driver)
{
    up();
    mac.phy.writes.clear();
    ASSERT_EQ(open(), 0) << "the driver before died";
    EXPECT_TRUE(mac.phy.writes.empty());
    struct kos_eth_link_state link = {};
    ASSERT_EQ(kos_eth_link(&port, &link), 0);
    EXPECT_EQ(link.up, 1u);
    EXPECT_TRUE(mac.enabled());
    mac.phy.reg[0] = 0x3140u; // the forced speed and duplex, which a PHY that negotiates ignores
    ASSERT_EQ(open(), 0);
    EXPECT_TRUE(mac.phy.writes.empty());
}

TEST_F(EthPort, a_link_is_made_anew_where_the_phy_is_not_as_the_open_leaves_it)
{
    struct Case
    {
        char const* what;
        void (*spoil)(Phy& phy);
    };
    Case const cases[] = {
        {"the link is down", [](Phy& phy) { phy.reg[1] = static_cast<uint16_t>(phy.reg[1] & ~(1u << 2)); }},
        {"the negotiation is not over", [](Phy& phy) { phy.reg[1] = static_cast<uint16_t>(phy.reg[1] & ~(1u << 5)); }},
        {"another offer", [](Phy& phy) { phy.reg[4] = HALF_10 | 1u; }},
        {"another offer of gigabit", [](Phy& phy) { phy.reg[9] ^= 1u << 8; }},
        {"a loop", [](Phy& phy) { phy.reg[0] |= 1u << 14; }},
        {"a forced speed", [](Phy& phy) { phy.reg[0] = 1u << 13; }},
        {"powered down", [](Phy& phy) { phy.reg[0] |= 1u << 11; }},
        {"isolated", [](Phy& phy) { phy.reg[0] |= 1u << 10; }},
        {"its transmitter off, which is the KSZ8081's own bit", [](Phy& phy) { phy.reg[0] |= 1u; }},
    };
    up();
    for (Case const& c : cases)
    {
        mac.phy.link_up(FULL_100 | HALF_100 | FULL_10 | HALF_10);
        c.spoil(mac.phy);
        mac.phy.writes.clear();
        ASSERT_EQ(open(), 0) << c.what;
        ASSERT_FALSE(mac.phy.writes.empty()) << c.what;
        EXPECT_EQ(mac.phy.writes.back(), std::make_pair(uint32_t{0u}, uint16_t{0x1200u})) << c.what;
        EXPECT_EQ(mac.phy.reg[4], FULL_100 | HALF_100 | FULL_10 | HALF_10 | 1u) << c.what;
        struct kos_eth_link_state link = {1u, 1u, 100u};
        ASSERT_EQ(kos_eth_link(&port, &link), 0) << c.what;
        EXPECT_EQ(link.up, 0u) << c.what;
    }
}

TEST_F(EthPort, an_open_cut_short_leaves_no_link_on_an_offer_nobody_negotiated)
{
    mac.phy.link_up(FULL_100 | HALF_100 | FULL_10 | HALF_10);
    mac.phy.reg[0] = 0x1000u;
    mac.phy.reg[4] = HALF_10 | 1u; // the link's
    mac.phy.reg[9] |= 1u << 8;
    Phy const before = mac.phy;
    uint32_t cut = 0;
    while (true)
    {
        mac.phy = before;
        mac.mdio_left = cut;
        int32_t const rc = open();
        mac.mdio_left = ~0u;
        if (rc == 0)
        {
            break;
        }
        ASSERT_EQ(rc, -KOS_EIO) << cut;
        ASSERT_EQ(open(), 0) << cut;
        EXPECT_EQ(mac.phy.reg[1] & 1u << 2, 0u) << "negotiated anew, cut after " << cut;
        EXPECT_EQ(mac.phy.writes.back(), std::make_pair(uint32_t{0u}, uint16_t{0x1200u})) << cut;
        cut++;
    }
    EXPECT_GE(cut, 9u) << "five reads and more, and four writes";
}

#if not KICKOS_TEST_PHY_INSIDE
// A DP83825I with no strap, its clock from the controller (SNLS638A, Tables 13, 35 and 36, and 6.6).
class EthDp83825 : public EthPort
{
protected:
    static constexpr char const* NAME = "/dev/eth4";
    using Writes = std::vector<std::pair<uint32_t, uint16_t>>;

    void SetUp() override
    {
        EthPort::SetUp();
        mac.phy.reg[0] = 0x3100u;
        mac.phy.reg[1] = 0x7849u;
        mac.phy.reg[22] = 0x0100u;
        mac.phy.reg[23] = 0x0001u;
        mac.phy.has_own = true;
        mac.phy.settled = [] { return g_now - g_enabled_at >= 2000000; };
    }

    struct kos_eth_config looped()
    {
        struct kos_eth_config cfg = config();
        cfg.loopback = KOS_ETH_LOOP_PHY;
        return cfg;
    }
};

TEST_F(EthDp83825, it_is_told_its_clock_ahead_of_everything_and_no_sooner_than_it_listens)
{
    ASSERT_EQ(open(config(), NAME), 0);
    ASSERT_FALSE(mac.phy.writes.empty());
    EXPECT_EQ(mac.phy.writes.front(), std::make_pair(uint32_t{23u}, uint16_t{0x0081u})) << "50 MHz, the rest as it was";
    EXPECT_EQ(mac.phy.writes.back(), std::make_pair(uint32_t{0u}, uint16_t{0x1200u}));
    EXPECT_EQ(mac.phy.reg[22], 0x0100u);
}

TEST_F(EthDp83825, its_loopback_takes_a_bit_of_its_own_and_the_next_open_takes_it_back)
{
    ASSERT_EQ(open(looped(), NAME), 0);
    EXPECT_EQ(mac.phy.writes, (Writes{{23u, 0x0081u}, {0u, 0x6100u}, {22u, 0x0104u}}))
        << "the loop of its own once it no longer negotiates";
    ASSERT_EQ(kos_eth_close(&port), 0);
    mac.phy.writes.clear();
    ASSERT_EQ(open(looped(), NAME), 0);
    EXPECT_EQ(mac.phy.writes, (Writes{{0u, 0x6100u}}));
    ASSERT_EQ(kos_eth_close(&port), 0);

    mac.phy.writes.clear();
    ASSERT_EQ(open(config(), NAME), 0);
    EXPECT_EQ(mac.phy.writes.front(), std::make_pair(uint32_t{22u}, uint16_t{0x0100u})) << "ahead of the negotiation";
    EXPECT_EQ(mac.phy.writes.back(), std::make_pair(uint32_t{0u}, uint16_t{0x1200u}));
}

TEST_F(EthDp83825, a_link_that_is_up_outlives_its_driver)
{
    ASSERT_EQ(open(config(), NAME), 0);
    mac.phy.link_up(FULL_100 | HALF_100 | FULL_10 | HALF_10);
    mac.phy.writes.clear();
    ASSERT_EQ(open(config(), NAME), 0) << "the driver before died";
    EXPECT_TRUE(mac.phy.writes.empty());
    struct kos_eth_link_state link = {};
    ASSERT_EQ(kos_eth_link(&port, &link), 0);
    EXPECT_EQ(link.up, 1u);
}

TEST_F(EthDp83825, an_open_cut_anywhere_is_told_and_the_next_one_is_whole)
{
    for (bool const loop : {false, true})
    {
        struct kos_eth_config cfg = config();
        if (loop)
        {
            cfg = looped();
        }
        uint32_t cut = 0;
        while (true)
        {
            SetUp();
            mac.mdio_left = cut;
            int32_t const rc = open(cfg, NAME);
            mac.mdio_left = ~0u;
            if (rc == 0)
            {
                break;
            }
            ASSERT_EQ(rc, -KOS_EIO) << cut;
            EXPECT_EQ(port.regs, 0u);
            ASSERT_EQ(open(cfg, NAME), 0) << cut;
            EXPECT_EQ(mac.phy.reg[23], 0x0081u) << cut;
            uint16_t test = 0x0100u;
            uint16_t control = 0x1000u;
            if (loop)
            {
                test = 0x0104u;
                control = 0x6100u;
            }
            EXPECT_EQ(mac.phy.reg[22], test) << cut;
            EXPECT_EQ(mac.phy.reg[0], control) << cut;
            cut++;
        }
        EXPECT_GE(cut, 7u);
    }
}

TEST_F(EthDp83825, a_board_without_it_is_refused)
{
    mac.phy.present = false; // the Teensy 4.1 is sold without its PHY too
    EXPECT_EQ(open(config(), NAME), -KOS_ENXIO);
    EXPECT_EQ(port.regs, 0u);
}

#endif

TEST_F(EthPort, only_the_part_that_has_them_is_asked_for_its_own_registers)
{
    struct kos_eth_config cfg = config();
    cfg.loopback = KOS_ETH_LOOP_PHY;
    ASSERT_EQ(open(cfg), 0);
    ASSERT_EQ(kos_eth_close(&port), 0);
    ASSERT_EQ(open(), 0);
    for (std::pair<uint32_t, uint16_t> const& w : mac.phy.writes)
    {
        EXPECT_LE(w.first, 9u);
    }
}

TEST_F(EthPort, a_received_frame_comes_without_its_fcs_and_with_its_padding_at_every_length)
{
    up();
    for (uint32_t len = 60u; len <= KOS_ETH_FRAME_MAX; len++)
    {
        Frame const sent = pattern(len, len);
        ASSERT_TRUE(mac.receive(sent));
        EXPECT_TRUE(wakes());
        ASSERT_EQ(rx(), sent) << len;
        ASSERT_EQ(rx(), Frame{});
        ASSERT_FALSE(wakes()) << "and the line is down";
    }
    EXPECT_EQ(port.rx_errors, 0u);
}

TEST_F(EthPort, a_burst_fills_the_ring_and_comes_out_in_order_wrap_after_wrap)
{
    up();
    uint32_t seed = 0;
    for (uint32_t round = 0; round < 7u; round++)
    {
        for (uint32_t i = 0; i < 4u; i++)
        {
            ASSERT_TRUE(mac.receive(pattern(60u + i, seed + i)));
        }
        EXPECT_FALSE(mac.receive(pattern(60u, 99u))) << "the ring is full";
        for (uint32_t i = 0; i < 4u; i++)
        {
            ASSERT_EQ(rx(), pattern(60u + i, seed + i));
            if (i == 0u)
            {
                EXPECT_TRUE(mac.rx_ready()) << "the first one taken makes room";
            }
        }
        // One more, so that the next round starts at another slot.
        ASSERT_TRUE(mac.receive(pattern(61u, seed)));
        ASSERT_EQ(rx(), pattern(61u, seed));
        seed += 5u;
    }
}

TEST_F(EthPort, a_frame_longer_than_the_buffer_is_cut_and_its_length_told)
{
    up();
    Frame const sent = pattern(1000u, 3u);
    ASSERT_TRUE(mac.receive(sent));
    Frame buf(200u, 0xEEu);
    EXPECT_EQ(kos_eth_receive(&port, buf.data(), 100u), 1000);
    EXPECT_EQ(Frame(buf.begin(), buf.begin() + 100), Frame(sent.begin(), sent.begin() + 100));
    EXPECT_EQ(Frame(buf.begin() + 100, buf.end()), Frame(100u, 0xEEu)) << "past the buffer";
    EXPECT_EQ(rx(), Frame{}) << "the rest is gone";
    ASSERT_TRUE(mac.receive(sent));
    EXPECT_EQ(kos_eth_receive(&port, nullptr, 0u), 1000);
    EXPECT_EQ(rx(), Frame{});
}

TEST_F(EthPort, a_damaged_frame_is_dropped_and_counted_and_the_next_one_comes)
{
    up();
    uint32_t dropped = 0;
    for (Mac::Damage const& d : Mac::damages())
    {
        ASSERT_TRUE(mac.receive_damaged(pattern(80u, 1u), d));
        ASSERT_TRUE(mac.receive(pattern(81u, 2u)));
        EXPECT_EQ(rx(), pattern(81u, 2u)) << d.what;
        dropped++;
        EXPECT_EQ(port.rx_errors, dropped) << d.what;
        EXPECT_EQ(rx(), Frame{});
        expect_no_buffer_twice(0u, 0u);
    }
    ASSERT_TRUE(mac.receive_damaged(pattern(80u, 1u), Mac::damages().front()));
    EXPECT_EQ(rx(), Frame{}) << "alone, it is no frame";
    (void)wakes();
    EXPECT_FALSE(wakes());
}

TEST_F(EthPort, lent_frames_come_back_in_any_order_and_one_kept_stops_nothing)
{
    up();
    void const* frame[4] = {};
    for (uint32_t i = 0; i < 4u; i++)
    {
        ASSERT_TRUE(mac.receive(pattern(70u + i, i)));
        ASSERT_EQ(kos_eth_rx_take(&port, &frame[i]), static_cast<int32_t>(70u + i));
        EXPECT_EQ(memcmp(frame[i], pattern(70u + i, i).data(), 70u + i), 0);
    }
    void const* none = nullptr;
    EXPECT_EQ(kos_eth_rx_take(&port, &none), -KOS_EAGAIN) << "all lent";
    EXPECT_FALSE(mac.receive(pattern(60u, 9u)));
    EXPECT_FALSE(wakes());

    for (uint32_t i : {2u, 0u, 3u})
    {
        ASSERT_EQ(kos_eth_rx_give(&port, frame[i]), 0);
    }
    for (uint32_t i = 0; i < 20u; i++)
    {
        ASSERT_TRUE(mac.receive(pattern(60u + i, i))) << "with one frame still lent, " << i;
        ASSERT_EQ(rx(), pattern(60u + i, i));
    }
    EXPECT_EQ(memcmp(frame[1], pattern(71u, 1u).data(), 71u), 0) << "the kept one is as it was";
    expect_no_buffer_twice(1u, 0u);
    ASSERT_EQ(kos_eth_rx_give(&port, frame[1]), 0);
    expect_no_buffer_twice(0u, 0u);

    EXPECT_EQ(kos_eth_rx_give(&port, frame[1]), -KOS_EINVAL) << "none is lent";
    ASSERT_TRUE(mac.receive(pattern(60u, 1u)));
    ASSERT_EQ(kos_eth_rx_take(&port, &frame[0]), 60);
    unsigned char const* const start = static_cast<unsigned char const*>(frame[0]);
    EXPECT_EQ(kos_eth_rx_give(&port, start + 1), -KOS_EINVAL) << "inside a frame";
    EXPECT_EQ(kos_eth_rx_give(&port, port.memory), -KOS_EINVAL) << "a descriptor";
    void* room = nullptr;
    ASSERT_EQ(kos_eth_tx_take(&port, &room), KOS_ETH_FRAME_MAX);
    EXPECT_EQ(kos_eth_rx_give(&port, room), -KOS_EINVAL) << "a room of the other ring";
    EXPECT_EQ(kos_eth_tx_give(&port, const_cast<unsigned char*>(start), 60u), -KOS_EINVAL);
    EXPECT_EQ(kos_eth_rx_give(&port, start), 0);
}

TEST_F(EthPort, frames_leave_whole_and_in_order_wrap_after_wrap_at_every_length)
{
    up();
    for (uint32_t len = KOS_ETH_FRAME_MIN; len <= KOS_ETH_FRAME_MAX; len++)
    {
        ASSERT_EQ(send(pattern(len, len)), static_cast<int32_t>(len));
        ASSERT_EQ(mac.transmit(), 1u);
        ASSERT_EQ(mac.wire.back(), pattern(len, len)) << len;
    }
    EXPECT_FALSE(wakes()) << "a sent frame wakes nobody who did not ask";
    std::vector<uint8_t> const long_one = pattern(KOS_ETH_FRAME_MAX + 1u, 1u);
    EXPECT_EQ(kos_eth_send(&port, long_one.data(), KOS_ETH_FRAME_MAX + 1u), -KOS_EMSGSIZE);
    EXPECT_EQ(kos_eth_send(&port, long_one.data(), KOS_ETH_FRAME_MIN - 1u), -KOS_EINVAL);
    EXPECT_EQ(mac.transmit(), 0u) << "neither was queued";
    EXPECT_EQ(port.tx_errors, 0u);
}

TEST_F(EthPort, a_full_transmit_ring_refuses_and_tells_of_the_room)
{
    up();
    mac.wire.clear();
    for (uint32_t round = 0; round < 5u; round++)
    {
        for (uint32_t i = 0; i < 3u; i++)
        {
            ASSERT_EQ(send(pattern(60u + i, round)), static_cast<int32_t>(60u + i));
        }
        EXPECT_EQ(send(pattern(64u, round)), -KOS_EAGAIN);
        EXPECT_FALSE(wakes()) << "no room yet";
        EXPECT_EQ(mac.transmit(1u), 1u);
        EXPECT_TRUE(wakes());
        ASSERT_EQ(send(pattern(64u, round)), 64);
        EXPECT_FALSE(wakes()) << "a take that found room stops asking";
        EXPECT_EQ(mac.transmit(), 3u);
        EXPECT_FALSE(wakes());
        std::vector<Frame> const want
            = {pattern(60u, round), pattern(61u, round), pattern(62u, round), pattern(64u, round)};
        EXPECT_EQ(mac.wire, want);
        mac.wire.clear();
    }
}

TEST_F(EthPort, rooms_leave_in_the_order_they_are_given_and_one_may_come_back_unsent)
{
    up();
    mac.wire.clear();
    void* room[3] = {};
    for (void*& r : room)
    {
        ASSERT_EQ(kos_eth_tx_take(&port, &r), KOS_ETH_FRAME_MAX);
    }
    void* none = nullptr;
    EXPECT_EQ(kos_eth_tx_take(&port, &none), -KOS_EAGAIN) << "all lent";
    for (uint32_t i : {2u, 0u})
    {
        memcpy(room[i], pattern(60u + i, i).data(), 60u + i);
        ASSERT_EQ(kos_eth_tx_give(&port, room[i], 60u + i), 0);
    }
    EXPECT_EQ(kos_eth_tx_give(&port, room[1], KOS_ETH_FRAME_MAX + 1u), -KOS_EMSGSIZE);
    EXPECT_EQ(kos_eth_tx_give(&port, room[1], KOS_ETH_FRAME_MIN - 1u), -KOS_EINVAL);
    ASSERT_EQ(kos_eth_tx_give(&port, room[1], 0u), 0);
    EXPECT_EQ(port.tx.lent, 0u);
    EXPECT_EQ(mac.transmit(), 2u);
    EXPECT_EQ(mac.wire, (std::vector<Frame>{pattern(62u, 2u), pattern(60u, 0u)}));
    EXPECT_EQ(kos_eth_tx_give(&port, room[1], 60u), -KOS_EINVAL) << "none is lent";
    mac.wire.clear();
    std::vector<Frame> want;
    for (uint32_t i = 0; i < 9u; i++)
    {
        want.push_back(pattern(60u, i));
        ASSERT_EQ(send(want.back()), 60) << i;
        if (i % 3u == 2u)
        {
            EXPECT_EQ(mac.transmit(), 3u);
        }
    }
    EXPECT_EQ(mac.wire, want);
}

TEST_F(EthPort, a_frame_the_controller_failed_to_send_is_counted_once)
{
    up();
    ASSERT_EQ(send(pattern(60u, 1u)), 60);
    EXPECT_EQ(mac.transmit(1u, Mac::TX_FAILS), 1u);
    for (uint32_t i = 0; i < 2u; i++)
    {
        ASSERT_EQ(send(pattern(60u, 2u)), 60);
        mac.transmit();
    }
    EXPECT_EQ(port.tx_errors, 0u) << "its slot is not used again yet";
    void* room = nullptr;
    ASSERT_GT(kos_eth_tx_take(&port, &room), 0);
    EXPECT_EQ(port.tx_errors, 1u);
    ASSERT_EQ(kos_eth_tx_give(&port, room, 0u), 0);
    for (uint32_t i = 0; i < 9u; i++)
    {
        ASSERT_EQ(send(pattern(60u, 2u)), 60);
        mac.transmit();
    }
    EXPECT_EQ(port.tx_errors, 1u);
}

// A frame, or the end of one sent, comes at each point of a call that finds nothing: ahead of each access to a
// register, of each barrier, and after the return. The caller then has what came, or its wait returns.
TEST_F(EthPort, no_wake_is_lost_wherever_the_event_falls)
{
    struct Race
    {
        char const* what;
        bool by_receive; // the call that answers -KOS_EAGAIN
        bool a_frame;    // the event: a frame received, or room in a full ring
    };
    Race const races[] = {
        {"a frame against a receive", true, true},
        {"room against a send", false, false},
        {"a frame against a send", false, true},
        {"room against a receive", true, false},
    };
    for (Race const& race : races)
    {
        uint32_t points = 0;
        for (uint32_t point = 0; point == 0u or point <= points; point++)
        {
            SetUp();
            up();
            for (uint32_t i = 0; i < 3u; i++)
            {
                ASSERT_EQ(send(pattern(60u, i)), 60);
            }
            ASSERT_EQ(send(pattern(60u, 3u)), -KOS_EAGAIN);
            ASSERT_FALSE(wakes());
            g_planted = [&]() {
                if (race.a_frame)
                {
                    ASSERT_TRUE(mac.receive(pattern(77u, 7u)));
                }
                else
                {
                    ASSERT_EQ(mac.transmit(1u), 1u);
                }
            };
            uint32_t const before = g_step;
            g_plant = before + point;
            int32_t rc = 0;
            if (race.by_receive)
            {
                uint8_t buf[1518];
                rc = kos_eth_receive(&port, buf, sizeof(buf));
            }
            else
            {
                rc = send(pattern(60u, 3u));
            }
            points = std::max(points, g_step - before);
            if (g_plant != ~0u)
            {
                g_plant = ~0u;
                g_planted();
            }
            if (rc == -KOS_EAGAIN)
            {
                EXPECT_TRUE(wakes()) << race.what << ", ahead of step " << point << " of " << points;
            }
            else
            {
                EXPECT_EQ(race.by_receive, race.a_frame) << race.what;
            }
            if (race.a_frame and not race.by_receive)
            {
                EXPECT_EQ(rx(), pattern(77u, 7u)) << race.what;
            }
        }
        EXPECT_GE(points, 3u) << "the call has points to fall between";
    }
}

TEST_F(EthPort, a_program_that_gives_up_its_send_still_sleeps)
{
    up();
    for (uint32_t i = 0; i < 3u; i++)
    {
        ASSERT_EQ(send(pattern(60u, i)), 60);
    }
    ASSERT_EQ(send(pattern(60u, 3u)), -KOS_EAGAIN);
    ASSERT_EQ(mac.transmit(), 3u);
    uint32_t wakeups = 0;
    while (wakes())
    {
        wakeups++;
        ASSERT_LT(wakeups, 4u) << "the room it was told of wakes it again and again";
        EXPECT_EQ(rx(), Frame{});
    }
    EXPECT_GE(wakeups, 1u);
}

// The promise of a count, where the INT bit of a slot is all there is to count with. A program does what it likes
// with its frames: it keeps some, and gives them back in any order, ahead of the call that finds nothing and after.
// From that call on, the line is up after the count of frames, or once no buffer is left if that comes first.
TEST_F(EthPort, a_count_of_frames_is_kept_whatever_the_program_does_with_them)
{
    if (not Mac::COUNTS_IN_SLOTS)
    {
        return;
    }
    std::minstd_rand dice(45u);
    for (uint32_t depth : {1u, 2u, 3u, 5u, 8u})
    {
        for (uint32_t frames = 0u; frames <= depth; frames++)
        {
            SetUp();
            struct kos_eth_config cfg = config();
            cfg.rx_count = static_cast<uint16_t>(depth);
            cfg.coalesce.rx_frames = frames;
            up(cfg);
            std::deque<uint32_t> came;
            std::vector<void const*> kept;
            uint32_t seed = 0u;
            auto const comes = [&]() {
                if (not mac.receive(pattern(60u + seed % 100u, seed)))
                {
                    return false;
                }
                came.push_back(seed);
                seed++;
                return true;
            };
            auto const gives = [&](uint32_t most) {
                for (uint32_t n = dice() % (most + 1u); n != 0u and not kept.empty(); n--)
                {
                    size_t const which = dice() % kept.size();
                    ASSERT_EQ(kos_eth_rx_give(&port, kept[which]), 0);
                    kept.erase(kept.begin() + static_cast<std::ptrdiff_t>(which));
                }
            };
            for (uint32_t round = 0; round < 400u; round++)
            {
                void const* frame = nullptr;
                int32_t len = kos_eth_rx_take(&port, &frame);
                while (len != -KOS_EAGAIN)
                {
                    ASSERT_FALSE(came.empty());
                    Frame const want = pattern(60u + came.front() % 100u, came.front());
                    ASSERT_EQ(len, static_cast<int32_t>(want.size()));
                    ASSERT_EQ(memcmp(frame, want.data(), want.size()), 0);
                    came.pop_front();
                    kept.push_back(frame);
                    gives(2u);
                    if (dice() % 4u == 0u)
                    {
                        (void)comes(); // under its hands
                    }
                    len = kos_eth_rx_take(&port, &frame);
                }
                ASSERT_TRUE(came.empty()) << "a frame was there and the call found nothing";
                gives(3u);
                (void)wakes();
                ASSERT_FALSE(mac.line());

                uint32_t const buffers = port.rx.count - static_cast<uint32_t>(kept.size());
                uint32_t const due = std::min(std::max(frames, 1u), buffers);
                for (uint32_t i = 0; i < due and not mac.line(); i++)
                {
                    ASSERT_TRUE(comes()) << "a buffer the controller was not given";
                }
                if (due != 0u)
                {
                    ASSERT_TRUE(mac.line()) << "depth " << depth << ", count " << frames << ", " << buffers
                                             << " buffers, round " << round;
                }
            }
        }
    }
}

TEST_F(EthPort, a_count_of_frames_saves_the_interrupts_it_is_for)
{
    if (not Mac::COUNTS_IN_SLOTS)
    {
        return;
    }
    for (uint32_t frames : {0u, 2u, 3u, 4u, 8u})
    {
        SetUp();
        struct kos_eth_config cfg = config();
        cfg.rx_count = 8u;
        cfg.coalesce.rx_frames = frames;
        up(cfg);
        uint32_t wakeups = 0u;
        for (uint32_t i = 0; i < 240u; i++)
        {
            ASSERT_TRUE(mac.receive(pattern(60u, i)));
            if (wakes())
            {
                wakeups++;
                while (rx() != Frame{})
                {
                }
            }
        }
        // The last slot of the ring interrupts, so a count that does not divide the depth costs one more a turn.
        uint32_t const count = std::max(frames, 1u);
        EXPECT_EQ(wakeups, 240u / 8u * ((8u + count - 1u) / count)) << frames;
    }
}

// The armed slots count by the setting they were armed under.
TEST_F(EthPort, a_smaller_count_holds_from_the_next_frame_on_and_loses_none)
{
    if (not Mac::COUNTS_IN_SLOTS)
    {
        return;
    }
    for (uint32_t untaken = 0u; untaken <= 5u; untaken++)
    {
        for (uint32_t kept = 0u; kept <= 2u; kept++)
        {
            for (uint32_t unsent = 0u; unsent <= 3u; unsent++)
            {
                SetUp();
                struct kos_eth_config cfg = config();
                cfg.rx_count = 8u;
                cfg.coalesce.rx_frames = 8u;
                up(cfg);
                // Off slot 0 first, with a slot not armed yet.
                std::vector<void const*> frames(3u);
                for (uint32_t i = 0; i < 3u; i++)
                {
                    ASSERT_TRUE(mac.receive(pattern(80u + i, i)));
                    ASSERT_EQ(kos_eth_rx_take(&port, &frames[i]), static_cast<int32_t>(80u + i));
                }
                for (uint32_t i = kept; i < 3u; i++)
                {
                    ASSERT_EQ(kos_eth_rx_give(&port, frames[i]), 0);
                }
                for (uint32_t i = 0; i < 2u; i++)
                {
                    ASSERT_EQ(send(pattern(60u, i)), 60);
                    ASSERT_EQ(mac.transmit(), 1u);
                }
                for (uint32_t i = 0; i < untaken; i++)
                {
                    ASSERT_TRUE(mac.receive(pattern(100u + i, i)));
                }
                for (uint32_t i = 0; i < unsent; i++)
                {
                    ASSERT_EQ(send(pattern(120u + i, i)), static_cast<int32_t>(120u + i));
                }
                mac.wire.clear();
                struct kos_eth_coalesce off = {};
                ASSERT_EQ(kos_eth_coalesce_set(&port, &off), 0);
                EXPECT_TRUE(wakes());
                EXPECT_EQ(port.link.up, 1u);
                for (uint32_t i = 0; i < untaken; i++)
                {
                    ASSERT_EQ(rx(), pattern(100u + i, i)) << untaken << " " << kept;
                }
                ASSERT_EQ(rx(), Frame{});
                (void)wakes();
                expect_no_buffer_twice(kept, 0u);
                for (uint32_t i = 0; i < 20u; i++)
                {
                    ASSERT_TRUE(mac.receive(pattern(60u + i, i)));
                    ASSERT_TRUE(wakes()) << "each frame interrupts from now on";
                    ASSERT_EQ(rx(), pattern(60u + i, i));
                    ASSERT_EQ(rx(), Frame{});
                }
                ASSERT_EQ(mac.transmit(), unsent);
                for (uint32_t i = 0; i < unsent; i++)
                {
                    EXPECT_EQ(mac.wire[i], pattern(120u + i, i));
                }
                for (uint32_t i = 0; i < 7u; i++)
                {
                    ASSERT_EQ(send(pattern(60u + i, i)), static_cast<int32_t>(60u + i));
                    ASSERT_EQ(mac.transmit(), 1u);
                    EXPECT_EQ(mac.wire.back(), pattern(60u + i, i));
                }
                for (uint32_t i = 0; i < kept; i++)
                {
                    EXPECT_EQ(memcmp(frames[i], pattern(80u + i, i).data(), 80u + i), 0);
                    ASSERT_EQ(kos_eth_rx_give(&port, frames[i]), 0);
                }
                expect_no_buffer_twice(0u, 0u);
            }
        }
    }
}

TEST_F(EthPort, a_port_the_task_watches_needs_no_notification)
{
    g_watched = "/dev/eth0";
    struct kos_eth_config cfg = config();
    cfg.notify = 0u;
    cfg.notify_bit = 0u;
    ASSERT_EQ(kos_eth_open(&port, "/dev/eth0", &cfg), 0);
    EXPECT_EQ(port.notify, BIT_CAP);
}

TEST_F(EthPort, every_refusal_of_open_has_its_code_and_leaves_nothing)
{
    struct Refusal
    {
        char const* what;
        int32_t rc;
        std::function<void(struct kos_eth_config&)> plant;
        char const* name = "/dev/eth0";
    };
    Refusal const refusals[] = {
        {"a notification not found", -KOS_EINVAL, [](struct kos_eth_config& c) { c.notify = KOS_CAP_NONE; c.notify_bit = 0u; g_watched = "/dev/eth0"; }},
        {"a bit of no notification", -KOS_EINVAL, [](struct kos_eth_config& c) { c.notify = 0u; g_watched = "/dev/eth0"; }},
        {"a port it does not watch", -KOS_EINVAL, [](struct kos_eth_config& c) { c.notify = 0u; c.notify_bit = 0u; g_watched = "/dev/eth1"; }},
        {"a bit past 31", -KOS_EINVAL, [](struct kos_eth_config& c) { c.notify_bit = 32u; }},
        {"no receive ring", -KOS_EINVAL, [](struct kos_eth_config& c) { c.rx_count = 0u; }},
        {"no transmit ring", -KOS_EINVAL, [](struct kos_eth_config& c) { c.tx_count = 0u; }},
        {"a group address", -KOS_EINVAL, [](struct kos_eth_config& c) { c.mac[0] = 0x03u; }},
        {"no address", -KOS_EINVAL, [](struct kos_eth_config& c) { memset(c.mac, 0, 6u); }},
        {"half promiscuous", -KOS_EINVAL, [](struct kos_eth_config& c) { c.promiscuous = 2u; }},
        {"a loopback it lacks", -KOS_EINVAL, [](struct kos_eth_config& c) { c.loopback = 3u; }},
        {"a name no row has", -KOS_ENOENT, [](struct kos_eth_config&) {}, "/dev/eth7"},
        {"a row of another class", -KOS_ENOENT, [](struct kos_eth_config&) {}, "/dev/spi0"},
        {"a device not held", -KOS_EACCES, [](struct kos_eth_config&) {}, "/dev/eth2"},
        {"a pin not held", -KOS_EACCES, [](struct kos_eth_config&) { g_refused_pin = 9u; }},
        {"a notification it may not signal", -KOS_EACCES, [](struct kos_eth_config&) { g_notify_rc = -KOS_EACCES; }},
        {"no notification there", -KOS_EBADF, [](struct kos_eth_config&) { g_badge_rc = -KOS_EBADF; }},
        {"no room for a capability", -KOS_EMFILE, [](struct kos_eth_config&) { g_badge_rc = -KOS_EMFILE; }},
        {"a short window", -KOS_EBADF, [](struct kos_eth_config&) { kickos::test::g_window.size = 0x100u; }},
        {"too little DMA memory", -KOS_ENOMEM, [](struct kos_eth_config& c) { c.rx_count = 20u; }},
        {"no DMA memory", -KOS_ENOMEM, [](struct kos_eth_config&) { g_dma_rc = -KOS_ENOENT; }},
        {"DMA memory another holds", -KOS_EBUSY, [](struct kos_eth_config&) { g_dma_rc = -KOS_EBUSY; }},
        {"DMA memory out of reach", -KOS_ENOTSUP, [](struct kos_eth_config&) { g_device = 0xFFFFF000u; }},
        {"no PHY", -KOS_ENXIO, [](struct kos_eth_config&) { g_mac->phy.present = false; }},
        {"an MDIO that never ends", -KOS_EIO, [](struct kos_eth_config&) { g_mac->mdio_dead = true; }},
        {"a block that is not turned on", -KOS_ENOTSUP, [](struct kos_eth_config&) { g_enable_rc = -KOS_ENOTSUP; }},
        {"a block with no known clock", -KOS_ENOTSUP, [](struct kos_eth_config&) { g_clock_hz = 0u; }},
    };
    for (Refusal const& r : refusals)
    {
        SetUp();
        struct kos_eth_config cfg = config();
        r.plant(cfg);
        port.regs = 1u;
        EXPECT_EQ(kos_eth_open(&port, r.name, &cfg), r.rc) << r.what;
        EXPECT_EQ(port.regs, 0u) << r.what << " leaves the handle closed";
        if (Mac::TURNS_OFF)
        {
            EXPECT_FALSE(mac.on) << r.what << " leaves the block off";
        }
        EXPECT_FALSE(mac.enabled()) << r.what;
        EXPECT_EQ(g_closed.size(), g_minted) << r.what << " leaves a capability behind";
    }
    SetUp();
    struct kos_eth_config cfg = config();
    EXPECT_EQ(kos_eth_open(nullptr, "/dev/eth0", &cfg), -KOS_EINVAL);
    EXPECT_EQ(kos_eth_open(&port, nullptr, &cfg), -KOS_EINVAL);
    EXPECT_EQ(kos_eth_open(&port, "/dev/eth0", nullptr), -KOS_EINVAL);
}

TEST_F(EthPort, an_all_zero_address_takes_the_one_the_block_holds)
{
    uint8_t const want[] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x5A};
    mac.address_put(want);
    struct kos_eth_config cfg = config();
    memset(cfg.mac, 0, sizeof(cfg.mac));
    ASSERT_EQ(open(cfg), 0);
    uint8_t own[6] = {};
    ASSERT_EQ(kos_eth_mac(&port, own), 0);
    EXPECT_EQ(memcmp(own, want, 6u), 0);
    EXPECT_TRUE(mac.address_held(want)) << "past the reset";
    ASSERT_EQ(kos_eth_close(&port), 0);
    mac.phy.present = false;
    ASSERT_EQ(open(cfg), -KOS_ENXIO);
    mac.phy.present = true;
    if (not Mac::KEEPS_ADDRESS)
    {
        EXPECT_EQ(open(cfg), -KOS_EINVAL) << "the close reset the block";
        return;
    }
    ASSERT_EQ(open(cfg), 0) << "neither a close nor a refused open loses it";
    ASSERT_EQ(kos_eth_mac(&port, own), 0);
    EXPECT_EQ(memcmp(own, want, 6u), 0);
}

TEST_F(EthPort, a_bus_error_wakes_and_is_told_by_both_directions)
{
    up();
    for (uint32_t i = 0; i < 3u; i++)
    {
        ASSERT_EQ(send(pattern(60u, i)), 60);
    }
    mac.bus_error();
    EXPECT_TRUE(wakes());
    uint8_t buf[60];
    EXPECT_EQ(kos_eth_receive(&port, buf, sizeof(buf)), -KOS_EIO);
    EXPECT_EQ(send(pattern(60u, 1u)), -KOS_EIO);
    EXPECT_EQ(kos_eth_receive(&port, buf, sizeof(buf)), -KOS_EIO) << "until it is opened again";
    ASSERT_EQ(kos_eth_close(&port), 0);
    up();
    ASSERT_TRUE(mac.receive(pattern(60u, 4u)));
    EXPECT_EQ(rx(), pattern(60u, 4u));
}

TEST_F(EthPort, a_bus_error_is_told_to_a_sender_while_there_is_room)
{
    up();
    mac.bus_error();
    EXPECT_EQ(send(pattern(60u, 1u)), -KOS_EIO);
    EXPECT_EQ(port.tx.lent, 0u);
}

TEST_F(EthPort, a_bus_error_outlives_a_new_speed_and_a_smaller_count)
{
    struct kos_eth_config cfg = config();
    cfg.coalesce.rx_frames = 4u;
    up(cfg);
    mac.bus_error();
    struct kos_eth_coalesce off = {};
    EXPECT_EQ(kos_eth_coalesce_set(&port, &off), -KOS_EIO);
    mac.phy.link_up(HALF_10);
    struct kos_eth_link_state link = {};
    EXPECT_EQ(kos_eth_link(&port, &link), -KOS_EIO);
    EXPECT_FALSE(mac.enabled()) << "only an open starts it again";
    EXPECT_EQ(send(pattern(60u, 1u)), -KOS_EIO);
}

TEST_F(EthPort, a_send_refused_for_a_link_gone_down_leaves_the_line_low)
{
    up();
    for (uint32_t i = 0; i < 3u; i++)
    {
        ASSERT_EQ(send(pattern(60u, i)), 60);
    }
    ASSERT_EQ(send(pattern(60u, 9u)), -KOS_EAGAIN);
    mac.phy.link_down();
    struct kos_eth_link_state link = {};
    ASSERT_EQ(kos_eth_link(&port, &link), 0);
    ASSERT_EQ(mac.transmit(), 3u) << "the controller runs on";
    ASSERT_EQ(send(pattern(60u, 9u)), -KOS_ENETDOWN);
    EXPECT_FALSE(mac.line()) << "a program that only sends would never sleep again";
}

TEST_F(EthPort, a_phy_that_goes_is_told_and_the_port_runs_on)
{
    up();
    struct kos_eth_link_state link = {1u, 1u, 100u};
    mac.phy.present = false;
    EXPECT_EQ(kos_eth_link(&port, &link), -KOS_ENXIO);
    mac.mdio_dead = true;
    EXPECT_EQ(kos_eth_link(&port, &link), -KOS_EIO);
    EXPECT_EQ(link.up, 1u) << "nothing was written";
    EXPECT_EQ(send(pattern(60u, 1u)), 60);
}

TEST_F(EthPort, a_thread_off_the_core_past_the_bound_still_finds_its_mdio_access_done)
{
    up();
    mac.mdio_dead = true;
    // The first reading of the clock starts the bound. The second comes after a look that found nothing.
    g_off_core = [&]() {
        g_off_core = [&]() {
            g_now += 5000000;
            mac.mdio_ends(0xFFFFu); // nobody there, which is an answer
        };
    };
    struct kos_eth_link_state link = {};
    EXPECT_EQ(kos_eth_link(&port, &link), -KOS_ENXIO);
}

TEST_F(EthPort, the_close_stops_the_controller_before_it_returns)
{
    up();
    ASSERT_EQ(send(pattern(60u, 1u)), 60);
    ASSERT_TRUE(mac.receive(pattern(60u, 2u)));
    g_disable_rc = -KOS_EIO;
    EXPECT_EQ(kos_eth_close(&port), -KOS_EIO);
    EXPECT_NE(port.regs, 0u) << "still open, for another try";
    EXPECT_FALSE(mac.enabled());
    EXPECT_FALSE(mac.line());
    std::vector<uint64_t> const memory = mac.storage;
    EXPECT_FALSE(mac.receive(pattern(60u, 3u)));
    EXPECT_EQ(mac.transmit(), 0u);
    EXPECT_EQ(mac.storage, memory);
    g_disable_rc = 0;
    EXPECT_EQ(kos_eth_close(&port), 0);
    EXPECT_EQ(port.regs, 0u);
    EXPECT_EQ(mac.on, not Mac::TURNS_OFF);
    EXPECT_FALSE(mac.enabled());
    EXPECT_EQ(g_closed, std::vector<kos_cap_t>{BIT_CAP});

    EXPECT_EQ(kos_eth_close(&port), 0) << "idempotent";
    EXPECT_EQ(kos_eth_close(nullptr), -KOS_EINVAL);
}

TEST_F(EthPort, a_closed_handle_and_a_null_argument_are_refused_by_every_call)
{
    uint8_t buf[64] = {};
    void const* frame = nullptr;
    void* room = nullptr;
    struct kos_eth_link_state link = {};
    struct kos_eth_coalesce c = {};
    for (bool opened : {false, true})
    {
        if (opened)
        {
            up();
        }
        struct kos_eth* const e = &port;
        int32_t const want = -KOS_EBADF;
        if (not opened)
        {
            EXPECT_EQ(kos_eth_send(e, buf, 60u), want);
            EXPECT_EQ(kos_eth_receive(e, buf, 60u), want);
            EXPECT_EQ(kos_eth_rx_take(e, &frame), want);
            EXPECT_EQ(kos_eth_rx_give(e, buf), want);
            EXPECT_EQ(kos_eth_tx_take(e, &room), want);
            EXPECT_EQ(kos_eth_tx_give(e, buf, 60u), want);
            EXPECT_EQ(kos_eth_link(e, &link), want);
            EXPECT_EQ(kos_eth_mac(e, buf), want);
            EXPECT_EQ(kos_eth_coalesce_set(e, &c), want);
            EXPECT_EQ(kos_eth_coalesce_get(e, &c), want);
        }
        EXPECT_EQ(kos_eth_send(e, nullptr, 60u), -KOS_EINVAL);
        EXPECT_EQ(kos_eth_receive(e, nullptr, 60u), -KOS_EINVAL);
        EXPECT_EQ(kos_eth_rx_take(e, nullptr), -KOS_EINVAL);
        EXPECT_EQ(kos_eth_rx_give(e, nullptr), -KOS_EINVAL);
        EXPECT_EQ(kos_eth_tx_take(e, nullptr), -KOS_EINVAL);
        EXPECT_EQ(kos_eth_tx_give(e, nullptr, 60u), -KOS_EINVAL);
        EXPECT_EQ(kos_eth_link(e, nullptr), -KOS_EINVAL);
        EXPECT_EQ(kos_eth_mac(e, nullptr), -KOS_EINVAL);
        EXPECT_EQ(kos_eth_coalesce_set(e, nullptr), -KOS_EINVAL);
        EXPECT_EQ(kos_eth_coalesce_get(e, nullptr), -KOS_EINVAL);
        EXPECT_EQ(kos_eth_send(nullptr, buf, 60u), -KOS_EINVAL);
    }
}

#endif
