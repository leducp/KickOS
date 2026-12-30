// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The ENET of the Teensy 4.1, whose PHY returns what it is sent, so no cable is needed. The first life puts the port
// through its arms and says what is on the cable, if there is one. Each life then dies with a ring of the longest frames
// to send, by a fault or by its return: the return has no fault to print, so the next life comes while they are sent.

#include <kickos/apps/eth_loopback.h>

#include "lives.h"

#include <stdint.h>
#include <string.h>

namespace
{
    constexpr uintptr_t EIR = 0x004;
    constexpr uintptr_t EIMR = 0x008;
    constexpr uintptr_t TDAR = 0x014;
    constexpr uintptr_t MMFR = 0x040;
    constexpr uintptr_t MSCR = 0x044;
    constexpr uint32_t EIR_RXF = 1u << 25;
    constexpr uint32_t EIR_MII = 1u << 23;
    constexpr uint32_t PHY_ADDRESS = 0u;
    constexpr uint32_t NO_MEMORY = 0x20300000u; // reserved (IMXRT1060RM Rev. 3, Table 3-1)
    constexpr uint16_t FRAMES = 74;             // 9 ms on the wire

    constexpr uint8_t STRANGER[KOS_ETH_ADDR_LEN] = {0x02, 0x54, 0x34, 0x31, 0x00, 0x02};

    // Times the ENET counts for each direction, its frames beside them.
    constexpr struct kos_eth_coalesce SETTINGS[]
        = {{8u, 300u, 0u, 0u}, {0u, 0u, 4u, 0u}, {0u, 50u, 0u, 100u}, {4u, 100u, 8u, 200u}, {0u, 0u, 0u, 0u}};

    kickos::apps::ArmCount harness("teensyeth");
    kickos::apps::EthLoopback g_eth = {harness, "teensyeth", {0x02, 0x54, 0x34, 0x31, 0x00, 0x01},
                                       {EIR, EIMR, EIR_RXF, 32u}, KOS_ETH_LOOP_PHY, 5u};

    constexpr uint32_t DEPTH = kickos::apps::EthLoopback::DEPTH;
    constexpr uint32_t SHORTEST = kickos::apps::EthLoopback::SHORTEST;

    void close()
    {
        (void)kos_eth_close(&g_eth.port);
    }

    uint32_t volatile& enet(uintptr_t offset)
    {
        uint8_t volatile* const regs = static_cast<uint8_t volatile*>(kos_window_addr(kos_grant_mmio("/raw/enet")));
        return *reinterpret_cast<uint32_t volatile*>(regs + offset);
    }

    // Past the class, for a port that does not open: -1 for an access that does not end.
    int32_t phy_read(uint32_t at)
    {
        enet(EIR) = EIR_MII;
        enet(MMFR) = 1u << 30 | 2u << 28 | PHY_ADDRESS << 23 | at << 18 | 2u << 16;
        for (uint32_t i = 0; i < 10u; i++)
        {
            kos::sleep_for(std::chrono::microseconds{50});
            if ((enet(EIR) & EIR_MII) != 0u)
            {
                return static_cast<int32_t>(enet(MMFR) & 0xFFFFu);
            }
        }
        return -1;
    }

    // What the PHY says of itself after an open that answered `rc`: its name, its state and its two registers of its own.
    void phy_print(int32_t rc)
    {
        harness.note_rc("the open over the loopback answers", rc);
        if (rc != 0)
        {
            harness.note_rc("the ENET turns on with", kos_periph_enable(0u));
            enet(MSCR) = 1u << 8 | 26u << 1; // 2.4 MHz of 132
        }
        char msg[128];
        ksnprintf(msg, sizeof(msg), "[teensyeth] the PHY: 2: %x, 3: %x, 0: %x, 1: %x, 16: %x, 22: %x, 23: %x\n",
                  static_cast<unsigned>(phy_read(2u)), static_cast<unsigned>(phy_read(3u)),
                  static_cast<unsigned>(phy_read(0u)), static_cast<unsigned>(phy_read(1u)),
                  static_cast<unsigned>(phy_read(16u)), static_cast<unsigned>(phy_read(22u)),
                  static_cast<unsigned>(phy_read(23u)));
        kos::print(msg);
    }

    void coalescing()
    {
        harness.check(g_eth.open_looped(4u) == 0 and g_eth.frames_to_a_wake(DEPTH) == 4u and g_eth.drain() == 4
                          and g_eth.frames_to_a_wake(DEPTH) == 4u,
                      "a count of 4 interrupts with the fourth frame");
        close();
        harness.check(g_eth.open_looped(DEPTH) == 0 and g_eth.count_made_smaller(),
                      "a smaller count holds from the next frame on, and loses none");
        close();
        uint32_t at_once = 0;
        for (uint32_t usecs : {0u, 20u, 50u, 200u, 1000u})
        {
            harness.check(g_eth.a_time_is_kept(usecs, &at_once, 50u),
                          "a frame is told at its time, not before and not later");
            close();
        }
        struct kos_eth_coalesce both = {4u, 500u, 0u, 0u};
        harness.check(g_eth.open_looped(both) == 0 and g_eth.send(SHORTEST, 1u) and g_eth.send(SHORTEST, 2u)
                          and g_eth.send(SHORTEST, 3u) and not g_eth.told(250) and g_eth.send(SHORTEST, 4u)
                          and g_eth.told(100) and g_eth.drain() == 4,
                      "a count beside a time interrupts ahead of it");
        close();

        harness.check(g_eth.open_looped(0u) == 0 and g_eth.wakes_to_send(800u, STRANGER) >= 700u,
                      "each frame sent tells of its room");
        close();
        struct kos_eth_coalesce sent = {0u, 0u, 4u, 0u};
        int32_t rc = g_eth.open_looped(sent);
        uint32_t wakes = g_eth.wakes_to_send(800u, STRANGER);
        harness.note_rc("wakes for 800 frames, four at a time", wakes);
        harness.check(rc == 0 and wakes >= 150u and wakes <= 200u, "a count of sent frames tells of room four at a time");
        close();
        sent = {0u, 0u, 0u, 200u};
        rc = g_eth.open_looped(sent);
        wakes = g_eth.wakes_to_send(800u, STRANGER);
        harness.note_rc("wakes for 800 frames, by a time of 200 us", wakes);
        harness.check(rc == 0 and wakes >= 200u and wakes <= 450u, "and a time does, before the ring is empty");
        close();
        harness.check(g_eth.open_looped(0u) == 0 and g_eth.changed_under_traffic(SETTINGS),
                      "the coalescing changes under traffic, and no frame is lost");
        close();
    }

    // Opens the port with no address given, and says which it has.
    int32_t open_unnamed(uint8_t* held)
    {
        struct kos_eth_config cfg = {};
        cfg.notify = kos_grant_notify("/init/events");
        cfg.rx_count = DEPTH;
        cfg.tx_count = DEPTH;
        int32_t const rc = kos_eth_open(&g_eth.port, "/dev/eth0", &cfg);
        if (rc != 0)
        {
            return rc;
        }
        return kos_eth_mac(&g_eth.port, held);
    }

    // The first open of all: whatever it finds, the boot left there.
    void fused_address()
    {
        uint8_t held[KOS_ETH_ADDR_LEN] = {};
        harness.note_rc("the first open answers", open_unnamed(held));
        char msg[80];
        ksnprintf(msg, sizeof(msg), "[teensyeth] the board's own address: %x:%x:%x:%x:%x:%x\n", held[0], held[1], held[2],
                  held[3], held[4], held[5]);
        kos::print(msg);
        // PJRC's prefix.
        harness.check(held[0] == 0x04u and held[1] == 0xE9u and held[2] == 0xE5u, "an open that gives no address has the board's");
        close();
    }

    // The ENET holds the last one through the close.
    bool address_is_kept()
    {
        uint8_t held[KOS_ETH_ADDR_LEN] = {};
        return open_unnamed(held) == 0 and memcmp(held, g_eth.address, sizeof(held)) == 0;
    }

    // Prints what an open port with no loop finds on its cable within 5 s, and how soon a second open has it back.
    void cable()
    {
        int64_t from = g_eth.now();
        struct kos_eth_link_state link = {};
        while (kos_eth_link(&g_eth.port, &link) == 0 and link.up == 0u and g_eth.now() - from < 5000000000)
        {
            kos::sleep_for(std::chrono::milliseconds{20});
        }
        if (link.up == 0u)
        {
            kos::print("[teensyeth] no link: no cable, or nothing at its end\n");
            return;
        }
        int64_t const up = g_eth.now() - from;
        close();
        struct kos_eth_config cfg = {};
        cfg.rx_count = DEPTH;
        cfg.tx_count = DEPTH;
        from = g_eth.now();
        (void)g_eth.open(cfg);
        struct kos_eth_link_state again = {};
        (void)kos_eth_link(&g_eth.port, &again);
        int64_t const back = g_eth.now() - from;
        char msg[128];
        ksnprintf(msg, sizeof(msg), "[teensyeth] a link at %u Mbit/s, duplex %u, after %u ms; a second open: up %u, in %u us\n",
                  static_cast<unsigned>(link.mbps), static_cast<unsigned>(link.full_duplex),
                  static_cast<unsigned>(up / 1000000), static_cast<unsigned>(again.up),
                  static_cast<unsigned>(back / 1000));
        kos::print(msg);
    }

    void first_life()
    {
        fused_address();
        struct kos_eth_link_state link = {};
        int32_t const rc = g_eth.open_looped(0u);
        phy_print(rc);
        harness.check(rc == 0 and kos_eth_link(&g_eth.port, &link) == 0 and link.up == 1u and link.mbps == 100u,
                      "the port opens over the PHY's loopback");
        harness.check(g_eth.every_length(), "a frame of every length comes back whole");
        harness.check(g_eth.padded(), "a short one is padded with zeroes to 60 bytes");
        harness.check(g_eth.send(SHORTEST, 1u, STRANGER) and g_eth.drain() == 0, "one for another station is not heard");
        close();
        harness.check(g_eth.open_looped(0u, DEPTH / 2u) == 0 and g_eth.full_ring()
                          and g_eth.port.rx_errors + g_eth.port.tx_errors == 0u,
                      "a full transmit ring tells of its room, and no frame is lost");
        harness.check(g_eth.no_send_is_lost(), "no frame is left behind, given as the last one ends");
        close();
        harness.check(g_eth.open_looped(0u, DEPTH, 1u) == 0 and g_eth.no_buffer_is_lost(),
                      "nor one that comes as its buffer does");
        close();
        struct kos_eth_config in_mac = {};
        in_mac.rx_count = DEPTH;
        in_mac.tx_count = DEPTH;
        in_mac.loopback = KOS_ETH_LOOP_MAC;
        harness.check(g_eth.open(in_mac) == -KOS_ENOTSUP, "a loopback in the MAC is refused over RMII");
        coalescing();
        if (g_eth.open_looped(0u) == 0)
        {
            g_eth.figures();
        }
        close();
        harness.check(address_is_kept(), "and after another address, the last one");
        harness.check(kos_eth_link(&g_eth.port, &link) == 0 and link.up == 0u
                          and kos_eth_send(&g_eth.port, g_eth.out, SHORTEST) == -KOS_ENETDOWN,
                      "with no loop the link is made anew, and nothing is sent before");
        cable();
        close();
    }

    // The ENET clears TDAR as it finds no frame left to send (41.5.1.5.4).
    bool sending()
    {
        return kos_periph_enable(0u) == 0 and (enet(TDAR) & 1u << 24) != 0u;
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

    // No manual says what a bus error comes from, so what this finds is printed and not judged.
    void beyond_memory()
    {
        if (g_eth.open_looped(0u) != 0)
        {
            return;
        }
        uint32_t volatile* const bd = reinterpret_cast<uint32_t volatile*>(g_eth.port.memory + 32u * DEPTH);
        bd[1] = NO_MEMORY;
        bd[2] = 0u;
        bd[4] = 0u;
        __asm volatile("dsb" ::: "memory");
        bd[0] = 1u << 31 | 1u << 27 | 1u << 26 | 200u; // R, L, TC
        __asm volatile("dsb" ::: "memory");
        enet(TDAR) = 1u << 24;
        kos::sleep_for(std::chrono::milliseconds{2});
        harness.note_rc("a frame sent from where there is no memory answers",
                        kos_eth_receive(&g_eth.port, g_eth.in, sizeof(g_eth.in)));
        close();
        harness.note_rc("and an open after it", g_eth.open_looped(0u));
        harness.note_rc("which moves a frame", g_eth.send(100u, 1u) and g_eth.comes(100u, 1u));
        close();
    }
}

int main(int, char**)
{
    struct kickos::apps::Lives volatile* const lives
        = static_cast<struct kickos::apps::Lives volatile*>(kos_window_addr(kos_grant_mem("/shm/lives")));
    uint32_t const life = lives->started;
    lives->started = life + 1u;

    if (life != 0u and sending())
    {
        lives->busy = lives->busy + 1u;
    }
    if (kos_notify_bind(kos_grant_notify("/init/events")) != 0)
    {
        harness.check(false, "the notification");
        return 1;
    }
    if (life == 0u)
    {
        first_life();
        lives->arms = harness.arms();
        lives->failures = harness.failures();
    }
    if (g_eth.open_looped(0u, FRAMES) != 0 or not g_eth.send(100u, life) or not g_eth.comes(100u, life))
    {
        harness.check(false, "a life has its port back");
        return 1;
    }
    if (life != 0u and life < kickos::apps::LIVES)
    {
        lives->back_ns[life] = g_eth.now() - lives->died_ns;
    }
    for (uint32_t i = 0; i < 200u; i++)
    {
        uint32_t const len = SHORTEST + (life * 200u + i) % (KOS_ETH_FRAME_MAX - SHORTEST);
        if (not g_eth.send(len, i) or not g_eth.comes(len, i))
        {
            harness.check(false, "a life moves its frames whole");
            return 1;
        }
    }
    if (life + 1u == kickos::apps::LIVES)
    {
        close();
        beyond_memory();
        lives->whole = lives->whole + 1u;
        return 0;
    }
    if (not frames_give())
    {
        harness.check(false, "a life fills its transmit ring");
        return 1;
    }
    lives->whole = lives->whole + 1u;
    g_eth.spin(life * 97u); // at another point of the frames each time
    lives->died_ns = g_eth.now();
    if ((life & 1u) == 0u)
    {
        __builtin_trap();
    }
    return 0;
}
