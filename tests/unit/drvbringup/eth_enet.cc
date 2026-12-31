// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The Ethernet class over the ENET engine (system/driver/enet/eth_enet.cc), over a model of the block
// (enet/enet_model.h): the cases of every engine (eth_port_cases.h), then its own. It is built with
// the facts of each chip that has it: the i.MX 8M Plus's, the RT1062's, which has no gigabit, and the K64F's, which has
// no coalescing register either.

#include "enet/enet_model.h"

using namespace kickos::test::enet;
using Mac = Enet;

#include "eth_port_cases.h"

namespace
{
    class EthEnet : public EthPort
    {
    protected:
        void SetUp() override
        {
            EthPort::SetUp();
            mac.reg[0x120] = 0x12345678u; // what a last user left in a hash table
        }
    };
}

TEST_F(EthEnet, the_open_stops_the_block_takes_its_memory_and_leaves_it_ready_for_the_link)
{
    mac.on = true;
    mac.reg[0x24] = 2u; // the driver before died with it running
    ASSERT_EQ(open(), 0);
    EXPECT_TRUE(g_dma_stopped);
    // 4 and 3 descriptors of 32 bytes, each ring on a boundary of the chip's, and 7 buffers.
    uint32_t const align = kickos::enet::DMA_ALIGN;
    uint32_t const rings = (4u * 32u + align - 1u) / align * align + (3u * 32u + align - 1u) / align * align;
    EXPECT_EQ(g_dma_asked, rings + 7u * 1536u);
    EXPECT_EQ(g_muxed, (std::vector<kos_pin_t>{7u, 9u}));
    EXPECT_EQ(mac.reg[0x1B0], 1536u) << "no frame spans two buffers";
    EXPECT_EQ(mac.reg[0xE4], 0x02112233u);
    EXPECT_EQ(mac.reg[0xE8], 0x44550000u);
    EXPECT_EQ(mac.reg[0x118], 0u);
    EXPECT_EQ(mac.reg[0x120], ~0u) << "every group";
    EXPECT_EQ(mac.reg[0x124], ~0u);
    EXPECT_EQ(mac.reg[0x44], 2u << 8 | 53u << 1) << "2.47 MHz, and 3 clocks of 3.75 ns of hold";
    EXPECT_FALSE(mac.enabled()) << "nothing moves ahead of the link";
    EXPECT_TRUE(wakes()) << "the open raises the bit";
    EXPECT_FALSE(wakes());
    EXPECT_EQ(rx(), Frame{});
    EXPECT_EQ(send(pattern(60u, 1u)), -KOS_ENETDOWN);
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
    mac.phy.link_up(HALF_10);
    mac.phy.reg[1] = static_cast<uint16_t>(mac.phy.reg[1] & ~(1u << 5));
    ASSERT_EQ(kos_eth_link(&port, &link), 0);
    EXPECT_EQ(link.up, 0u) << "the negotiation is not over";
    for (Case const& c : cases)
    {
        mac.phy.link_up(c.partner);
        ASSERT_EQ(kos_eth_link(&port, &link), 0);
        EXPECT_EQ(link.up, 1u);
        EXPECT_EQ(link.mbps, c.mbps);
        EXPECT_EQ(link.full_duplex, c.full);
        EXPECT_EQ(mac.reg[0x84], c.rcr);
        EXPECT_EQ(mac.reg[0xC4], c.tcr);
        EXPECT_EQ(mac.reg[0x180], Enet::DEVICE) << "at each start";
        EXPECT_EQ(mac.reg[0x184] % kickos::enet::DMA_ALIGN, 0u);
        EXPECT_EQ(mac.reg[0x188], 1536u);
        EXPECT_EQ(mac.reg[0x24], kickos::enet::ECR_FIXED | 1u << 8 | 1u << 4 | 1u << 1);
        EXPECT_TRUE(mac.rx_ready());
    }
    uint32_t const starts = mac.starts;
    EXPECT_EQ(starts, 4u);
    ASSERT_EQ(kos_eth_link(&port, &link), 0);
    EXPECT_EQ(mac.starts, starts) << "nothing changed";

    mac.phy.link_down();
    ASSERT_EQ(kos_eth_link(&port, &link), 0);
    EXPECT_EQ(link.up, 0u);
    EXPECT_EQ(send(pattern(60u, 1u)), -KOS_ENETDOWN);
    mac.phy.link_up(HALF_10);
    ASSERT_EQ(kos_eth_link(&port, &link), 0);
    EXPECT_EQ(mac.starts, starts) << "back as it was";
    EXPECT_EQ(send(pattern(60u, 1u)), 60);
}

TEST_F(EthEnet, gigabit_is_offered_and_run_where_the_controller_and_the_wiring_have_it)
{
    if (not kickos::enet::GIGABIT)
    {
        EXPECT_EQ(open(config(), "/dev/eth1"), -KOS_ENOTSUP) << "no RGMII";
        EXPECT_FALSE(mac.on);
        return;
    }
    ASSERT_EQ(open(config(), "/dev/eth1"), 0);
    mac.phy.link_up(FULL_100 | HALF_100, 1u << 11);
    EXPECT_EQ(mac.phy.reg[9], 0x0600u) << "full duplex alone";
    struct kos_eth_link_state link = {};
    ASSERT_EQ(kos_eth_link(&port, &link), 0);
    EXPECT_EQ(link.mbps, 1000u);
    EXPECT_EQ(link.full_duplex, 1u);
    EXPECT_NE(mac.reg[0x24] & 1u << 5, 0u) << "SPEED";
    EXPECT_EQ(mac.reg[0x84], 1522u << 16 | 1u << 6 | 1u << 2) << "RGMII_EN";
    mac.phy.link_up(FULL_100 | HALF_100, 1u << 10);
    ASSERT_EQ(kos_eth_link(&port, &link), 0);
    EXPECT_EQ(link.mbps, 100u) << "the other end has half duplex gigabit alone";
    EXPECT_EQ(mac.reg[0x24] & 1u << 5, 0u);
}

TEST_F(EthEnet, the_ports_whose_device_the_task_holds_are_named_in_order)
{
    char const* const held[] = {"/dev/eth0", "/dev/eth1", "/dev/eth3", "/dev/eth4"};
    for (uint32_t i = 0u; i < 4u; i++)
    {
        EXPECT_STREQ(kos_eth_name(i), held[i]);
    }
    EXPECT_EQ(kos_eth_name(4u), nullptr);
    EXPECT_EQ(kos_eth_name(UINT32_MAX), nullptr);

    kickos::test::g_window.granted = "/raw/enet2";
    EXPECT_STREQ(kos_eth_name(0u), "/dev/eth2");
    EXPECT_EQ(kos_eth_name(1u), nullptr);

    kickos::test::g_window = {};
    EXPECT_EQ(kos_eth_name(0u), nullptr);
}

TEST_F(EthEnet, a_restart_for_another_speed_keeps_what_is_lent)
{
    for (uint32_t kept = 0; kept <= 4u; kept++)
    {
        SetUp();
        up();
        // Off slot 0 first.
        ASSERT_TRUE(mac.receive(pattern(60u, 1u)));
        ASSERT_EQ(rx(), pattern(60u, 1u));
        ASSERT_EQ(send(pattern(60u, 1u)), 60);
        mac.transmit();
        std::vector<void const*> frames(kept);
        for (uint32_t i = 0; i < kept; i++)
        {
            ASSERT_TRUE(mac.receive(pattern(90u + i, i)));
            ASSERT_EQ(kos_eth_rx_take(&port, &frames[i]), static_cast<int32_t>(90u + i));
        }
        if (kept < 4u)
        {
            ASSERT_TRUE(mac.receive(pattern(60u, 50u))); // not taken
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

        mac.phy.link_up(HALF_10);
        struct kos_eth_link_state link = {};
        ASSERT_EQ(kos_eth_link(&port, &link), 0);
        ASSERT_EQ(link.mbps, 10u);
        EXPECT_TRUE(wakes()) << "a refused send has its room, and no frame sent will tell it";
        mac.wire.clear();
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
        EXPECT_EQ(mac.transmit(), rooms);
        for (uint32_t i = 0; i < rooms; i++)
        {
            EXPECT_EQ(mac.wire[i], pattern(100u + i, i));
        }
        for (uint32_t i = 0; i < 9u; i++)
        {
            ASSERT_TRUE(mac.receive(pattern(60u + i, i)));
            ASSERT_EQ(rx(), pattern(60u + i, i));
            ASSERT_EQ(send(pattern(60u + i, i)), static_cast<int32_t>(60u + i));
            ASSERT_EQ(mac.transmit(), 1u);
            EXPECT_EQ(mac.wire.back(), pattern(60u + i, i));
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
        EXPECT_FALSE(mac.on);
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
    mac.memory(1u << 20);
    up(cfg);
    for (Case const& c : cases)
    {
        struct kos_eth_coalesce set = {c.frames, c.usecs, 0u, 0u};
        ASSERT_EQ(kos_eth_coalesce_set(&port, &set), 0);
        EXPECT_EQ(set.rx_frames, c.is_frames) << c.frames << " " << c.usecs;
        EXPECT_EQ(set.rx_usecs, c.is_usecs) << c.frames << " " << c.usecs;
        EXPECT_EQ(set.tx_frames, 0u);
        EXPECT_EQ(mac.reg[0xF0], 0u) << "the other direction is off";
        uint32_t want = 0u;
        if (c.ticks != 0u)
        {
            want = 3u << 30 | c.is_frames << 20 | c.ticks;
        }
        EXPECT_EQ(mac.reg[0x100], want) << c.frames << " " << c.usecs;
        struct kos_eth_coalesce const once = set;
        ASSERT_EQ(kos_eth_coalesce_set(&port, &set), 0);
        EXPECT_EQ(set.rx_usecs, once.rx_usecs) << "what it answers is a setting it has";
        EXPECT_EQ(mac.reg[0x100], want);
        struct kos_eth_coalesce got = {};
        ASSERT_EQ(kos_eth_coalesce_get(&port, &got), 0);
        EXPECT_EQ(memcmp(&got, &set, sizeof(got)), 0);
        EXPECT_TRUE(wakes()) << "a change raises the bit";
        EXPECT_FALSE(wakes());
    }
    struct kos_eth_coalesce both = {4u, 50u, 9999u, 70u};
    ASSERT_EQ(kos_eth_coalesce_set(&port, &both), 0);
    EXPECT_EQ(both.tx_frames, 255u) << "the field's largest";
    EXPECT_EQ(mac.reg[0xF0], 3u << 30 | 255u << 20 | 291u);
    EXPECT_EQ(mac.reg[0x100], 3u << 30 | 4u << 20 | 208u);
    ASSERT_EQ(kos_eth_close(&port), 0);

    g_clock_hz = 25000000u; // a step of 2.56 us
    cfg.coalesce = {8u, 2u, 8u, 10u};
    ASSERT_EQ(kos_eth_open(&port, "/dev/eth0", &cfg), 0);
    EXPECT_EQ(cfg.coalesce.rx_frames, 0u) << "less than a step is no coalescing";
    EXPECT_EQ(cfg.coalesce.rx_usecs, 0u);
    EXPECT_EQ(cfg.coalesce.tx_usecs, 8u);
    EXPECT_EQ(mac.reg[0xF0], 3u << 30 | 8u << 20 | 3u);
    EXPECT_EQ(mac.reg[0x44], 4u << 1) << "MDC at 2.5 MHz";
    ASSERT_EQ(kos_eth_close(&port), 0);

    g_clock_hz = 132000000u; // the RT1062's as its boot ROM leaves it: a step of 0.48 us
    cfg.coalesce = {0u, 100u, 4u, 0u};
    ASSERT_EQ(kos_eth_open(&port, "/dev/eth0", &cfg), 0);
    EXPECT_EQ(cfg.coalesce.rx_usecs, 100u);
    EXPECT_EQ(cfg.coalesce.tx_usecs, 31775u);
    EXPECT_EQ(mac.reg[0x100], 3u << 30 | 200u << 20 | 206u);
    EXPECT_EQ(mac.reg[0xF0], 3u << 30 | 4u << 20 | 65535u);
    EXPECT_EQ(mac.reg[0x44], 1u << 8 | 26u << 1) << "2.44 MHz, and 2 clocks of 7.6 ns of hold";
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
        g_planted = [&]() { seen.push_back(mac.reg[0x100]); };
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

TEST_F(EthEnet, promiscuous_and_the_two_loopbacks_reach_the_registers)
{
    struct kos_eth_config cfg = config();
    cfg.loopback = KOS_ETH_LOOP_MAC;
    cfg.promiscuous = 1u;
    mac.phy.present = false; // not even asked
    EXPECT_EQ(open(cfg), -KOS_ENOTSUP) << "RMII has no MII clock for the MAC to loop by";
    EXPECT_FALSE(mac.on);
    ASSERT_EQ(open(cfg, "/dev/eth3"), 0);
    EXPECT_EQ(mac.reg[0x84], 1522u << 16 | 1u << 3 | 1u << 2 | 1u << 0) << "PROM, MII_MODE and LOOP";
    struct kos_eth_link_state link = {};
    ASSERT_EQ(kos_eth_link(&port, &link), 0);
    EXPECT_EQ(link.up, 1u);
    EXPECT_EQ(link.mbps, 100u);
    ASSERT_EQ(send(pattern(60u, 1u)), 60);
    EXPECT_EQ(mac.transmit(), 1u);
    ASSERT_EQ(kos_eth_close(&port), 0);

    mac.phy.present = true;
    cfg.loopback = KOS_ETH_LOOP_PHY;
    cfg.promiscuous = 0u;
    ASSERT_EQ(open(cfg), 0);
    EXPECT_EQ(mac.phy.reg[0], 0x6100u);
    EXPECT_EQ(mac.reg[0x84], 1522u << 16 | 1u << 8 | 1u << 2) << "RMII, as the board wires it";
    EXPECT_TRUE(mac.enabled());
}

TEST_F(EthEnet, a_reset_that_takes_its_time_loses_nothing_stored_after_it)
{
    mac.reset_takes = 5u;
    mac.reg[0xE4] = 0x52540012u;
    mac.reg[0xE8] = 0x345A8808u;
    struct kos_eth_config cfg = config();
    memset(cfg.mac, 0, sizeof(cfg.mac));
    ASSERT_EQ(open(cfg), 0);
    EXPECT_EQ(mac.reg[0x188], 1536u);
    EXPECT_EQ(mac.reg[0xE4], 0x52540012u);
    ASSERT_EQ(kos_eth_close(&port), 0);
    EXPECT_EQ(mac.reset_left, 0u) << "the close returned with the reset under way";
    mac.reset_takes = ~0u;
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
        ASSERT_TRUE(mac.receive(pattern(60u + i, i)));
        ASSERT_FALSE(mac.receive(pattern(60u, 99u))) << "no second buffer";
        void const* frame = nullptr;
        ASSERT_EQ(kos_eth_rx_take(&port, &frame), static_cast<int32_t>(60u + i));
        EXPECT_EQ(kos_eth_rx_take(&port, &frame), -KOS_EAGAIN);
        ASSERT_EQ(kos_eth_rx_give(&port, frame), 0);
        ASSERT_EQ(send(pattern(60u + i, i)), static_cast<int32_t>(60u + i));
        EXPECT_EQ(send(pattern(60u, 99u)), -KOS_EAGAIN);
        ASSERT_EQ(mac.transmit(), 1u);
        EXPECT_EQ(mac.wire.back(), pattern(60u + i, i));
        EXPECT_TRUE(wakes()) << "of the room";
    }
}

TEST_F(EthEnet, a_block_that_takes_no_store_is_refused)
{
    mac.deaf = true;
    EXPECT_EQ(open(), -KOS_EIO);
    EXPECT_EQ(port.regs, 0u);
    EXPECT_FALSE(mac.on);
}
