// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Echoes raw frames over /dev/eth0, back to the address each came from. It takes those of ETHERTYPE and drops
// the rest. The first byte after the header is a letter:
//
//   L   the frames after this one are echoed in lent memory, from a frame of the receive ring to a room of the
//       transmit one, as the first is
//   C   those after it with a copy in and a copy out, over the same rings
//   H   one of a run as long as the receive ring, kept until it is all lent, then echoed and given back, the
//       last one first
//   O   the frames ahead of this one overran the ring: the damage counted so far is no failure
//   X   the program crashes on it, with the frames around it under way (ethrestart)
//   Q   the last frame
//
// The peer checks the content, the order and the lengths (tests/integration/ethecho_peer.py). Every wait is
// without a deadline, so a wake that is lost stops the program for good.

#include <kickos/driver/eth.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <chrono>

namespace
{
    constexpr uint16_t DEPTH = 8;
    constexpr uint8_t ETHERTYPE[] = {0x88, 0xB5}; // the first of the two for local experiments, IEEE 802
    constexpr uint32_t HEADER = 14u;
    // The one the test gives the emulated controller.
    constexpr uint8_t ADDRESS[KOS_ETH_ADDR_LEN] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x5A};

    struct kos_eth g_port;
    uint8_t g_mac[KOS_ETH_ADDR_LEN];
    uint8_t g_copy[KOS_ETH_FRAME_MAX];
    kos_cap_t g_events = KOS_CAP_NONE;
    uint32_t g_event = 0; // what the port raises
    uint32_t g_lent = 0;
    uint32_t g_copied = 0;
    uint32_t g_waits = 0;
    uint32_t g_overrun = 0; // frames damaged for want of room, which the peer asked for

    void wait()
    {
        g_waits++;
        int const rc = kos_notify_wait(g_events, g_event, KOS_NEVER, nullptr);
        if (rc != 0)
        {
            printf("[ethecho] ERROR: kos_notify_wait: %d\n", rc);
            exit(1);
        }
    }

    // The addresses of an answer to the frame at `from`, then what is behind them.
    void answer(uint8_t* to, uint8_t const* from, uint32_t len)
    {
        memmove(to, from + KOS_ETH_ADDR_LEN, KOS_ETH_ADDR_LEN);
        memcpy(to + KOS_ETH_ADDR_LEN, g_mac, KOS_ETH_ADDR_LEN);
        if (to != from)
        {
            memcpy(to + 2 * KOS_ETH_ADDR_LEN, from + 2 * KOS_ETH_ADDR_LEN, len - 2 * KOS_ETH_ADDR_LEN);
        }
    }

    // 0, or what stopped it. The frame stays lent.
    int32_t echo_lent(void const* frame, uint32_t len)
    {
        void* room = nullptr;
        int32_t rc = kos_eth_tx_take(&g_port, &room);
        while (rc == -KOS_EAGAIN)
        {
            wait();
            rc = kos_eth_tx_take(&g_port, &room);
        }
        if (rc < 0)
        {
            return rc;
        }
        answer(static_cast<uint8_t*>(room), static_cast<uint8_t const*>(frame), len);
        g_lent++;
        return kos_eth_tx_give(&g_port, room, len);
    }

    int32_t send_copied(uint32_t len)
    {
        answer(g_copy, g_copy, len);
        int32_t rc = kos_eth_send(&g_port, g_copy, len);
        while (rc == -KOS_EAGAIN)
        {
            wait();
            rc = kos_eth_send(&g_port, g_copy, len);
        }
        if (rc < 0)
        {
            return rc;
        }
        g_copied++;
        return 0;
    }

    struct Held
    {
        void const* frame;
        uint32_t len;
    };

    Held g_held[DEPTH];
    uint32_t g_holding = 0;

    int32_t held_echo()
    {
        while (g_holding != 0u)
        {
            g_holding--;
            Held const& last = g_held[g_holding];
            int32_t rc = echo_lent(last.frame, last.len);
            if (rc == 0)
            {
                rc = kos_eth_rx_give(&g_port, last.frame);
            }
            if (rc != 0)
            {
                return rc;
            }
        }
        return 0;
    }

    // The letter of a frame, 0 for one that is not the peer's.
    uint8_t letter(uint8_t const* frame, int32_t len)
    {
        if (len <= static_cast<int32_t>(HEADER)
            or memcmp(frame + 2 * KOS_ETH_ADDR_LEN, ETHERTYPE, sizeof(ETHERTYPE)) != 0)
        {
            return 0;
        }
        if (frame[HEADER] == 'X')
        {
            __builtin_trap();
        }
        return frame[HEADER];
    }

    // Echoes one frame. Its letter, 0 for one it dropped, or -KOS_EAGAIN or what stopped it.
    int32_t copied()
    {
        int32_t const len = kos_eth_receive(&g_port, g_copy, sizeof(g_copy));
        if (len < 0)
        {
            return len;
        }
        uint8_t const how = letter(g_copy, len);
        if (how != 0)
        {
            int32_t const rc = send_copied(static_cast<uint32_t>(len));
            if (rc != 0)
            {
                return rc;
            }
        }
        return how;
    }

    int32_t hold(void const* frame, int32_t len)
    {
        g_held[g_holding] = {frame, static_cast<uint32_t>(len)};
        g_holding++;
        if (g_holding != DEPTH)
        {
            return 0;
        }
        void const* none = nullptr;
        int32_t const rc = kos_eth_rx_take(&g_port, &none);
        if (rc != -KOS_EAGAIN)
        {
            printf("[ethecho] ERROR: a ring all lent answered %d\n", static_cast<int>(rc));
            return -KOS_EIO;
        }
        return held_echo();
    }

    int32_t lent()
    {
        void const* frame = nullptr;
        int32_t const len = kos_eth_rx_take(&g_port, &frame);
        if (len < 0)
        {
            return len;
        }
        uint8_t const how = letter(static_cast<uint8_t const*>(frame), len);
        int32_t rc = 0;
        if (how == 'H')
        {
            rc = hold(frame, len);
        }
        else
        {
            if (how != 0)
            {
                rc = echo_lent(frame, static_cast<uint32_t>(len));
            }
            if (rc == 0)
            {
                rc = kos_eth_rx_give(&g_port, frame);
            }
        }
        if (rc != 0)
        {
            return rc;
        }
        return how;
    }

    int run()
    {
        struct kos_eth_link_state link = {};
        int32_t rc = kos_eth_link(&g_port, &link);
        while (rc == 0 and link.up == 0u)
        {
            kos::sleep_for(std::chrono::milliseconds{100});
            rc = kos_eth_link(&g_port, &link);
        }
        if (rc != 0)
        {
            printf("[ethecho] ERROR: kos_eth_link: %d\n", static_cast<int>(rc));
            return 1;
        }
        (void)kos_eth_mac(&g_port, g_mac);
        printf("[ethecho] ready at %u Mbit/s, full duplex %u, as %02x:%02x:%02x:%02x:%02x:%02x\n",
               static_cast<unsigned>(link.mbps), static_cast<unsigned>(link.full_duplex), g_mac[0], g_mac[1],
               g_mac[2], g_mac[3], g_mac[4], g_mac[5]);
        bool copies = false;
        while (rc != 'Q')
        {
            if (copies)
            {
                rc = copied();
            }
            else
            {
                rc = lent();
            }
            if (rc == -KOS_EAGAIN)
            {
                wait();
            }
            else if (rc < 0)
            {
                printf("[ethecho] ERROR: the echo stopped on %d\n", static_cast<int>(rc));
                return 1;
            }
            else if (rc == 'O')
            {
                g_overrun = g_port.rx_errors;
            }
            else if (rc == 'C')
            {
                copies = true;
            }
            else if (rc == 'L')
            {
                copies = false;
            }
        }
        return 0;
    }
}

int main(int, char**)
{
    g_events = kos_grant_notify("/self/events");
    g_event = kos_grant_watch("/dev/eth0");
    struct kos_eth_config cfg = {};
    cfg.rx_count = DEPTH;
    cfg.tx_count = DEPTH;
    int32_t rc = kos_eth_open(&g_port, "/dev/eth0", &cfg);
    if (rc == -KOS_EINVAL)
    {
        // The controller holds no address: neither a boot loader nor a last driver left it one.
        memcpy(cfg.mac, ADDRESS, sizeof(ADDRESS));
        rc = kos_eth_open(&g_port, "/dev/eth0", &cfg);
    }
    if (rc != 0)
    {
        printf("[ethecho] ERROR: kos_eth_open: %d\n", static_cast<int>(rc));
        return 1;
    }
    int const failed = run();
    // The last frame leaves the ring before the close drops it.
    kos::sleep_for(std::chrono::milliseconds{10});
    uint32_t const damaged = g_port.rx_errors - g_overrun + g_port.tx_errors;
    rc = kos_eth_close(&g_port);
    printf("[ethecho] %u lent, %u copied, %u waits, %u cut in an overrun, %u damaged, close %d\n",
           static_cast<unsigned>(g_lent), static_cast<unsigned>(g_copied), static_cast<unsigned>(g_waits),
           static_cast<unsigned>(g_overrun), static_cast<unsigned>(damaged), static_cast<int>(rc));
    if (failed != 0 or rc != 0 or damaged != 0u)
    {
        printf("[ethecho] FAIL\n");
        return 1;
    }
    printf("[ethecho] PASS\n");
    return 0;
}
