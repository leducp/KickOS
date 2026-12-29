// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// One life: it opens ETH0 over the MAC's loopback, moves frames, and crashes with a ring of the longest frames to send,
// which outlasts the way to the next life's open.

#include <kickos/apps/dw_mac_loopback.h>
#include <kickos/apps/eth_loopback.h>

#include "lives.h"

#include <stdint.h>
#include <string.h>

namespace
{
    kickos::apps::ArmCount harness("duoethrestart");
    kickos::apps::EthLoopback g_eth = {harness, "duoethrestart", {0x02, 0x44, 0x55, 0x4F, 0x00, 0x01},
                                       kickos::apps::DW_MAC_EVENTS, KOS_ETH_LOOP_MAC};

    constexpr uint16_t FRAMES = 200; // 25 ms on the wire

    // Whether the transmit DMA has a frame under way: STATUS.TS, neither stopped nor out of descriptors (XMC4700/XMC4800
    // Reference Manual V1.3, p.15-312).
    bool sending()
    {
        constexpr uintptr_t STATUS = 0x1014;
        uint8_t volatile* const regs = static_cast<uint8_t volatile*>(kos_window_addr(kos_grant_mmio("/raw/eth0")));
        uint32_t const state = *reinterpret_cast<uint32_t volatile*>(regs + STATUS) >> 20 & 7u;
        return state != 0u and state != 6u;
    }

    bool frames_give()
    {
        g_eth.frame_make(g_eth.out, 14u, 0u, g_eth.address);
        for (uint32_t i = 0; i < FRAMES; i++)
        {
            void* room = nullptr;
            if (kos_eth_tx_take(&g_eth.port, &room) < 0)
            {
                return false;
            }
            memcpy(room, g_eth.out, 14u);
            if (kos_eth_tx_give(&g_eth.port, room, KOS_ETH_FRAME_MAX) != 0)
            {
                return false;
            }
        }
        return true;
    }
}

int main(int, char**)
{
    struct kickos::apps::Lives volatile* const lives
        = static_cast<struct kickos::apps::Lives volatile*>(kos_window_addr(kos_grant_mem("/shm/lives")));
    uint32_t const life = lives->whole;

    if (life != 0u and sending())
    {
        lives->busy = lives->busy + 1u;
    }
    if (kos_notify_bind(kos_grant_notify("/init/events")) != 0 or g_eth.open_looped(0u, FRAMES, FRAMES) != 0
        or not g_eth.send(100u, life) or not g_eth.comes(100u, life))
    {
        harness.check(false, "a life has its port back");
        return 1;
    }
    if (life != 0u and life < kickos::apps::LIVES)
    {
        lives->back_ns[life] = g_eth.now() - lives->crashed_ns;
    }
    for (uint32_t i = 0; i < 200u; i++)
    {
        uint32_t const len = g_eth.SHORTEST + (life * 200u + i) % (KOS_ETH_FRAME_MAX - g_eth.SHORTEST);
        if (not g_eth.send(len, i) or not g_eth.comes(len, i))
        {
            harness.check(false, "a life moves its frames whole");
            return 1;
        }
    }
    lives->whole = life + 1u;
    if (not frames_give())
    {
        harness.check(false, "a life fills its transmit ring");
        return 1;
    }
    g_eth.spin(life * 97u); // at another point of the frames each time
    lives->crashed_ns = g_eth.now();
    __builtin_trap();
}
