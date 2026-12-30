// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// ETH0 of the CV1800B on the Milk-V Duo, which has no connector for it: the MAC returns what it is
// sent, and at the end the PHY inside the chip.

#include <kickos/apps/dw_mac_loopback.h>
#include <kickos/apps/eth_loopback.h>

#include <stdint.h>
#include <string.h>

namespace
{
    kickos::apps::ArmCount harness("duoeth");
    kickos::apps::EthLoopback g_eth
        = {harness, "duoeth", {0x02, 0x44, 0x55, 0x4F, 0x00, 0x01}, kickos::apps::DW_MAC_EVENTS, KOS_ETH_LOOP_MAC};
    kickos::apps::DwMacLoopback g_mac = {g_eth, {0x02, 0x44, 0x55, 0x4F, 0x00, 0x02}};

    constexpr uint32_t DEPTH = kickos::apps::EthLoopback::DEPTH;
    constexpr uint32_t SHORTEST = kickos::apps::EthLoopback::SHORTEST;

    // Opens the port with no address given: the block holds the last one through the close.
    bool address_is_kept()
    {
        struct kos_eth_config cfg = {};
        cfg.notify = kos_grant_notify("/init/events");
        cfg.rx_count = DEPTH;
        cfg.tx_count = DEPTH;
        uint8_t held[KOS_ETH_ADDR_LEN] = {};
        return kos_eth_open(&g_eth.port, "/dev/eth0", &cfg) == 0 and kos_eth_mac(&g_eth.port, held) == 0
               and memcmp(held, g_eth.address, sizeof(held)) == 0;
    }
}

int main(int, char**)
{
    harness.check(kos_notify_bind(kos_grant_notify("/init/events")) == 0, "the notification");

    struct kos_eth_link_state link = {};
    harness.check(g_eth.open_looped(0u) == 0 and kos_eth_link(&g_eth.port, &link) == 0 and link.up == 1u and link.mbps == 100u,
                  "the port opens over the MAC's loopback");
    harness.check(g_eth.every_length(), "a frame of every length comes back whole");
    harness.check(g_eth.padded(), "a short one is padded with zeroes to 60 bytes");
    harness.check(g_eth.send(SHORTEST, 1u, g_mac.stranger) and g_eth.drain() == 0,
                  "one for another station is not heard");
    harness.check(g_mac.counters_stay_quiet(), "the counters of the block raise nothing");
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
    g_mac.coalescing();
    if (g_eth.open_looped(0u) == 0)
    {
        g_eth.figures();
    }
    g_mac.close();
    harness.check(address_is_kept(), "an open that gives no address has the last one");
    harness.check(kos_eth_link(&g_eth.port, &link) == 0 and link.up == 0u
                      and kos_eth_send(&g_eth.port, g_eth.out, SHORTEST) == -KOS_ENETDOWN,
                  "with no loop there is no link, and nothing is sent");
    g_mac.close();
    harness.check(g_eth.open_looped({}, DEPTH, DEPTH, KOS_ETH_LOOP_PHY) == 0 and g_eth.every_length(),
                  "the PHY loops too");
    g_mac.close();
    return harness.verdict();
}
