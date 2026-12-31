// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// ETH0 of the XMC4800 Relax kit, whose PHY returns what it is sent, so no cable is needed. The arms that aim the
// controller's DMA write its descriptors by hand (XMC4700/XMC4800 Reference Manual V1.3, Tables 15-19 to 15-28), which
// only a driver that is wrong does.

#include <kickos/apps/dw_mac_loopback.h>
#include <kickos/apps/eth_loopback.h>

#include <stdint.h>
#include <string.h>

namespace
{
    constexpr uintptr_t TRANSMIT_POLL_DEMAND = 0x1004;
    constexpr uint32_t OWN = 1u << 31;
    constexpr uint32_t PORT9 = 0x48028900u; // Pn_OUT, which any store writes (Table 26-3)
    constexpr uint32_t FLASH = 0x0C000000u;

    kickos::apps::ArmCount harness("xmceth");
    kickos::apps::EthLoopback g_eth
        = {harness, "xmceth", {0x02, 0x58, 0x4D, 0x43, 0x00, 0x01}, kickos::apps::DW_MAC_EVENTS};
    kickos::apps::DwMacLoopback g_mac = {g_eth, {0x02, 0x58, 0x4D, 0x43, 0x00, 0x02}};
    // In this task's memory, and in no block of ETH0's.
    alignas(4) uint8_t g_outside[KOS_ETH_FRAME_MAX + 18u];

    constexpr uint32_t DEPTH = kickos::apps::EthLoopback::DEPTH;
    constexpr uint32_t SHORTEST = kickos::apps::EthLoopback::SHORTEST;

    // -------------------------------------------------------------------------------------------------
    // What the DMA reaches.

    void order()
    {
        __asm volatile("dsb" ::: "memory");
    }

    // The descriptor of slot `i` of the receive ring, or of the transmit one behind it.
    uint32_t volatile* descriptor(uint32_t i)
    {
        return reinterpret_cast<uint32_t volatile*>(g_eth.port.memory + 16u * i);
    }

    struct Aimed
    {
        int32_t before; // the frame ahead of the aimed transfer
        int32_t rc;     // what the port answers after it
        int32_t after;  // and for the frame behind it
    };

    // Has ETH0 write a received frame at `target`, through the second slot, which it has not read yet.
    Aimed receive_at(uint32_t target)
    {
        Aimed out = {0, 0, 0};
        if (g_eth.open_looped(0u) < 0)
        {
            return out;
        }
        uint32_t const own = descriptor(1u)[2];
        descriptor(1u)[2] = target;
        order();
        if (not g_eth.send(200u, 1u) or not g_eth.send(201u, 2u) or not g_eth.send(202u, 3u))
        {
            return out;
        }
        kos::sleep_for(std::chrono::milliseconds{2});
        out.before = kos_eth_receive(&g_eth.port, g_eth.in, sizeof(g_eth.in));
        descriptor(1u)[2] = own; // the take reads its buffer from there
        out.rc = kos_eth_receive(&g_eth.port, g_eth.in, sizeof(g_eth.in));
        out.after = kos_eth_receive(&g_eth.port, g_eth.in, sizeof(g_eth.in));
        return out;
    }

    // Has it send the 200 bytes at `source`. What comes back is in g_eth.in.
    int32_t send_from(uint32_t source)
    {
        if (g_eth.open_looped(0u) < 0)
        {
            return 0;
        }
        uint32_t volatile* const bd = descriptor(DEPTH);
        bd[2] = source;
        bd[1] = 200u;
        order();
        bd[0] = OWN | 1u << 30 | 1u << 29 | 1u << 28; // IC, LS, FS
        order();
        *g_eth.reg(TRANSMIT_POLL_DEMAND) = 1u;
        kos::sleep_for(std::chrono::milliseconds{2});
        return kos_eth_receive(&g_eth.port, g_eth.in, sizeof(g_eth.in));
    }

    uint32_t address_of(void const* p)
    {
        return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p));
    }

    void reach()
    {
        memset(g_outside, 0x5A, sizeof(g_outside));
        Aimed aimed = receive_at(address_of(g_outside));
        g_eth.frame_make(g_eth.out, 201u, 2u, g_eth.address);
        harness.check(aimed.before == 200 and aimed.rc == 201 and memcmp(g_outside, g_eth.out, 201u) == 0,
                      "nothing holds a received frame to the block of ETH0");
        g_mac.close();
        g_eth.frame_make(g_outside, 200u, 6u, g_eth.address);
        int32_t rc = send_from(address_of(g_outside));
        harness.check(rc == 200 and memcmp(g_eth.in, g_outside, 200u) == 0, "nor one it sends");
        g_mac.close();

        // The bus matrix gives ETH0 the two data memories alone (Table 3-1).
        uint32_t volatile* const out9 = reinterpret_cast<uint32_t volatile*>(PORT9);
        *out9 = 0x15u;
        aimed = receive_at(PORT9);
        harness.check(aimed.before == 200 and aimed.rc == 201 and aimed.after == 202 and *out9 == 0x15u,
                      "one aimed at a device goes nowhere, and the port goes on");
        *out9 = 0u;
        g_mac.close();
        harness.check(g_eth.open_looped(0u) == 0, "and leaves nothing to the next open");
        g_mac.close();
        for (uint32_t source : {PORT9, FLASH})
        {
            rc = send_from(source);
            int32_t const again = kos_eth_send(&g_eth.port, g_eth.out, 100u);
            g_mac.close();
            harness.check(rc == -KOS_EIO and again == -KOS_EIO and g_eth.open_looped(0u) == 0 and g_eth.send(99u, 4u)
                              and g_eth.comes(99u, 4u),
                          "a frame sent from outside them stops the controller until the next open");
            g_mac.close();
        }
    }
}

int main(int, char**)
{
    struct kos_event event = {};
    harness.check(kos_find_event("/dev/eth0", &event) == 0, "the port's event");

    struct kos_eth_link_state link = {};
    harness.check(g_eth.open_looped(0u) == 0 and kos_eth_link(&g_eth.port, &link) == 0 and link.up == 1u
                      and link.mbps == 100u,
                  "the port opens over the PHY's loopback");
    harness.check(g_eth.every_length(), "a frame of every length comes back whole");
    harness.check(g_eth.padded(), "a short one is padded with zeroes to 60 bytes");
    harness.check(g_eth.send(SHORTEST, 1u, g_mac.stranger) and g_eth.drain() == 0, "one for another station is not heard");
    harness.check(g_mac.counters_stay_quiet(), "the counters of the block raise nothing");
    g_mac.phy_power_down();
    g_mac.close();
    harness.check(g_eth.open_looped(0u) == 0 and g_eth.send(SHORTEST, 1u) and g_eth.comes(SHORTEST, 1u),
                  "an open wakes a PHY that was left powered down");
    g_mac.close();
    harness.check(g_eth.open_looped(0u, DEPTH / 2u) == 0 and g_eth.full_ring()
                      and g_eth.port.rx_errors + g_eth.port.tx_errors == 0u,
                  "a full transmit ring tells of its room, and no frame is lost");
    harness.check(g_eth.no_send_is_lost(), "no frame is left behind, given as the last one ends");
    g_mac.close();
    harness.check(g_eth.open_looped(0u, DEPTH, 1u) == 0 and g_mac.never_written_over(),
                  "a receive ring of one writes over no frame that is lent");
    harness.check(g_mac.no_buffer_is_lost(), "nor loses one that comes as its buffer does");
    g_mac.close();
    harness.check(g_eth.open_looped({}, DEPTH, DEPTH, KOS_ETH_LOOP_MAC) == 0 and g_eth.every_length(),
                  "the MAC loops over RMII too");
    g_mac.close();

    g_mac.coalescing();

    reach();

    if (g_eth.open_looped(0u) == 0)
    {
        g_eth.figures();
    }
    g_mac.close();
    return harness.verdict();
}
