// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The Ethernet class over the DesignWare MAC's engine (system/driver/dw_mac/eth_dw_mac.cc), over a model of the block
// (dw_mac/dw_mac_model.h): the cases of every engine (eth_port_cases.h), then its own.

#include "dw_mac/dw_mac_model.h"

using namespace kickos::test::dw_mac;
using Mac = DwMac;

#include "eth_port_cases.h"

namespace
{
    constexpr uint32_t TWOKPE = 1u << 27;
    constexpr uint32_t OSF = 1u << 2;

    class EthDwMac : public EthPort
    {
    protected:
        void SetUp() override
        {
            EthPort::SetUp();
            g_clock_hz = Chip::CLOCK_HZ;
        }

        // The time until the line comes up, no more than `most` microseconds, or 0.
        uint32_t line_after(uint32_t most)
        {
            for (uint32_t us = 1u; us <= most; us++)
            {
                mac.clocks_pass(Chip::CLOCK_HZ / 1000000u);
                if (mac.line())
                {
                    return us;
                }
            }
            return 0u;
        }
    };
}

TEST_F(EthDwMac, the_open_stops_the_block_takes_its_memory_and_leaves_it_ready_for_the_link)
{
    mac.on = true;
    mac.reg[0x1018] = 2u; // the driver before died with it running
    ASSERT_EQ(open(), 0);
    EXPECT_TRUE(g_dma_stopped);
    EXPECT_EQ(g_dma_asked, 7u * 16u + 7u * 1536u);
    EXPECT_EQ(g_muxed, (std::vector<kos_pin_t>{7u, 9u}));
    EXPECT_EQ(mac.reg[0x1000], Chip::BUS_MODE) << "descriptors of four words, side by side";
    EXPECT_EQ(mac.reg[0x0004], 1u << 4) << "every group, and no control frame";
    EXPECT_EQ(mac.reg[0x0040], 0x80005544u);
    EXPECT_EQ(mac.reg[0x0044], 0x33221102u);
    EXPECT_EQ(mac.reg[0x100C], Mac::DEVICE);
    EXPECT_EQ(mac.reg[0x1010], Mac::DEVICE + 4u * 16u);
    EXPECT_FALSE(mac.enabled()) << "nothing moves ahead of the link";
    EXPECT_TRUE(wakes()) << "the open raises the bit";
    EXPECT_FALSE(wakes());
    EXPECT_EQ(rx(), Frame{});
    EXPECT_EQ(send(pattern(60u, 1u)), -KOS_ENETDOWN);
}

TEST_F(EthDwMac, the_controller_follows_what_the_two_ends_agreed_on)
{
    struct Case
    {
        uint16_t partner;
        uint16_t mbps;
        uint8_t full;
        uint32_t config;
    };
    constexpr uint32_t RUNS = 1u << 3 | 1u << 2;
    Case const cases[] = {
        {FULL_100 | HALF_100 | FULL_10 | HALF_10, 100u, 1u, 1u << 14 | 1u << 11},
        {HALF_100 | FULL_10 | HALF_10, 100u, 0u, 1u << 14 | 1u << 13},
        {FULL_10 | HALF_10, 10u, 1u, 1u << 11},
        {HALF_10, 10u, 0u, 1u << 13},
    };
    ASSERT_EQ(open(), 0);
    struct kos_eth_link_state link = {1u, 1u, 100u};
    ASSERT_EQ(kos_eth_link(&port, &link), 0);
    EXPECT_EQ(link.up, 0u);
    EXPECT_FALSE(mac.enabled());
    uint32_t seed = 0u;
    for (Case const& c : cases)
    {
        mac.phy.link_up(c.partner);
        ASSERT_EQ(kos_eth_link(&port, &link), 0);
        EXPECT_EQ(link.mbps, c.mbps);
        EXPECT_EQ(link.full_duplex, c.full);
        EXPECT_EQ(mac.reg[0x0000], TWOKPE | RUNS | c.config);
        EXPECT_TRUE(mac.enabled());
        // What was received ahead of the change is still there after it, and what was queued still goes.
        if (seed != 0u)
        {
            EXPECT_EQ(rx(), pattern(70u, seed));
            EXPECT_EQ(mac.transmit(), 1u);
            EXPECT_EQ(mac.wire.back(), pattern(80u, seed));
        }
        seed++;
        ASSERT_TRUE(mac.receive(pattern(70u, seed)));
        ASSERT_EQ(send(pattern(80u, seed)), 80);
    }
    EXPECT_EQ(mac.starts, 1u) << "the DMA goes on";
}

TEST_F(EthDwMac, a_summary_does_not_outlive_the_wait_for_room)
{
    up();
    for (uint32_t i = 0; i < 3u; i++)
    {
        ASSERT_EQ(send(pattern(60u, i)), 60);
    }
    ASSERT_EQ(send(pattern(60u, 3u)), -KOS_EAGAIN);
    ASSERT_EQ(mac.transmit(1u), 1u);
    ASSERT_TRUE(mac.line());
    ASSERT_TRUE(mac.receive(pattern(61u, 1u)));
    ASSERT_EQ(send(pattern(60u, 3u)), 60);
    EXPECT_TRUE(mac.line()) << "of the frame received";
    EXPECT_EQ(rx(), pattern(61u, 1u));
    EXPECT_EQ(rx(), Frame{});
    EXPECT_FALSE(mac.line());
}

TEST_F(EthDwMac, a_time_of_received_frames_is_rounded_to_the_earlier_side_and_written_back)
{
    struct kos_eth_config cfg = config();
    cfg.rx_count = 8u;
    up(cfg);
    for (Rounded const& c : Chip::rounded())
    {
        struct kos_eth_coalesce set = {c.frames, c.usecs, 0u, 0u};
        ASSERT_EQ(kos_eth_coalesce_set(&port, &set), 0);
        EXPECT_EQ(set.rx_frames, c.is_frames) << c.frames << " " << c.usecs;
        EXPECT_EQ(set.rx_usecs, c.is_usecs) << c.frames << " " << c.usecs;
        EXPECT_EQ(mac.reg[0x1024], c.steps) << c.frames << " " << c.usecs;
        ASSERT_EQ(kos_eth_coalesce_set(&port, &set), 0);
        EXPECT_EQ(mac.reg[0x1024], c.steps) << "what it answers is a setting it has";
        struct kos_eth_coalesce got = {};
        ASSERT_EQ(kos_eth_coalesce_get(&port, &got), 0);
        EXPECT_EQ(memcmp(&got, &set, sizeof(got)), 0);
        EXPECT_TRUE(wakes()) << "a change raises the bit";
        struct kos_eth_coalesce timed = {0u, 0u, 0u, 5u};
        EXPECT_EQ(kos_eth_coalesce_set(&port, &timed), -KOS_ENOTSUP) << "no timer for sent frames";
        ASSERT_EQ(kos_eth_coalesce_get(&port, &got), 0);
        EXPECT_EQ(memcmp(&got, &set, sizeof(got)), 0) << "and nothing changed";
    }
    ASSERT_EQ(kos_eth_close(&port), 0);
    cfg.coalesce.tx_usecs = 100u;
    EXPECT_EQ(open(cfg), -KOS_ENOTSUP);
    EXPECT_FALSE(mac.enabled());
}

TEST_F(EthDwMac, frames_short_of_the_count_are_told_in_time_and_time_alone_holds_them_all)
{
    for (uint32_t frames : {0u, 3u, 8u})
    {
        SetUp();
        struct kos_eth_config cfg = config();
        cfg.rx_count = 8u;
        cfg.coalesce = {frames, 100u, 0u, 0u};
        up(cfg);
        uint32_t told = 0u;
        for (uint32_t round = 0; round < 12u; round++)
        {
            uint32_t const few = 1u + round % 2u;
            bool counted = false;
            for (uint32_t i = 0; i < few; i++)
            {
                ASSERT_TRUE(mac.receive(pattern(60u + i, round)));
                counted = counted or mac.line();
            }
            if (counted)
            {
                told++;
            }
            else
            {
                uint32_t const after = line_after(200u);
                EXPECT_GE(after, 96u);
                EXPECT_LE(after, 100u) << frames << " " << round;
            }
            EXPECT_TRUE(wakes());
            for (uint32_t i = 0; i < few; i++)
            {
                EXPECT_EQ(rx(), pattern(60u + i, round));
            }
            EXPECT_EQ(rx(), Frame{});
            mac.clocks_pass(Chip::CLOCK_HZ / 1000u); // what is left of a watchdog may wake once
            (void)wakes();
            EXPECT_EQ(rx(), Frame{});
            EXPECT_FALSE(wakes());
        }
        uint32_t most = 0u;
        if (frames != 0u)
        {
            most = 18u / frames + 1u;
        }
        EXPECT_LE(told, most) << "the time tells of the others";
    }
}

// The promise of a count of sent frames, whatever rooms the program keeps meanwhile.
TEST_F(EthDwMac, a_refused_send_is_told_of_room_within_its_count_or_as_the_ring_runs_empty)
{
    std::minstd_rand dice(48u);
    for (uint32_t depth : {1u, 2u, 3u, 5u, 8u})
    {
        for (uint32_t frames = 0u; frames <= depth; frames++)
        {
            SetUp();
            struct kos_eth_config cfg = config();
            cfg.tx_count = static_cast<uint16_t>(depth);
            cfg.coalesce.tx_frames = frames;
            up(cfg);
            EXPECT_EQ((mac.reg[0x1018] & OSF) != 0u, depth > 2u and frames < 2u) << depth << " " << frames;
            uint32_t is = frames;
            if (frames == 1u)
            {
                is = 0u;
            }
            EXPECT_EQ(port.coalesce.tx_frames, is) << depth << " " << frames;
            std::vector<void*> kept;
            uint32_t seed = 0u;
            for (uint32_t round = 0; round < 300u; round++)
            {
                void* room = nullptr;
                int32_t rc = kos_eth_tx_take(&port, &room);
                while (rc != -KOS_EAGAIN)
                {
                    ASSERT_EQ(rc, KOS_ETH_FRAME_MAX);
                    kept.push_back(room);
                    if (dice() % 3u != 0u or kept.size() == depth)
                    {
                        size_t const which = dice() % kept.size();
                        ASSERT_EQ(kos_eth_tx_give(&port, kept[which], 60u + seed % 9u), 0);
                        kept.erase(kept.begin() + static_cast<std::ptrdiff_t>(which));
                        seed++;
                    }
                    if (dice() % 4u == 0u)
                    {
                        mac.transmit(1u);
                    }
                    rc = kos_eth_tx_take(&port, &room);
                }
                (void)wakes();
                ASSERT_FALSE(mac.line());
                uint32_t const armed = mac.tx_armed();
                ASSERT_EQ(armed, depth - kept.size());
                uint32_t const due = std::min(std::max(frames, 1u), armed);
                uint32_t sent = 0u;
                while (sent < armed and not mac.line())
                {
                    ASSERT_EQ(mac.transmit(1u), 1u);
                    sent++;
                }
                ASSERT_TRUE(mac.line()) << "depth " << depth << ", count " << frames << ", round " << round;
                ASSERT_LE(sent, due) << "depth " << depth << ", count " << frames << ", round " << round;
            }
        }
    }
}

TEST_F(EthDwMac, a_count_past_the_depth_of_a_ring_of_one_is_none)
{
    struct kos_eth_config cfg = config();
    cfg.tx_count = 1u;
    cfg.coalesce.tx_frames = 4u;
    up(cfg);
    EXPECT_EQ(port.coalesce.tx_frames, 0u);
}

TEST_F(EthDwMac, a_count_of_sent_frames_saves_the_wakes_it_is_for)
{
    for (uint32_t frames : {0u, 2u, 4u, 8u})
    {
        SetUp();
        struct kos_eth_config cfg = config();
        cfg.tx_count = 8u;
        cfg.coalesce.tx_frames = frames;
        up(cfg);
        uint32_t wakeups = 0u;
        uint32_t queued = 0u;
        while (queued < 240u)
        {
            if (send(pattern(60u, queued)) == 60)
            {
                queued++;
                continue;
            }
            while (not wakes())
            {
                ASSERT_EQ(mac.transmit(1u), 1u);
            }
            wakeups++;
        }
        uint32_t const count = std::max(frames, 1u);
        EXPECT_GE(wakeups, 232u / count);
        EXPECT_LE(wakeups, 232u / count + 1u) << frames;
    }
}

// Frames come and go at each point of the change of a count.
TEST_F(EthDwMac, a_change_of_the_coalescing_loses_no_frame_wherever_one_falls)
{
    struct kos_eth_coalesce const settings[] = {{0u, 0u, 0u, 0u}, {8u, 0u, 0u, 0u}, {0u, 100u, 0u, 0u}, {3u, 50u, 8u, 0u}};
    for (struct kos_eth_coalesce const& from : settings)
    {
        for (struct kos_eth_coalesce const& to : settings)
        {
            uint32_t points = 0u;
            for (uint32_t point = 0u; point == 0u or point <= points; point++)
            {
                SetUp();
                struct kos_eth_config cfg = config();
                cfg.rx_count = 8u;
                cfg.tx_count = 8u;
                cfg.coalesce = from;
                up(cfg);
                // Off slot 0 first, with a frame untaken and two unsent.
                ASSERT_TRUE(mac.receive(pattern(60u, 0u)));
                ASSERT_EQ(rx(), pattern(60u, 0u));
                ASSERT_TRUE(mac.receive(pattern(61u, 1u)));
                ASSERT_EQ(send(pattern(71u, 1u)), 71);
                ASSERT_EQ(send(pattern(72u, 2u)), 72);
                mac.wire.clear();
                g_planted = [&]() {
                    ASSERT_TRUE(mac.receive(pattern(62u, 2u)));
                    mac.transmit(1u);
                };
                uint32_t const before = g_step;
                g_plant = before + point;
                struct kos_eth_coalesce set = to;
                ASSERT_EQ(kos_eth_coalesce_set(&port, &set), 0);
                points = std::max(points, g_step - before);
                if (g_plant != ~0u)
                {
                    g_plant = ~0u;
                    g_planted();
                }
                EXPECT_EQ(rx(), pattern(61u, 1u)) << point;
                EXPECT_EQ(rx(), pattern(62u, 2u)) << point;
                EXPECT_EQ(rx(), Frame{});
                mac.transmit();
                EXPECT_EQ(mac.wire, (std::vector<Frame>{pattern(71u, 1u), pattern(72u, 2u)})) << point;
                // The new setting holds from here on.
                (void)wakes();
                ASSERT_FALSE(wakes());
                uint32_t came = 0u;
                while (not mac.line() and came < 8u)
                {
                    ASSERT_TRUE(mac.receive(pattern(63u, came)));
                    came++;
                }
                uint32_t due = set.rx_frames;
                if (due == 0u)
                {
                    due = 1u;
                    if (set.rx_usecs != 0u)
                    {
                        due = 8u;
                        ASSERT_FALSE(mac.line());
                    }
                }
                EXPECT_LE(came, due) << point;
                if (not mac.line())
                {
                    EXPECT_NE(line_after(200u), 0u);
                }
            }
            EXPECT_GE(points, 10u);
        }
    }
}

TEST_F(EthDwMac, a_change_of_the_coalescing_waits_for_a_frame_that_collides)
{
    up();
    mac.wire_takes = 2000u; // 100 ms
    struct kos_eth_coalesce set = {2u, 0u, 2u, 0u};
    ASSERT_EQ(kos_eth_coalesce_set(&port, &set), 0);
    EXPECT_TRUE(mac.enabled());
}

TEST_F(EthDwMac, a_change_of_the_coalescing_that_fails_leaves_the_port_as_it_was)
{
    for (bool sending : {true, false})
    {
        SetUp();
        struct kos_eth_config cfg = config();
        cfg.coalesce.tx_frames = 2u;
        up(cfg);
        if (sending)
        {
            mac.wire_takes = ~0u; // a frame that never ends
        }
        else
        {
            mac.reception_takes = ~0u;
        }
        struct kos_eth_coalesce set = {0u, 100u, 0u, 0u};
        EXPECT_EQ(kos_eth_coalesce_set(&port, &set), -KOS_EIO);
        EXPECT_TRUE(mac.enabled()) << "a send would be taken and never leave";
        struct kos_eth_coalesce got = {};
        ASSERT_EQ(kos_eth_coalesce_get(&port, &got), 0);
        EXPECT_EQ(got.tx_frames, 2u);
        EXPECT_EQ(got.rx_usecs, 0u);
        EXPECT_EQ(mac.reg[0x1024], 0u);
        for (uint32_t i = 0; i < 7u; i++)
        {
            ASSERT_EQ(send(pattern(60u + i, i)), static_cast<int32_t>(60u + i));
            ASSERT_EQ(mac.transmit(), 1u);
            EXPECT_EQ(mac.wire.back(), pattern(60u + i, i));
            ASSERT_TRUE(mac.receive(pattern(70u + i, i)));
            EXPECT_TRUE(mac.line()) << "each frame interrupts, as before";
            EXPECT_EQ(rx(), pattern(70u + i, i));
        }
    }
}

// The receiver is stopped for a moment of the change, which lasts for as long as the caller is kept off the core. Its
// FIFO holds what comes meanwhile, and no more.
TEST_F(EthDwMac, a_change_of_the_coalescing_loses_what_the_fifo_has_no_room_for)
{
    uint32_t points = 0u;
    uint32_t lost = 0u;
    for (uint32_t point = 0u; point == 0u or point <= points; point++)
    {
        SetUp();
        up();
        bool both = false;
        g_planted = [&]() {
            ASSERT_TRUE(mac.receive(pattern(1000u, 1u)));
            both = mac.receive(pattern(1514u, 2u));
        };
        uint32_t const before = g_step;
        g_plant = before + point;
        struct kos_eth_coalesce set = {2u, 50u, 0u, 0u};
        ASSERT_EQ(kos_eth_coalesce_set(&port, &set), 0);
        points = std::max(points, g_step - before);
        if (g_plant != ~0u)
        {
            g_plant = ~0u;
            g_planted();
        }
        EXPECT_EQ(rx(), pattern(1000u, 1u)) << point;
        if (both)
        {
            EXPECT_EQ(rx(), pattern(1514u, 2u)) << point;
        }
        else
        {
            lost++;
        }
        EXPECT_EQ(rx(), Frame{});
        ASSERT_TRUE(mac.receive(pattern(60u, 3u)));
        EXPECT_EQ(rx(), pattern(60u, 3u)) << "and the port goes on";
    }
    EXPECT_GT(lost, 0u);
    EXPECT_LT(lost, points) << "only while the receiver is stopped";
}

TEST_F(EthDwMac, a_new_speed_that_finds_the_mac_busy_is_tried_again_by_the_next_link)
{
    up();
    mac.mii_busy = true;
    mac.phy.link_up(HALF_10);
    struct kos_eth_link_state link = {};
    EXPECT_EQ(kos_eth_link(&port, &link), -KOS_EIO);
    EXPECT_EQ(send(pattern(60u, 1u)), -KOS_ENETDOWN) << "the MAC is stopped, and would keep it";
    mac.mii_busy = false;
    mac.phy.link_up(FULL_100 | HALF_100 | FULL_10 | HALF_10); // as it ran before
    ASSERT_EQ(kos_eth_link(&port, &link), 0);
    EXPECT_EQ(link.mbps, 100u);
    EXPECT_TRUE(mac.enabled());
    ASSERT_EQ(send(pattern(60u, 2u)), 60);
    EXPECT_EQ(mac.transmit(), 1u);
    ASSERT_TRUE(mac.receive(pattern(61u, 3u)));
    EXPECT_EQ(rx(), pattern(61u, 3u));
}

TEST_F(EthDwMac, a_receive_ring_of_one_is_two_deep_and_no_frame_is_written_over)
{
    struct kos_eth_config cfg = config();
    cfg.rx_count = 1u;
    cfg.tx_count = 1u;
    up(cfg);
    EXPECT_EQ(port.rx.count, 2u);
    for (uint32_t i = 0; i < 9u; i++)
    {
        ASSERT_TRUE(mac.receive(pattern(60u + i, i)));
        void const* frame = nullptr;
        ASSERT_EQ(kos_eth_rx_take(&port, &frame), static_cast<int32_t>(60u + i));
        ASSERT_TRUE(mac.receive(pattern(90u, i)));
        ASSERT_FALSE(mac.receive(pattern(91u, i))) << "no third buffer";
        EXPECT_EQ(memcmp(frame, pattern(60u + i, i).data(), 60u + i), 0) << i;
        ASSERT_EQ(kos_eth_rx_give(&port, frame), 0);
        ASSERT_EQ(rx(), pattern(90u, i));
        ASSERT_EQ(send(pattern(60u + i, i)), static_cast<int32_t>(60u + i));
        EXPECT_EQ(send(pattern(60u, 99u)), -KOS_EAGAIN);
        ASSERT_EQ(mac.transmit(), 1u);
        EXPECT_EQ(mac.wire.back(), pattern(60u + i, i));
    }
}

TEST_F(EthDwMac, a_frame_past_the_longest_is_dropped_and_counted_once)
{
    up();
    uint32_t dropped = 0u;
    // One buffer holds 1532 bytes and the FCS.
    for (uint32_t len : {KOS_ETH_FRAME_MAX + 1u, 1532u, 1533u, 1996u})
    {
        ASSERT_TRUE(mac.receive(pattern(len, 1u)));
        ASSERT_TRUE(mac.receive(pattern(81u, 2u)));
        EXPECT_EQ(rx(), pattern(81u, 2u)) << len;
        dropped++;
        EXPECT_EQ(port.rx_errors, dropped) << len;
        EXPECT_EQ(rx(), Frame{});
        expect_no_buffer_twice(0u, 0u);
    }
}

TEST_F(EthDwMac, the_open_wakes_a_phy_its_last_user_powered_down)
{
    mac.phy.reg[0] = 1u << 11;
    ASSERT_EQ(open(), 0) << "without its clock the reset of the block does not end";
    EXPECT_EQ(mac.phy.reg[0], 0x1000u);
    ASSERT_EQ(kos_eth_close(&port), 0);

    mac.phy.reg[0] = 1u << 11;
    struct kos_eth_config cfg = config();
    cfg.loopback = KOS_ETH_LOOP_MAC;
    ASSERT_EQ(open(cfg), 0) << "which the loop in the MAC needs too";
    ASSERT_EQ(kos_eth_close(&port), 0);

    mac.phy.present = false; // still in the reset of a power on
    uint32_t looks = 0u;
    std::function<void()> comes = [&]() {
        looks++;
        if (looks == 400u)
        {
            mac.phy.present = true;
            return;
        }
        g_off_core = comes;
    };
    g_off_core = comes;
    ASSERT_EQ(open(), 0);
    EXPECT_LT(g_now, 1000000000);
    ASSERT_EQ(kos_eth_close(&port), 0);

    g_now = 0;
    looks = 0u;
    mac.phy.mute = true; // its clock comes ahead of its answers
    comes = [&]() {
        looks++;
        if (looks == 400u)
        {
            mac.phy.mute = false;
            return;
        }
        g_off_core = comes;
    };
    g_off_core = comes;
    ASSERT_EQ(open(), 0);
    EXPECT_LT(g_now, 1000000000);
}

// The model refuses any register of a PHY outside the chip that is not a standard one.
TEST_F(EthDwMac, the_open_powers_a_phy_inside_the_chip)
{
    if (not Chip::PHY_INSIDE)
    {
        GTEST_SKIP() << "its PHY is a part of the board";
    }
    for (uint32_t misses = 0u; misses < 8u; misses++)
    {
        mac.phy_reset(misses);
        ASSERT_EQ(open(), 0) << "without its clock the reset of the block does not end, " << misses;
        EXPECT_EQ(mac.phy_power, 0x0C7Fu) << misses;
        EXPECT_EQ(mac.phy_page, 0u) << misses;
        EXPECT_EQ(mac.phy.reg[0], 0x1000u) << "and it negotiates, " << misses;
        ASSERT_EQ(kos_eth_close(&port), 0);
    }

    mac.phy_reset(0u);
    struct kos_eth_config cfg = config();
    cfg.loopback = KOS_ETH_LOOP_MAC;
    ASSERT_EQ(open(cfg), 0) << "which the loop in the MAC needs too";
}

TEST_F(EthDwMac, a_driver_that_died_on_another_page_of_the_phy_does_not_mislead_the_next)
{
    if (not Chip::PHY_INSIDE)
    {
        GTEST_SKIP() << "its PHY is a part of the board";
    }
    mac.phy_page = 0x0500u;
    ASSERT_EQ(open(), 0);
    EXPECT_EQ(mac.phy_page, 0u);
}

TEST_F(EthDwMac, a_frame_that_finds_no_buffer_waits_for_the_next_one_given)
{
    for (uint32_t frames : {0u, 3u})
    {
        SetUp();
        struct kos_eth_config cfg = config();
        cfg.coalesce.rx_frames = frames;
        up(cfg);
        for (uint32_t i = 0; i < 4u; i++)
        {
            mac.arrive(pattern(60u + i, i));
        }
        mac.arrive(pattern(70u, 9u));
        mac.arrive(pattern(71u, 10u));
        for (uint32_t i = 0; i < 4u; i++)
        {
            ASSERT_EQ(rx(), pattern(60u + i, i));
        }
        EXPECT_EQ(rx(), pattern(70u, 9u)) << "with no other frame to bring it";
        EXPECT_EQ(rx(), pattern(71u, 10u));
        EXPECT_EQ(rx(), Frame{});
    }
}

// The model refuses a reset under a transfer.
TEST_F(EthDwMac, the_reset_of_the_block_waits_for_its_dma_to_stop)
{
    mac.wire_takes = 20u; // 1 ms
    mac.reception_takes = 10u;
    up();
    ASSERT_EQ(send(pattern(1514u, 1u)), 1514);
    ASSERT_EQ(kos_eth_close(&port), 0);

    up();
    ASSERT_EQ(send(pattern(1514u, 2u)), 1514);
    port = {}; // its driver died, and the block runs on
    ASSERT_EQ(open(), 0);
    EXPECT_FALSE(mac.enabled());
}

TEST_F(EthDwMac, a_dma_that_does_not_stop_holds_the_reset_up_for_milliseconds_at_most)
{
    struct Stuck
    {
        char const* what;
        void (*plant)(Mac&);
        int64_t most_ns;
    };
    Stuck const cases[] = {
        {"a frame no clock moves", [](Mac& m) { m.wire_takes = ~0u; }, 5000000},
        {"a frame that never ends", [](Mac& m) { m.reception_takes = ~0u; }, 5000000},
        {"a bus error", [](Mac& m) { m.wire_takes = m.reception_takes = ~0u; m.bus_error(); }, 500000},
    };
    for (Stuck const& c : cases)
    {
        SetUp();
        up();
        c.plant(mac);
        int64_t const from = g_now;
        ASSERT_EQ(kos_eth_close(&port), 0) << c.what;
        EXPECT_LT(g_now - from, c.most_ns) << c.what;
        EXPECT_FALSE(mac.enabled()) << c.what;
    }
}

TEST_F(EthDwMac, a_reset_left_under_way_is_waited_for_and_not_the_dma)
{
    mac.on = true;
    mac.resetting = true;
    mac.faulted = true; // as the model has it from the start of a reset
    mac.wire_takes = ~0u;
    mac.wire_left = ~0u;
    ASSERT_EQ(open(), 0);
    EXPECT_LT(g_now, 1000000);
}

TEST_F(EthDwMac, a_reset_that_takes_its_time_loses_nothing_stored_after_it)
{
    mac.reset_takes = 5u;
    uint8_t const want[] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x5A};
    mac.address_put(want);
    struct kos_eth_config cfg = config();
    memset(cfg.mac, 0, sizeof(cfg.mac));
    ASSERT_EQ(open(cfg), 0);
    EXPECT_TRUE(mac.address_held(want));
    EXPECT_EQ(mac.reg[0x1000], Chip::BUS_MODE);
    ASSERT_EQ(kos_eth_close(&port), 0);
    EXPECT_FALSE(mac.resetting) << "the close returned with the reset under way";
    mac.reset_takes = ~0u;
    EXPECT_EQ(open(), -KOS_EIO) << "one that never ends";
}

TEST_F(EthDwMac, the_loopbacks_the_filter_and_the_wiring_reach_the_registers)
{
    struct kos_eth_config cfg = config();
    EXPECT_EQ(open(cfg, "/dev/eth1"), -KOS_ENOTSUP) << "no RGMII";
    cfg.loopback = KOS_ETH_LOOP_MAC;
    cfg.promiscuous = 1u;
    ASSERT_EQ(open(cfg), 0);
    EXPECT_NE(mac.reg[0x0000] & 1u << 12, 0u) << "LM";
    EXPECT_EQ(mac.reg[0x0004], 1u << 4 | 1u << 0);
    EXPECT_TRUE(mac.enabled());
    struct kos_eth_link_state link = {};
    ASSERT_EQ(kos_eth_link(&port, &link), 0);
    EXPECT_EQ(link.mbps, 100u);
    ASSERT_EQ(kos_eth_close(&port), 0);
    cfg.loopback = KOS_ETH_LOOP_PHY;
    cfg.promiscuous = 0u;
    ASSERT_EQ(open(cfg), 0);
    EXPECT_EQ(mac.phy.reg[0], 0x6100u);
    EXPECT_EQ(mac.reg[0x0000] & 1u << 12, 0u);
    EXPECT_TRUE(mac.enabled());
}

TEST_F(EthDwMac, the_counters_of_the_block_never_raise_the_line)
{
    up();
    for (uint32_t offset : {0x10Cu, 0x110u, 0x200u})
    {
        EXPECT_EQ(mac.reg[offset], ~0u) << "a counter at half its range holds the line up until it is read";
    }
}

TEST_F(EthDwMac, the_mdio_clock_stays_under_its_most_at_every_clock)
{
    struct Range
    {
        uint32_t code;
        uint32_t divider;
    };
    constexpr Range DIVIDERS[] = {{0u, 42u}, {1u, 62u}, {2u, 16u}, {3u, 26u}, {4u, 102u}, {5u, 124u}};
    for (uint32_t mhz = 100u; mhz <= 300u; mhz += 10u)
    {
        SetUp();
        g_clock_hz = mhz * 1000000u;
        ASSERT_EQ(open(), 0) << mhz;
        uint32_t const code = (mac.reg[0x0010] >> 2) & 15u;
        for (Range const& range : DIVIDERS)
        {
            if (range.code == code)
            {
                EXPECT_LE(g_clock_hz / range.divider, 2500000u) << mhz;
                EXPECT_GE(g_clock_hz / range.divider, 1000000u) << mhz;
            }
        }
        EXPECT_LE(code, 5u);
    }
    SetUp();
    g_clock_hz = Chip::CLOCK_MIN_HZ - 1u;
    EXPECT_EQ(open(), -KOS_ENOTSUP) << "a clock the block does not run at";
}
