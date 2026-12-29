// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The Ethernet class over the ENET engine (system/driver/front/eth_front.cc, eth_phy.cc and
// system/driver/enet/eth_enet.cc), over a model of the block (enet/enet_model.h). It is built twice: with the
// i.MX 8M Plus's facts, and with the K64F's, which has no gigabit and no coalescing register.
//
// What this cannot witness: that the block does what its manual says, a data cache, and the barriers, a host
// showing the model every store at once.

#include "enet/enet_model.h"
#include "window_fake.h"

#include <kickos/driver/eth.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <regs/enet.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <deque>
#include <functional>
#include <random>
#include <set>
#include <vector>

#include <stdint.h>
#include <string.h>

using namespace kickos::test::enet;

namespace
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

    Enet* g_enet = nullptr;
    int64_t g_now = 0;
    uint32_t g_step = 0;    // accesses and barriers so far
    uint32_t g_plant = ~0u; // the step just ahead of which g_planted runs
    std::function<void()> g_planted;
    std::function<void()> g_off_core; // runs at the next reading of the clock, once

    bool g_raised = false; // the caller's bit
    uint32_t g_raises = 0;
    int g_badge_rc = 0;
    int g_notify_rc = 0;
    int g_enable_rc = 0;
    int g_disable_rc = 0;
    int g_dma_rc = 0;
    uint64_t g_device = Enet::DEVICE;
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
        bool const woken = g_raised or g_enet->line();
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

uint32_t mmio_read(uintptr_t addr, uint32_t width)
{
    EXPECT_EQ(width, 4u);
    step();
    return g_enet->read(static_cast<uint32_t>(addr - REGS_AT));
}

void mmio_write(uintptr_t addr, uint32_t width, uint32_t value)
{
    EXPECT_EQ(width, 4u);
    step();
    if (not kickos::enet::COALESCES)
    {
        EXPECT_NE(addr - REGS_AT, 0xF0u) << "it has no TXIC";
        EXPECT_NE(addr - REGS_AT, 0x100u) << "nor RXIC";
    }
    g_enet->write(static_cast<uint32_t>(addr - REGS_AT), value);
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
            g_enet->on = true;
        }
        return g_enable_rc;
    }

    int kos_periph_disable(uint32_t window)
    {
        EXPECT_EQ(window, PLACE);
        if (g_disable_rc == 0)
        {
            g_enet->on = false;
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
        g_dma_stopped = not g_enet->enabled();
        if (g_dma_rc != 0)
        {
            return g_dma_rc;
        }
        if (size > g_enet->memory_bytes)
        {
            return -KOS_EINVAL;
        }
        *out = {};
        out->at = g_enet->base();
        out->device = g_device;
        out->size = g_enet->memory_bytes;
        return 0;
    }
}

namespace
{
    class EthEnet : public ::testing::Test
    {
    protected:
        Enet enet;
        struct kos_eth port = {};

        void SetUp() override
        {
            g_enet = &enet;
            enet.memory(32768u);
            enet.reg[0x120] = 0x12345678u; // what a last user left in a hash table
            g_now = 0;
            g_step = 0;
            g_plant = ~0u;
            g_off_core = nullptr;
            g_raised = false;
            g_raises = 0;
            g_badge_rc = 0;
            g_notify_rc = 0;
            g_enable_rc = 0;
            g_disable_rc = 0;
            g_dma_rc = 0;
            g_device = Enet::DEVICE;
            g_clock_hz = CLOCK_HZ;
            g_muxed.clear();
            g_refused_pin = 0xFFFFu;
            g_closed.clear();
            g_minted = 0;
            kickos::test::g_window = {PLACE, REGS_AT, 0x1000u, KOS_WINDOW_DEVICE, "/raw/enet1"};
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
            enet.phy.link_up(FULL_100 | HALF_100 | FULL_10 | HALF_10);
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
                if ((enet.rx_bd(i)->status & BD_E) != 0u)
                {
                    EXPECT_TRUE(armed.insert(enet.rx_bd(i)->buffer).second) << "slot " << i;
                }
            }
            EXPECT_EQ(armed.size(), port.rx.count - rx_lent);
            EXPECT_EQ(port.rx.lent, rx_lent);
            ASSERT_EQ(port.tx.lent, tx_lent);
            for (uint32_t i = 0; i < port.tx.count - tx_lent; i++)
            {
                uint32_t const slot = (port.tx.next + i) % port.tx.count;
                EXPECT_TRUE(armed.insert(enet.tx_bd(slot)->buffer).second) << "transmit slot " << slot;
            }
            for (void const* p : rooms)
            {
                uint32_t const at = static_cast<uint32_t>(static_cast<uint8_t const*>(p) - enet.base());
                EXPECT_TRUE(armed.insert(Enet::DEVICE + at).second) << "a room lent and in a slot";
            }
        }
    };
}

TEST_F(EthEnet, the_open_stops_the_block_takes_its_memory_and_leaves_it_ready_for_the_link)
{
    enet.on = true;
    enet.reg[0x24] = 2u; // the driver before died with it running
    ASSERT_EQ(open(), 0);
    EXPECT_TRUE(g_dma_stopped);
    // 4 and 3 descriptors of 32 bytes, each ring on a boundary of the chip's, and 7 buffers.
    uint32_t const align = kickos::enet::DMA_ALIGN;
    uint32_t const rings = (4u * 32u + align - 1u) / align * align + (3u * 32u + align - 1u) / align * align;
    EXPECT_EQ(g_dma_asked, rings + 7u * 1536u);
    EXPECT_EQ(g_muxed, (std::vector<kos_pin_t>{7u, 9u}));
    EXPECT_EQ(enet.reg[0x1B0], 1536u) << "no frame spans two buffers";
    EXPECT_EQ(enet.reg[0xE4], 0x02112233u);
    EXPECT_EQ(enet.reg[0xE8], 0x44550000u);
    EXPECT_EQ(enet.reg[0x118], 0u);
    EXPECT_EQ(enet.reg[0x120], ~0u) << "every group";
    EXPECT_EQ(enet.reg[0x124], ~0u);
    EXPECT_EQ(enet.reg[0x44], 2u << 8 | 53u << 1) << "2.47 MHz, and 3 clocks of 3.75 ns of hold";
    EXPECT_FALSE(enet.enabled()) << "nothing moves ahead of the link";
    EXPECT_TRUE(wakes()) << "the open raises the bit";
    EXPECT_FALSE(wakes());
    EXPECT_EQ(rx(), Frame{});
    EXPECT_EQ(send(pattern(60u, 1u)), -KOS_ENETDOWN);
}

TEST_F(EthEnet, the_phy_negotiates_anew_whatever_its_last_user_left)
{
    enet.phy.reg[0] = 0x4C00u; // looped back, powered down and isolated
    ASSERT_EQ(open(), 0);
    EXPECT_EQ(enet.phy.writes.back(), std::make_pair(uint32_t{0u}, uint16_t{0x1200u}));
    EXPECT_EQ(enet.phy.reg[4], FULL_100 | HALF_100 | FULL_10 | HALF_10 | 1u);
    EXPECT_EQ(enet.phy.reg[9], 0x0400u) << "RMII carries no gigabit, and the other bits are the PHY's";
    ASSERT_EQ(kos_eth_close(&port), 0);

    enet.phy.reg[1] = 0x3849u; // no 100 full, no register 15
    enet.phy.writes.clear();
    ASSERT_EQ(open(), 0);
    EXPECT_EQ(enet.phy.reg[4], HALF_100 | FULL_10 | HALF_10 | 1u) << "only what the PHY has";
    for (std::pair<uint32_t, uint16_t> const& w : enet.phy.writes)
    {
        EXPECT_NE(w.first, 9u);
    }
}

TEST_F(EthEnet, a_link_that_is_up_on_the_same_offer_outlives_its_driver)
{
    up();
    enet.phy.writes.clear();
    ASSERT_EQ(open(), 0) << "the driver before died";
    EXPECT_TRUE(enet.phy.writes.empty());
    struct kos_eth_link_state link = {};
    ASSERT_EQ(kos_eth_link(&port, &link), 0);
    EXPECT_EQ(link.up, 1u);
    EXPECT_TRUE(enet.enabled());
    enet.phy.reg[0] = 0x3140u; // the forced speed and duplex, which a PHY that negotiates ignores
    ASSERT_EQ(open(), 0);
    EXPECT_TRUE(enet.phy.writes.empty());
}

TEST_F(EthEnet, a_link_is_made_anew_where_the_phy_is_not_as_the_open_leaves_it)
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
        enet.phy.link_up(FULL_100 | HALF_100 | FULL_10 | HALF_10);
        c.spoil(enet.phy);
        enet.phy.writes.clear();
        ASSERT_EQ(open(), 0) << c.what;
        ASSERT_FALSE(enet.phy.writes.empty()) << c.what;
        EXPECT_EQ(enet.phy.writes.back(), std::make_pair(uint32_t{0u}, uint16_t{0x1200u})) << c.what;
        EXPECT_EQ(enet.phy.reg[4], FULL_100 | HALF_100 | FULL_10 | HALF_10 | 1u) << c.what;
        struct kos_eth_link_state link = {1u, 1u, 100u};
        ASSERT_EQ(kos_eth_link(&port, &link), 0) << c.what;
        EXPECT_EQ(link.up, 0u) << c.what;
    }
}

TEST_F(EthEnet, an_open_cut_short_leaves_no_link_on_an_offer_nobody_negotiated)
{
    enet.phy.link_up(FULL_100 | HALF_100 | FULL_10 | HALF_10);
    enet.phy.reg[0] = 0x1000u;
    enet.phy.reg[4] = HALF_10 | 1u; // the link's
    enet.phy.reg[9] |= 1u << 8;
    Phy const before = enet.phy;
    uint32_t cut = 0;
    while (true)
    {
        enet.phy = before;
        enet.mdio_left = cut;
        int32_t const rc = open();
        enet.mdio_left = ~0u;
        if (rc == 0)
        {
            break;
        }
        ASSERT_EQ(rc, -KOS_EIO) << cut;
        ASSERT_EQ(open(), 0) << cut;
        EXPECT_EQ(enet.phy.reg[1] & 1u << 2, 0u) << "negotiated anew, cut after " << cut;
        EXPECT_EQ(enet.phy.writes.back(), std::make_pair(uint32_t{0u}, uint16_t{0x1200u})) << cut;
        cut++;
    }
    EXPECT_GE(cut, 9u) << "five reads and more, and four writes";
}

TEST_F(EthEnet, the_controller_follows_what_the_two_ends_agreed_on)
{
    struct Case
    {
        uint16_t partner;
        uint16_t mbps;
        uint8_t full;
        uint32_t rcr;
        uint32_t tcr;
    };
    constexpr uint32_t RCR = 1522u << 16 | 1u << 8 | 1u << 2; // MAX_FL, RMII_MODE, MII_MODE
    Case const cases[] = {
        {FULL_100 | HALF_100 | FULL_10 | HALF_10, 100u, 1u, RCR, 4u},
        {HALF_100 | FULL_10 | HALF_10, 100u, 0u, RCR | 2u, 0u},
        {FULL_10 | HALF_10, 10u, 1u, RCR | 1u << 9, 4u},
        {HALF_10, 10u, 0u, RCR | 1u << 9 | 2u, 0u},
    };
    ASSERT_EQ(open(), 0);
    struct kos_eth_link_state link = {1u, 1u, 100u};
    ASSERT_EQ(kos_eth_link(&port, &link), 0);
    EXPECT_EQ(link.up, 0u);
    EXPECT_EQ(link.mbps, 0u);
    enet.phy.link_up(HALF_10);
    enet.phy.reg[1] = static_cast<uint16_t>(enet.phy.reg[1] & ~(1u << 5));
    ASSERT_EQ(kos_eth_link(&port, &link), 0);
    EXPECT_EQ(link.up, 0u) << "the negotiation is not over";
    for (Case const& c : cases)
    {
        enet.phy.link_up(c.partner);
        ASSERT_EQ(kos_eth_link(&port, &link), 0);
        EXPECT_EQ(link.up, 1u);
        EXPECT_EQ(link.mbps, c.mbps);
        EXPECT_EQ(link.full_duplex, c.full);
        EXPECT_EQ(enet.reg[0x84], c.rcr);
        EXPECT_EQ(enet.reg[0xC4], c.tcr);
        EXPECT_EQ(enet.reg[0x180], Enet::DEVICE) << "at each start";
        EXPECT_EQ(enet.reg[0x184] % kickos::enet::DMA_ALIGN, 0u);
        EXPECT_EQ(enet.reg[0x188], 1536u);
        EXPECT_EQ(enet.reg[0x24], kickos::enet::ECR_FIXED | 1u << 8 | 1u << 4 | 1u << 1);
        EXPECT_TRUE(enet.rx_ready());
    }
    uint32_t const starts = enet.starts;
    EXPECT_EQ(starts, 4u);
    ASSERT_EQ(kos_eth_link(&port, &link), 0);
    EXPECT_EQ(enet.starts, starts) << "nothing changed";

    enet.phy.link_down();
    ASSERT_EQ(kos_eth_link(&port, &link), 0);
    EXPECT_EQ(link.up, 0u);
    EXPECT_EQ(send(pattern(60u, 1u)), -KOS_ENETDOWN);
    enet.phy.link_up(HALF_10);
    ASSERT_EQ(kos_eth_link(&port, &link), 0);
    EXPECT_EQ(enet.starts, starts) << "back as it was";
    EXPECT_EQ(send(pattern(60u, 1u)), 60);
}

TEST_F(EthEnet, gigabit_is_offered_and_run_where_the_controller_and_the_wiring_have_it)
{
    if (not kickos::enet::GIGABIT)
    {
        EXPECT_EQ(open(config(), "/dev/eth1"), -KOS_ENOTSUP) << "no RGMII";
        EXPECT_FALSE(enet.on);
        return;
    }
    ASSERT_EQ(open(config(), "/dev/eth1"), 0);
    enet.phy.link_up(FULL_100 | HALF_100, 1u << 11);
    EXPECT_EQ(enet.phy.reg[9], 0x0600u) << "full duplex alone";
    struct kos_eth_link_state link = {};
    ASSERT_EQ(kos_eth_link(&port, &link), 0);
    EXPECT_EQ(link.mbps, 1000u);
    EXPECT_EQ(link.full_duplex, 1u);
    EXPECT_NE(enet.reg[0x24] & 1u << 5, 0u) << "SPEED";
    EXPECT_EQ(enet.reg[0x84], 1522u << 16 | 1u << 6 | 1u << 2) << "RGMII_EN";
    enet.phy.link_up(FULL_100 | HALF_100, 1u << 10);
    ASSERT_EQ(kos_eth_link(&port, &link), 0);
    EXPECT_EQ(link.mbps, 100u) << "the other end has half duplex gigabit alone";
    EXPECT_EQ(enet.reg[0x24] & 1u << 5, 0u);
}

TEST_F(EthEnet, a_received_frame_comes_without_its_fcs_and_with_its_padding_at_every_length)
{
    up();
    for (uint32_t len = 60u; len <= KOS_ETH_FRAME_MAX; len++)
    {
        Frame const sent = pattern(len, len);
        ASSERT_TRUE(enet.receive(sent));
        EXPECT_TRUE(wakes());
        ASSERT_EQ(rx(), sent) << len;
        ASSERT_EQ(rx(), Frame{});
        ASSERT_FALSE(wakes()) << "and the line is down";
    }
    EXPECT_EQ(port.rx_errors, 0u);
}

TEST_F(EthEnet, a_burst_fills_the_ring_and_comes_out_in_order_wrap_after_wrap)
{
    up();
    uint32_t seed = 0;
    for (uint32_t round = 0; round < 7u; round++)
    {
        for (uint32_t i = 0; i < 4u; i++)
        {
            ASSERT_TRUE(enet.receive(pattern(60u + i, seed + i)));
        }
        EXPECT_FALSE(enet.receive(pattern(60u, 99u))) << "the ring is full";
        for (uint32_t i = 0; i < 4u; i++)
        {
            ASSERT_EQ(rx(), pattern(60u + i, seed + i));
            if (i == 0u)
            {
                EXPECT_TRUE(enet.rx_ready()) << "the first one taken makes room";
            }
        }
        // One more, so that the next round starts at another slot.
        ASSERT_TRUE(enet.receive(pattern(61u, seed)));
        ASSERT_EQ(rx(), pattern(61u, seed));
        seed += 5u;
    }
}

TEST_F(EthEnet, a_frame_longer_than_the_buffer_is_cut_and_its_length_told)
{
    up();
    Frame const sent = pattern(1000u, 3u);
    ASSERT_TRUE(enet.receive(sent));
    Frame buf(200u, 0xEEu);
    EXPECT_EQ(kos_eth_receive(&port, buf.data(), 100u), 1000);
    EXPECT_EQ(Frame(buf.begin(), buf.begin() + 100), Frame(sent.begin(), sent.begin() + 100));
    EXPECT_EQ(Frame(buf.begin() + 100, buf.end()), Frame(100u, 0xEEu)) << "past the buffer";
    EXPECT_EQ(rx(), Frame{}) << "the rest is gone";
    ASSERT_TRUE(enet.receive(sent));
    EXPECT_EQ(kos_eth_receive(&port, nullptr, 0u), 1000);
    EXPECT_EQ(rx(), Frame{});
}

TEST_F(EthEnet, a_damaged_frame_is_dropped_and_counted_and_the_next_one_comes)
{
    up();
    struct Damage
    {
        uint16_t status;
        uint16_t control;
        char const* what;
    };
    Damage const kinds[] = {
        {BD_LG, 0u, "too long"},  {BD_NO, 0u, "not whole octets"}, {BD_CR, 0u, "a bad FCS"},
        {BD_OV, 0u, "an overrun"},  {BD_TR, 0u, "cut"},          {0u, BDX_ME, "a MAC error"},
        {0u, BDX_PE, "a PHY error"}, {0u, BDX_CE, "a collision"}, {BD_OV, BDX_ME, "both at once"},
    };
    uint32_t dropped = 0;
    for (Damage const& d : kinds)
    {
        ASSERT_TRUE(enet.receive(pattern(80u, 1u), d.status, d.control));
        ASSERT_TRUE(enet.receive(pattern(81u, 2u)));
        EXPECT_EQ(rx(), pattern(81u, 2u)) << d.what;
        dropped++;
        EXPECT_EQ(port.rx_errors, dropped) << d.what;
        EXPECT_EQ(rx(), Frame{});
        expect_no_buffer_twice(0u, 0u);
    }
    ASSERT_TRUE(enet.receive(pattern(80u, 1u), BD_CR));
    EXPECT_EQ(rx(), Frame{}) << "alone, it is no frame";
    (void)wakes();
    EXPECT_FALSE(wakes());
}

TEST_F(EthEnet, lent_frames_come_back_in_any_order_and_one_kept_stops_nothing)
{
    up();
    void const* frame[4] = {};
    for (uint32_t i = 0; i < 4u; i++)
    {
        ASSERT_TRUE(enet.receive(pattern(70u + i, i)));
        ASSERT_EQ(kos_eth_rx_take(&port, &frame[i]), static_cast<int32_t>(70u + i));
        EXPECT_EQ(memcmp(frame[i], pattern(70u + i, i).data(), 70u + i), 0);
    }
    void const* none = nullptr;
    EXPECT_EQ(kos_eth_rx_take(&port, &none), -KOS_EAGAIN) << "all lent";
    EXPECT_FALSE(enet.receive(pattern(60u, 9u)));
    EXPECT_FALSE(wakes());

    for (uint32_t i : {2u, 0u, 3u})
    {
        ASSERT_EQ(kos_eth_rx_give(&port, frame[i]), 0);
    }
    for (uint32_t i = 0; i < 20u; i++)
    {
        ASSERT_TRUE(enet.receive(pattern(60u + i, i))) << "with one frame still lent, " << i;
        ASSERT_EQ(rx(), pattern(60u + i, i));
    }
    EXPECT_EQ(memcmp(frame[1], pattern(71u, 1u).data(), 71u), 0) << "the kept one is as it was";
    expect_no_buffer_twice(1u, 0u);
    ASSERT_EQ(kos_eth_rx_give(&port, frame[1]), 0);
    expect_no_buffer_twice(0u, 0u);

    EXPECT_EQ(kos_eth_rx_give(&port, frame[1]), -KOS_EINVAL) << "none is lent";
    ASSERT_TRUE(enet.receive(pattern(60u, 1u)));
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

TEST_F(EthEnet, frames_leave_whole_and_in_order_wrap_after_wrap_at_every_length)
{
    up();
    for (uint32_t len = KOS_ETH_FRAME_MIN; len <= KOS_ETH_FRAME_MAX; len++)
    {
        ASSERT_EQ(send(pattern(len, len)), static_cast<int32_t>(len));
        ASSERT_EQ(enet.transmit(), 1u);
        ASSERT_EQ(enet.wire.back(), pattern(len, len)) << len;
    }
    EXPECT_FALSE(wakes()) << "a sent frame wakes nobody who did not ask";
    std::vector<uint8_t> const long_one = pattern(KOS_ETH_FRAME_MAX + 1u, 1u);
    EXPECT_EQ(kos_eth_send(&port, long_one.data(), KOS_ETH_FRAME_MAX + 1u), -KOS_EMSGSIZE);
    EXPECT_EQ(kos_eth_send(&port, long_one.data(), KOS_ETH_FRAME_MIN - 1u), -KOS_EINVAL);
    EXPECT_EQ(enet.transmit(), 0u) << "neither was queued";
    EXPECT_EQ(port.tx_errors, 0u);
}

TEST_F(EthEnet, a_full_transmit_ring_refuses_and_tells_of_the_room)
{
    up();
    enet.wire.clear();
    for (uint32_t round = 0; round < 5u; round++)
    {
        for (uint32_t i = 0; i < 3u; i++)
        {
            ASSERT_EQ(send(pattern(60u + i, round)), static_cast<int32_t>(60u + i));
        }
        EXPECT_EQ(send(pattern(64u, round)), -KOS_EAGAIN);
        EXPECT_FALSE(wakes()) << "no room yet";
        EXPECT_EQ(enet.transmit(1u), 1u);
        EXPECT_TRUE(wakes());
        ASSERT_EQ(send(pattern(64u, round)), 64);
        EXPECT_FALSE(wakes()) << "a take that found room stops asking";
        EXPECT_EQ(enet.transmit(), 3u);
        EXPECT_FALSE(wakes());
        std::vector<Frame> const want
            = {pattern(60u, round), pattern(61u, round), pattern(62u, round), pattern(64u, round)};
        EXPECT_EQ(enet.wire, want);
        enet.wire.clear();
    }
}

TEST_F(EthEnet, rooms_leave_in_the_order_they_are_given_and_one_may_come_back_unsent)
{
    up();
    enet.wire.clear();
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
    EXPECT_EQ(enet.transmit(), 2u);
    EXPECT_EQ(enet.wire, (std::vector<Frame>{pattern(62u, 2u), pattern(60u, 0u)}));
    EXPECT_EQ(kos_eth_tx_give(&port, room[1], 60u), -KOS_EINVAL) << "none is lent";
    enet.wire.clear();
    std::vector<Frame> want;
    for (uint32_t i = 0; i < 9u; i++)
    {
        want.push_back(pattern(60u, i));
        ASSERT_EQ(send(want.back()), 60) << i;
        if (i % 3u == 2u)
        {
            EXPECT_EQ(enet.transmit(), 3u);
        }
    }
    EXPECT_EQ(enet.wire, want);
}

TEST_F(EthEnet, a_frame_the_controller_failed_to_send_is_counted_once)
{
    up();
    ASSERT_EQ(send(pattern(60u, 1u)), 60);
    EXPECT_EQ(enet.transmit(1u, BDX_TXE | 1u << 12), 1u);
    for (uint32_t i = 0; i < 2u; i++)
    {
        ASSERT_EQ(send(pattern(60u, 2u)), 60);
        enet.transmit();
    }
    EXPECT_EQ(port.tx_errors, 0u) << "its slot is not used again yet";
    void* room = nullptr;
    ASSERT_GT(kos_eth_tx_take(&port, &room), 0);
    EXPECT_EQ(port.tx_errors, 1u);
    ASSERT_EQ(kos_eth_tx_give(&port, room, 0u), 0);
    for (uint32_t i = 0; i < 9u; i++)
    {
        ASSERT_EQ(send(pattern(60u, 2u)), 60);
        enet.transmit();
    }
    EXPECT_EQ(port.tx_errors, 1u);
}

// A frame, or the end of one sent, comes at each point of a call that finds nothing: ahead of each access to a
// register, of each barrier, and after the return. The caller then has what came, or its wait returns.
TEST_F(EthEnet, no_wake_is_lost_wherever_the_event_falls)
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
            enet = Enet{};
            enet.memory(32768u);
            port = {};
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
                    ASSERT_TRUE(enet.receive(pattern(77u, 7u)));
                }
                else
                {
                    ASSERT_EQ(enet.transmit(1u), 1u);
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

TEST_F(EthEnet, a_program_that_gives_up_its_send_still_sleeps)
{
    up();
    for (uint32_t i = 0; i < 3u; i++)
    {
        ASSERT_EQ(send(pattern(60u, i)), 60);
    }
    ASSERT_EQ(send(pattern(60u, 3u)), -KOS_EAGAIN);
    ASSERT_EQ(enet.transmit(), 3u);
    uint32_t wakeups = 0;
    while (wakes())
    {
        wakeups++;
        ASSERT_LT(wakeups, 4u) << "the room it was told of wakes it again and again";
        EXPECT_EQ(rx(), Frame{});
    }
    EXPECT_GE(wakeups, 1u);
}

TEST_F(EthEnet, a_restart_for_another_speed_keeps_what_is_lent)
{
    for (uint32_t kept = 0; kept <= 4u; kept++)
    {
        SetUp();
        enet = Enet{};
        enet.memory(32768u);
        port = {};
        up();
        // Off slot 0 first.
        ASSERT_TRUE(enet.receive(pattern(60u, 1u)));
        ASSERT_EQ(rx(), pattern(60u, 1u));
        ASSERT_EQ(send(pattern(60u, 1u)), 60);
        enet.transmit();
        std::vector<void const*> frames(kept);
        for (uint32_t i = 0; i < kept; i++)
        {
            ASSERT_TRUE(enet.receive(pattern(90u + i, i)));
            ASSERT_EQ(kos_eth_rx_take(&port, &frames[i]), static_cast<int32_t>(90u + i));
        }
        if (kept < 4u)
        {
            ASSERT_TRUE(enet.receive(pattern(60u, 50u))); // not taken
        }
        uint32_t const rooms = std::min(kept, 3u);
        std::vector<void*> room(rooms);
        for (void*& r : room)
        {
            ASSERT_GT(kos_eth_tx_take(&port, &r), 0);
        }
        while (send(pattern(60u, 60u)) == 60)
        {
        }
        (void)wakes();

        enet.phy.link_up(HALF_10);
        struct kos_eth_link_state link = {};
        ASSERT_EQ(kos_eth_link(&port, &link), 0);
        ASSERT_EQ(link.mbps, 10u);
        EXPECT_TRUE(wakes()) << "a refused send has its room, and no frame sent will tell it";
        enet.wire.clear();
        EXPECT_EQ(rx(), Frame{}) << "what was not taken is lost";
        expect_no_buffer_twice(kept, rooms, room);
        for (uint32_t i = 0; i < kept; i++)
        {
            EXPECT_EQ(memcmp(frames[i], pattern(90u + i, i).data(), 90u + i), 0) << i;
            ASSERT_EQ(kos_eth_rx_give(&port, frames[i]), 0);
        }
        for (uint32_t i = 0; i < rooms; i++)
        {
            memcpy(room[i], pattern(100u + i, i).data(), 100u + i);
            ASSERT_EQ(kos_eth_tx_give(&port, room[i], 100u + i), 0);
        }
        expect_no_buffer_twice(0u, 0u);
        EXPECT_EQ(enet.transmit(), rooms);
        for (uint32_t i = 0; i < rooms; i++)
        {
            EXPECT_EQ(enet.wire[i], pattern(100u + i, i));
        }
        for (uint32_t i = 0; i < 9u; i++)
        {
            ASSERT_TRUE(enet.receive(pattern(60u + i, i)));
            ASSERT_EQ(rx(), pattern(60u + i, i));
            ASSERT_EQ(send(pattern(60u + i, i)), static_cast<int32_t>(60u + i));
            ASSERT_EQ(enet.transmit(), 1u);
            EXPECT_EQ(enet.wire.back(), pattern(60u + i, i));
        }
    }
}

TEST_F(EthEnet, coalescing_is_rounded_to_the_earlier_side_and_written_back)
{
    if (not kickos::enet::COALESCES)
    {
        struct kos_eth_config cfg = config();
        cfg.rx_count = 8u;
        cfg.coalesce = {9999u, 0u, 2u, 0u};
        up(cfg);
        for (uint32_t frames : {0u, 1u, 2u, 5u, 8u, 9u, 9999u})
        {
            struct kos_eth_coalesce set = {frames, 0u, frames, 0u};
            ASSERT_EQ(kos_eth_coalesce_set(&port, &set), 0);
            uint32_t want = std::min(frames, 8u);
            if (frames == 1u)
            {
                want = 0u;
            }
            EXPECT_EQ(set.rx_frames, want) << frames;
            EXPECT_EQ(set.tx_frames, 0u) << "a sent frame is told alone";
            EXPECT_TRUE(wakes()) << "a change raises the bit";
            for (struct kos_eth_coalesce timed : {kos_eth_coalesce{4u, 1u, 0u, 0u}, kos_eth_coalesce{4u, 0u, 0u, 1u}})
            {
                EXPECT_EQ(kos_eth_coalesce_set(&port, &timed), -KOS_ENOTSUP);
                struct kos_eth_coalesce got = {};
                ASSERT_EQ(kos_eth_coalesce_get(&port, &got), 0);
                EXPECT_EQ(memcmp(&got, &set, sizeof(got)), 0) << "and nothing changed";
                EXPECT_FALSE(wakes());
            }
        }
        ASSERT_EQ(kos_eth_close(&port), 0);
        cfg.coalesce = {0u, 100u, 0u, 0u};
        EXPECT_EQ(open(cfg), -KOS_ENOTSUP);
        EXPECT_EQ(port.regs, 0u);
        EXPECT_FALSE(enet.on);
        return;
    }
    // 64 clocks are 0.24 us at this clock, and 65535 steps 15.7 ms. The rings are 200 and 300 frames deep.
    struct Case
    {
        uint32_t frames;
        uint32_t usecs;
        uint32_t is_frames;
        uint32_t is_usecs;
        uint32_t ticks;
    };
    Case const cases[] = {
        {0u, 0u, 0u, 0u, 0u},           {1u, 0u, 0u, 0u, 0u},           {1u, 500u, 0u, 0u, 0u},
        {8u, 100u, 8u, 100u, 416u},     {8u, 0u, 8u, 15729u, 65535u},   {0u, 100u, 200u, 100u, 416u},
        {9999u, 100u, 200u, 100u, 416u}, {8u, 1u, 8u, 1u, 4u},          {8u, 4000000000u, 8u, 15729u, 65535u},
    };
    struct kos_eth_config cfg = config();
    cfg.rx_count = 200u;
    cfg.tx_count = 300u;
    enet.memory(1u << 20);
    up(cfg);
    for (Case const& c : cases)
    {
        struct kos_eth_coalesce set = {c.frames, c.usecs, 0u, 0u};
        ASSERT_EQ(kos_eth_coalesce_set(&port, &set), 0);
        EXPECT_EQ(set.rx_frames, c.is_frames) << c.frames << " " << c.usecs;
        EXPECT_EQ(set.rx_usecs, c.is_usecs) << c.frames << " " << c.usecs;
        EXPECT_EQ(set.tx_frames, 0u);
        EXPECT_EQ(enet.reg[0xF0], 0u) << "the other direction is off";
        uint32_t want = 0u;
        if (c.ticks != 0u)
        {
            want = 3u << 30 | c.is_frames << 20 | c.ticks;
        }
        EXPECT_EQ(enet.reg[0x100], want) << c.frames << " " << c.usecs;
        struct kos_eth_coalesce const once = set;
        ASSERT_EQ(kos_eth_coalesce_set(&port, &set), 0);
        EXPECT_EQ(set.rx_usecs, once.rx_usecs) << "what it answers is a setting it has";
        EXPECT_EQ(enet.reg[0x100], want);
        struct kos_eth_coalesce got = {};
        ASSERT_EQ(kos_eth_coalesce_get(&port, &got), 0);
        EXPECT_EQ(memcmp(&got, &set, sizeof(got)), 0);
        EXPECT_TRUE(wakes()) << "a change raises the bit";
        EXPECT_FALSE(wakes());
    }
    struct kos_eth_coalesce both = {4u, 50u, 9999u, 70u};
    ASSERT_EQ(kos_eth_coalesce_set(&port, &both), 0);
    EXPECT_EQ(both.tx_frames, 255u) << "the field's largest";
    EXPECT_EQ(enet.reg[0xF0], 3u << 30 | 255u << 20 | 291u);
    EXPECT_EQ(enet.reg[0x100], 3u << 30 | 4u << 20 | 208u);
    ASSERT_EQ(kos_eth_close(&port), 0);

    g_clock_hz = 25000000u; // a step of 2.56 us
    cfg.coalesce = {8u, 2u, 8u, 10u};
    ASSERT_EQ(kos_eth_open(&port, "/dev/eth0", &cfg), 0);
    EXPECT_EQ(cfg.coalesce.rx_frames, 0u) << "less than a step is no coalescing";
    EXPECT_EQ(cfg.coalesce.rx_usecs, 0u);
    EXPECT_EQ(cfg.coalesce.tx_usecs, 8u);
    EXPECT_EQ(enet.reg[0xF0], 3u << 30 | 8u << 20 | 3u);
    EXPECT_EQ(enet.reg[0x44], 4u << 1) << "MDC at 2.5 MHz";
}

// The promise of a count, where the INT bit of a slot is all there is to count with. A program does what it likes
// with its frames: it keeps some, and gives them back in any order, ahead of the call that finds nothing and after.
// From that call on, the line is up after the count of frames, or once no buffer is left if that comes first.
TEST_F(EthEnet, a_count_of_frames_is_kept_whatever_the_program_does_with_them)
{
    if (kickos::enet::COALESCES)
    {
        return;
    }
    std::minstd_rand dice(45u);
    for (uint32_t depth : {1u, 2u, 3u, 5u, 8u})
    {
        for (uint32_t frames = 0u; frames <= depth; frames++)
        {
            SetUp();
            enet = Enet{};
            enet.memory(32768u);
            port = {};
            struct kos_eth_config cfg = config();
            cfg.rx_count = static_cast<uint16_t>(depth);
            cfg.coalesce.rx_frames = frames;
            up(cfg);
            std::deque<uint32_t> came;
            std::vector<void const*> kept;
            uint32_t seed = 0u;
            auto const comes = [&]() {
                if (not enet.receive(pattern(60u + seed % 100u, seed)))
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
                ASSERT_FALSE(enet.line());

                uint32_t const buffers = depth - static_cast<uint32_t>(kept.size());
                uint32_t const due = std::min(std::max(frames, 1u), buffers);
                for (uint32_t i = 0; i < due and not enet.line(); i++)
                {
                    ASSERT_TRUE(comes()) << "a buffer the controller was not given";
                }
                if (due != 0u)
                {
                    ASSERT_TRUE(enet.line()) << "depth " << depth << ", count " << frames << ", " << buffers
                                             << " buffers, round " << round;
                }
            }
        }
    }
}

TEST_F(EthEnet, a_count_of_frames_saves_the_interrupts_it_is_for)
{
    if (kickos::enet::COALESCES)
    {
        return;
    }
    for (uint32_t frames : {0u, 2u, 3u, 4u, 8u})
    {
        SetUp();
        enet = Enet{};
        enet.memory(32768u);
        port = {};
        struct kos_eth_config cfg = config();
        cfg.rx_count = 8u;
        cfg.coalesce.rx_frames = frames;
        up(cfg);
        uint32_t wakeups = 0u;
        for (uint32_t i = 0; i < 240u; i++)
        {
            ASSERT_TRUE(enet.receive(pattern(60u, i)));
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
TEST_F(EthEnet, a_smaller_count_holds_from_the_next_frame_on_and_loses_none)
{
    if (kickos::enet::COALESCES)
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
                enet = Enet{};
                enet.memory(32768u);
                port = {};
                struct kos_eth_config cfg = config();
                cfg.rx_count = 8u;
                cfg.coalesce.rx_frames = 8u;
                up(cfg);
                // Off slot 0 first, with a slot not armed yet.
                std::vector<void const*> frames(3u);
                for (uint32_t i = 0; i < 3u; i++)
                {
                    ASSERT_TRUE(enet.receive(pattern(80u + i, i)));
                    ASSERT_EQ(kos_eth_rx_take(&port, &frames[i]), static_cast<int32_t>(80u + i));
                }
                for (uint32_t i = kept; i < 3u; i++)
                {
                    ASSERT_EQ(kos_eth_rx_give(&port, frames[i]), 0);
                }
                for (uint32_t i = 0; i < 2u; i++)
                {
                    ASSERT_EQ(send(pattern(60u, i)), 60);
                    ASSERT_EQ(enet.transmit(), 1u);
                }
                for (uint32_t i = 0; i < untaken; i++)
                {
                    ASSERT_TRUE(enet.receive(pattern(100u + i, i)));
                }
                for (uint32_t i = 0; i < unsent; i++)
                {
                    ASSERT_EQ(send(pattern(120u + i, i)), static_cast<int32_t>(120u + i));
                }
                enet.wire.clear();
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
                    ASSERT_TRUE(enet.receive(pattern(60u + i, i)));
                    ASSERT_TRUE(wakes()) << "each frame interrupts from now on";
                    ASSERT_EQ(rx(), pattern(60u + i, i));
                    ASSERT_EQ(rx(), Frame{});
                }
                ASSERT_EQ(enet.transmit(), unsent);
                for (uint32_t i = 0; i < unsent; i++)
                {
                    EXPECT_EQ(enet.wire[i], pattern(120u + i, i));
                }
                for (uint32_t i = 0; i < 7u; i++)
                {
                    ASSERT_EQ(send(pattern(60u + i, i)), static_cast<int32_t>(60u + i));
                    ASSERT_EQ(enet.transmit(), 1u);
                    EXPECT_EQ(enet.wire.back(), pattern(60u + i, i));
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

TEST_F(EthEnet, the_coalescing_of_a_direction_goes_off_while_its_limits_change)
{
    if (not kickos::enet::COALESCES)
    {
        return;
    }
    up();
    struct kos_eth_coalesce set = {2u, 100u, 0u, 0u};
    ASSERT_EQ(kos_eth_coalesce_set(&port, &set), 0);
    std::vector<uint32_t> seen;
    struct kos_eth_coalesce again = {3u, 200u, 0u, 0u};
    uint32_t const before = g_step;
    // RXIC as it stands ahead of each of the first four accesses, past the one that looks for a bus error.
    for (uint32_t i = 0; i < 4u; i++)
    {
        ASSERT_EQ(kos_eth_coalesce_set(&port, &set), 0);
        g_plant = g_step + 1u + i;
        g_planted = [&]() { seen.push_back(enet.reg[0x100]); };
        ASSERT_EQ(kos_eth_coalesce_set(&port, &again), 0);
    }
    EXPECT_GT(g_step, before);
    uint32_t const enabled = 1u << 31;
    ASSERT_EQ(seen.size(), 4u);
    EXPECT_NE(seen[0] & enabled, 0u);
    EXPECT_EQ(seen[1] & enabled, 0u);
    EXPECT_EQ(seen[2] & enabled, 0u) << "with the new limits in";
    EXPECT_EQ(seen[2] | enabled, seen[3]);
}

TEST_F(EthEnet, every_refusal_of_open_has_its_code_and_leaves_nothing)
{
    struct Refusal
    {
        char const* what;
        int32_t rc;
        std::function<void(struct kos_eth_config&)> plant;
        char const* name = "/dev/eth0";
    };
    Refusal const refusals[] = {
        {"no notification", -KOS_EINVAL, [](struct kos_eth_config& c) { c.notify = KOS_CAP_NONE; }},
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
        {"no PHY", -KOS_ENXIO, [](struct kos_eth_config&) { g_enet->phy.present = false; }},
        {"an MDIO that never ends", -KOS_EIO, [](struct kos_eth_config&) { g_enet->mdio_dead = true; }},
        {"a block that takes no store", -KOS_EIO, [](struct kos_eth_config&) { g_enet->deaf = true; }},
        {"a block that is not turned on", -KOS_ENOTSUP, [](struct kos_eth_config&) { g_enable_rc = -KOS_ENOTSUP; }},
        {"a block with no known clock", -KOS_ENOTSUP, [](struct kos_eth_config&) { g_clock_hz = 0u; }},
    };
    for (Refusal const& r : refusals)
    {
        SetUp();
        enet = Enet{};
        enet.memory(32768u);
        struct kos_eth_config cfg = config();
        r.plant(cfg);
        port.regs = 1u;
        EXPECT_EQ(kos_eth_open(&port, r.name, &cfg), r.rc) << r.what;
        EXPECT_EQ(port.regs, 0u) << r.what << " leaves the handle closed";
        EXPECT_FALSE(enet.on) << r.what << " leaves the block off";
        EXPECT_FALSE(enet.enabled()) << r.what;
        EXPECT_EQ(g_closed.size(), g_minted) << r.what << " leaves a capability behind";
    }
    SetUp();
    struct kos_eth_config cfg = config();
    EXPECT_EQ(kos_eth_open(nullptr, "/dev/eth0", &cfg), -KOS_EINVAL);
    EXPECT_EQ(kos_eth_open(&port, nullptr, &cfg), -KOS_EINVAL);
    EXPECT_EQ(kos_eth_open(&port, "/dev/eth0", nullptr), -KOS_EINVAL);
}

TEST_F(EthEnet, an_all_zero_address_takes_the_one_the_block_holds)
{
    enet.reg[0xE4] = 0x52540012u;
    enet.reg[0xE8] = 0x345A8808u;
    struct kos_eth_config cfg = config();
    memset(cfg.mac, 0, sizeof(cfg.mac));
    ASSERT_EQ(open(cfg), 0);
    uint8_t mac[6] = {};
    ASSERT_EQ(kos_eth_mac(&port, mac), 0);
    uint8_t const want[] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x5A};
    EXPECT_EQ(memcmp(mac, want, 6u), 0);
    EXPECT_EQ(enet.reg[0xE4], 0x52540012u) << "past the reset";
    EXPECT_EQ(enet.reg[0xE8] >> 16, 0x345Au);
    ASSERT_EQ(kos_eth_close(&port), 0);
    enet.phy.present = false;
    ASSERT_EQ(open(cfg), -KOS_ENXIO);
    enet.phy.present = true;
    ASSERT_EQ(open(cfg), 0) << "neither a close nor a refused open loses it";
    ASSERT_EQ(kos_eth_mac(&port, mac), 0);
    EXPECT_EQ(memcmp(mac, want, 6u), 0);
}

TEST_F(EthEnet, promiscuous_and_the_two_loopbacks_reach_the_registers)
{
    struct kos_eth_config cfg = config();
    cfg.loopback = KOS_ETH_LOOP_MAC;
    cfg.promiscuous = 1u;
    enet.phy.present = false; // not even asked
    EXPECT_EQ(open(cfg), -KOS_ENOTSUP) << "RMII has no MII clock for the MAC to loop by";
    EXPECT_FALSE(enet.on);
    ASSERT_EQ(open(cfg, "/dev/eth3"), 0);
    EXPECT_EQ(enet.reg[0x84], 1522u << 16 | 1u << 3 | 1u << 2 | 1u << 0) << "PROM, MII_MODE and LOOP";
    struct kos_eth_link_state link = {};
    ASSERT_EQ(kos_eth_link(&port, &link), 0);
    EXPECT_EQ(link.up, 1u);
    EXPECT_EQ(link.mbps, 100u);
    ASSERT_EQ(send(pattern(60u, 1u)), 60);
    EXPECT_EQ(enet.transmit(), 1u);
    ASSERT_EQ(kos_eth_close(&port), 0);

    enet.phy.present = true;
    cfg.loopback = KOS_ETH_LOOP_PHY;
    cfg.promiscuous = 0u;
    ASSERT_EQ(open(cfg), 0);
    EXPECT_EQ(enet.phy.reg[0], 0x6100u);
    EXPECT_EQ(enet.reg[0x84], 1522u << 16 | 1u << 8 | 1u << 2) << "RMII, as the board wires it";
    EXPECT_TRUE(enet.enabled());
}

TEST_F(EthEnet, a_bus_error_wakes_and_is_told_by_both_directions)
{
    up();
    for (uint32_t i = 0; i < 3u; i++)
    {
        ASSERT_EQ(send(pattern(60u, i)), 60);
    }
    enet.reg[0x04] |= EBERR;
    enet.reg[0x24] &= ~2u;
    EXPECT_TRUE(wakes());
    uint8_t buf[60];
    EXPECT_EQ(kos_eth_receive(&port, buf, sizeof(buf)), -KOS_EIO);
    EXPECT_EQ(send(pattern(60u, 1u)), -KOS_EIO);
    EXPECT_EQ(kos_eth_receive(&port, buf, sizeof(buf)), -KOS_EIO) << "until it is opened again";
    ASSERT_EQ(kos_eth_close(&port), 0);
    up();
    ASSERT_TRUE(enet.receive(pattern(60u, 4u)));
    EXPECT_EQ(rx(), pattern(60u, 4u));
}

TEST_F(EthEnet, a_bus_error_is_told_to_a_sender_while_there_is_room)
{
    up();
    enet.reg[0x04] |= EBERR;
    enet.reg[0x24] &= ~2u;
    EXPECT_EQ(send(pattern(60u, 1u)), -KOS_EIO);
    EXPECT_EQ(port.tx.lent, 0u);
}

TEST_F(EthEnet, a_bus_error_outlives_a_new_speed_and_a_smaller_count)
{
    struct kos_eth_config cfg = config();
    cfg.coalesce.rx_frames = 4u;
    up(cfg);
    enet.reg[0x04] |= EBERR;
    enet.reg[0x24] &= ~2u;
    struct kos_eth_coalesce off = {};
    EXPECT_EQ(kos_eth_coalesce_set(&port, &off), -KOS_EIO);
    enet.phy.link_up(HALF_10);
    struct kos_eth_link_state link = {};
    EXPECT_EQ(kos_eth_link(&port, &link), -KOS_EIO);
    EXPECT_FALSE(enet.enabled()) << "only an open starts it again";
    EXPECT_EQ(send(pattern(60u, 1u)), -KOS_EIO);
}

TEST_F(EthEnet, a_send_refused_for_a_link_gone_down_leaves_the_line_low)
{
    up();
    for (uint32_t i = 0; i < 3u; i++)
    {
        ASSERT_EQ(send(pattern(60u, i)), 60);
    }
    ASSERT_EQ(send(pattern(60u, 9u)), -KOS_EAGAIN);
    enet.phy.link_down();
    struct kos_eth_link_state link = {};
    ASSERT_EQ(kos_eth_link(&port, &link), 0);
    ASSERT_EQ(enet.transmit(), 3u) << "the controller runs on";
    ASSERT_EQ(send(pattern(60u, 9u)), -KOS_ENETDOWN);
    EXPECT_FALSE(enet.line()) << "a program that only sends would never sleep again";
}

TEST_F(EthEnet, a_reset_that_takes_its_time_loses_nothing_stored_after_it)
{
    enet.reset_takes = 5u;
    enet.reg[0xE4] = 0x52540012u;
    enet.reg[0xE8] = 0x345A8808u;
    struct kos_eth_config cfg = config();
    memset(cfg.mac, 0, sizeof(cfg.mac));
    ASSERT_EQ(open(cfg), 0);
    EXPECT_EQ(enet.reg[0x188], 1536u);
    EXPECT_EQ(enet.reg[0xE4], 0x52540012u);
    ASSERT_EQ(kos_eth_close(&port), 0);
    EXPECT_EQ(enet.reset_left, 0u) << "the close returned with the reset under way";
    enet.reset_takes = ~0u;
    EXPECT_EQ(open(), -KOS_EIO) << "one that never ends";
}

TEST_F(EthEnet, rings_of_one_frame_move_them_all)
{
    struct kos_eth_config cfg = config();
    cfg.rx_count = 1u;
    cfg.tx_count = 1u;
    up(cfg);
    for (uint32_t i = 0; i < 5u; i++)
    {
        ASSERT_TRUE(enet.receive(pattern(60u + i, i)));
        ASSERT_FALSE(enet.receive(pattern(60u, 99u))) << "no second buffer";
        void const* frame = nullptr;
        ASSERT_EQ(kos_eth_rx_take(&port, &frame), static_cast<int32_t>(60u + i));
        EXPECT_EQ(kos_eth_rx_take(&port, &frame), -KOS_EAGAIN);
        ASSERT_EQ(kos_eth_rx_give(&port, frame), 0);
        ASSERT_EQ(send(pattern(60u + i, i)), static_cast<int32_t>(60u + i));
        EXPECT_EQ(send(pattern(60u, 99u)), -KOS_EAGAIN);
        ASSERT_EQ(enet.transmit(), 1u);
        EXPECT_EQ(enet.wire.back(), pattern(60u + i, i));
        EXPECT_TRUE(wakes()) << "of the room";
    }
}

TEST_F(EthEnet, a_phy_that_goes_is_told_and_the_port_runs_on)
{
    up();
    struct kos_eth_link_state link = {1u, 1u, 100u};
    enet.phy.present = false;
    EXPECT_EQ(kos_eth_link(&port, &link), -KOS_ENXIO);
    enet.mdio_dead = true;
    EXPECT_EQ(kos_eth_link(&port, &link), -KOS_EIO);
    EXPECT_EQ(link.up, 1u) << "nothing was written";
    EXPECT_EQ(send(pattern(60u, 1u)), 60);
}

TEST_F(EthEnet, a_thread_off_the_core_past_the_bound_still_finds_its_mdio_access_done)
{
    up();
    enet.mdio_dead = true;
    // The first reading of the clock starts the bound. The second comes after a look that found nothing.
    g_off_core = [&]() {
        g_off_core = [&]() {
            g_now += 5000000;
            enet.reg[0x40] = 0xFFFFu; // nobody there, which is an answer
            enet.reg[0x04] |= MII;
        };
    };
    struct kos_eth_link_state link = {};
    EXPECT_EQ(kos_eth_link(&port, &link), -KOS_ENXIO);
}

TEST_F(EthEnet, the_close_stops_the_controller_before_it_returns)
{
    up();
    ASSERT_EQ(send(pattern(60u, 1u)), 60);
    ASSERT_TRUE(enet.receive(pattern(60u, 2u)));
    g_disable_rc = -KOS_EIO;
    EXPECT_EQ(kos_eth_close(&port), -KOS_EIO);
    EXPECT_NE(port.regs, 0u) << "still open, for another try";
    EXPECT_FALSE(enet.enabled());
    EXPECT_FALSE(enet.line());
    std::vector<uint64_t> const memory = enet.storage;
    EXPECT_FALSE(enet.receive(pattern(60u, 3u)));
    EXPECT_EQ(enet.transmit(), 0u);
    EXPECT_EQ(enet.storage, memory);
    g_disable_rc = 0;
    EXPECT_EQ(kos_eth_close(&port), 0);
    EXPECT_EQ(port.regs, 0u);
    EXPECT_FALSE(enet.on);
    EXPECT_EQ(g_closed, std::vector<kos_cap_t>{BIT_CAP});

    EXPECT_EQ(kos_eth_close(&port), 0) << "idempotent";
    EXPECT_EQ(kos_eth_close(nullptr), -KOS_EINVAL);
}

TEST_F(EthEnet, a_closed_handle_and_a_null_argument_are_refused_by_every_call)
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
