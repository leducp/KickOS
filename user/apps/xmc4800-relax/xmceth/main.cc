// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// ETH0 of the XMC4800 Relax kit, whose PHY returns what it is sent, so no cable is needed. The arms that aim the
// controller's DMA write its descriptors by hand (XMC4700/XMC4800 Reference Manual V1.3, Tables 15-19 to 15-28), and
// those on the PHY and the counters its registers, which only a driver that is wrong does.

#include <kickos/apps/eth_loopback.h>

#include <stdint.h>
#include <string.h>

namespace
{
    constexpr uintptr_t MII_ADDRESS = 0x0010;
    constexpr uintptr_t MII_DATA = 0x0014;
    constexpr uintptr_t MMC_CONTROL = 0x0100;
    constexpr uintptr_t TRANSMIT_POLL_DEMAND = 0x1004;
    constexpr uintptr_t STATUS = 0x1014;
    constexpr uintptr_t INTERRUPT_ENABLE = 0x101C;
    constexpr uint32_t STATUS_RI = 1u << 6;
    constexpr uint32_t OWN = 1u << 31;
    constexpr uint32_t PORT9 = 0x48028900u; // Pn_OUT, which any store writes (Table 26-3)
    constexpr uint32_t FLASH = 0x0C000000u;

    constexpr uint8_t STRANGER[KOS_ETH_ADDR_LEN] = {0x02, 0x58, 0x4D, 0x43, 0x00, 0x02};

    kickos::apps::ArmCount harness("xmceth");
    kickos::apps::EthLoopback g_eth
        = {harness, "xmceth", {0x02, 0x58, 0x4D, 0x43, 0x00, 0x01}, {STATUS, INTERRUPT_ENABLE, STATUS_RI}};
    // In this task's memory, and in no block of ETH0's.
    alignas(4) uint8_t g_outside[KOS_ETH_FRAME_MAX + 18u];

    constexpr uint32_t DEPTH = kickos::apps::EthLoopback::DEPTH;
    constexpr uint32_t SHORTEST = kickos::apps::EthLoopback::SHORTEST;

    void close()
    {
        (void)kos_eth_close(&g_eth.port);
    }

    int64_t now()
    {
        return kos_monotonic_now().ns;
    }

    // -------------------------------------------------------------------------------------------------
    // Coalescing.

    // From a frame there in its slot to the wake it raises: the mean and the worst in us, over frames sent at every
    // phase of the watchdog's clock. False for one that is not told.
    bool time_to_a_wake(uint32_t* mean, uint32_t* worst)
    {
        constexpr uint32_t FRAMES = 200u;
        int64_t sum = 0;
        int64_t most = 0;
        for (uint32_t i = 0; i < FRAMES; i++)
        {
            (void)g_eth.drain(1000);
            uint32_t volatile const* const slot
                = reinterpret_cast<uint32_t volatile*>(g_eth.port.memory + 16u * g_eth.port.rx.next);
            g_eth.spin(i * 7u % 61u);
            if (not g_eth.send(SHORTEST, i))
            {
                return false;
            }
            while ((slot[0] & OWN) != 0u)
            {
            }
            int64_t const from = now();
            if (not g_eth.told(5000))
            {
                return false;
            }
            int64_t const took = now() - from;
            sum += took;
            if (took > most)
            {
                most = took;
            }
        }
        *mean = static_cast<uint32_t>(sum / FRAMES / 1000);
        *worst = static_cast<uint32_t>(most / 1000);
        return true;
    }

    // The timer ends up to a step early, 3.56 us. `at_once` is the way to the thread, the mean with no time to wait for,
    // which a call for 0 us measures.
    bool a_time_is_kept(uint32_t usecs, uint32_t* at_once)
    {
        struct kos_eth_coalesce set = {0u, usecs, 0u, 0u};
        uint32_t mean = 0;
        uint32_t worst = 0;
        if (g_eth.open_looped(set) != 0 or kos_eth_coalesce_get(&g_eth.port, &set) != 0
            or not time_to_a_wake(&mean, &worst))
        {
            return false;
        }
        char msg[96];
        ksnprintf(msg, sizeof(msg), "[xmceth] a time of %u us, set as %u: %u us, %u at worst\n",
                  static_cast<unsigned>(usecs), static_cast<unsigned>(set.rx_usecs), static_cast<unsigned>(mean),
                  static_cast<unsigned>(worst));
        kos::print(msg);
        if (usecs == 0u)
        {
            *at_once = mean;
            return worst <= 25u;
        }
        return mean + 4u >= *at_once + set.rx_usecs and worst <= set.rx_usecs + 25u;
    }

    // Keeps the transmit ring full of frames nobody takes, and counts the wakes of its refusals.
    uint32_t wakes_to_send(uint32_t frames)
    {
        uint32_t waits = 0;
        g_eth.frame_make(g_eth.out, 1000u, 1u, STRANGER);
        for (uint32_t i = 0; i < frames;)
        {
            int32_t const rc = kos_eth_send(&g_eth.port, g_eth.out, 1000u);
            if (rc == -KOS_EAGAIN)
            {
                waits++;
                if (not g_eth.told(5000))
                {
                    return 0u;
                }
            }
            else if (rc != 1000)
            {
                return 0u;
            }
            else
            {
                i++;
            }
        }
        return waits;
    }

    // With all rooms but two kept, the count is never reached: the ring that runs empty tells of the room.
    bool told_of_an_empty_ring()
    {
        kos::sleep_for(std::chrono::milliseconds{2}); // the frames of the run before leave
        void* kept[DEPTH - 2] = {};
        for (void*& room : kept)
        {
            if (kos_eth_tx_take(&g_eth.port, &room) < 0)
            {
                return false;
            }
        }
        uint32_t const wakes = wakes_to_send(200u);
        harness.note_rc("wakes for 200 frames, two at a time", wakes);
        bool const told = wakes >= 90u;
        for (void* room : kept)
        {
            if (kos_eth_tx_give(&g_eth.port, room, 0u) != 0)
            {
                return false;
            }
        }
        return told;
    }

    // Changes the coalescing with frames under way.
    bool changed_under_traffic()
    {
        struct kos_eth_coalesce const settings[]
            = {{8u, 0u, 0u, 0u}, {0u, 0u, 4u, 0u}, {0u, 50u, 0u, 0u}, {4u, 100u, 8u, 0u}, {0u, 0u, 0u, 0u}};
        uint32_t sent = 0;
        uint32_t came = 0;
        for (uint32_t round = 0; round < 500u; round++)
        {
            for (uint32_t i = 0; i < 6u; i++)
            {
                if (not g_eth.send(SHORTEST + sent % 200u, sent))
                {
                    return false;
                }
                sent++;
            }
            g_eth.spin(round * 13u % 400u);
            struct kos_eth_coalesce set = settings[round % 5u];
            if (kos_eth_coalesce_set(&g_eth.port, &set) != 0)
            {
                return false;
            }
            while (came < sent)
            {
                if (not g_eth.comes(SHORTEST + came % 200u, came))
                {
                    harness.note_rc("the frame", static_cast<int64_t>(came));
                    return false;
                }
                came++;
            }
        }
        return g_eth.port.rx_errors + g_eth.port.tx_errors == 0u;
    }

    // -------------------------------------------------------------------------------------------------
    // The block and its PHY.

    // The counters of the block count from the reset on, and one at half its range may interrupt.
    bool counters_stay_quiet()
    {
        *g_eth.reg(MMC_CONTROL) = 1u << 4; // each to just under a half
        for (uint32_t i = 0; i < 40u; i++)
        {
            if (not g_eth.send(1000u, i) or not g_eth.comes(1000u, i))
            {
                return false;
            }
        }
        (void)g_eth.drain();
        return not g_eth.told(kickos::apps::EthLoopback::QUIET_US);
    }

    void phy_power_down()
    {
        *g_eth.reg(MII_DATA) = 1u << 11;
        *g_eth.reg(MII_ADDRESS) = 1u << 2 | 1u << 1 | 1u << 0; // PHY 0, register 0, a write
        kos::sleep_for(std::chrono::milliseconds{1});
    }

    bool never_written_over()
    {
        void const* frame = nullptr;
        for (uint32_t i = 0; i < 100u; i++)
        {
            if (not g_eth.send(SHORTEST, i) or not g_eth.told(kickos::apps::EthLoopback::QUIET_US)
                or kos_eth_rx_take(&g_eth.port, &frame) != static_cast<int32_t>(SHORTEST)
                or not g_eth.send(SHORTEST, i + 1u) or not g_eth.send(SHORTEST, i + 2u))
            {
                return false;
            }
            (void)g_eth.drain();
            g_eth.frame_make(g_eth.out, SHORTEST, i, g_eth.address);
            if (memcmp(frame, g_eth.out, SHORTEST) != 0 or kos_eth_rx_give(&g_eth.port, frame) != 0)
            {
                return false;
            }
        }
        return true;
    }

    // Over a receive ring of two frames with one of them kept.
    bool no_buffer_is_lost()
    {
        void const* kept = nullptr;
        if (not g_eth.send(SHORTEST, 1u) or not g_eth.told(kickos::apps::EthLoopback::QUIET_US)
            or kos_eth_rx_take(&g_eth.port, &kept) != static_cast<int32_t>(SHORTEST) or g_eth.drain() != 0)
        {
            return false;
        }
        bool const whole = g_eth.no_buffer_is_lost();
        return kos_eth_rx_give(&g_eth.port, kept) == 0 and whole;
    }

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
        close();
        g_eth.frame_make(g_outside, 200u, 6u, g_eth.address);
        int32_t rc = send_from(address_of(g_outside));
        harness.check(rc == 200 and memcmp(g_eth.in, g_outside, 200u) == 0, "nor one it sends");
        close();

        // The bus matrix gives ETH0 the two data memories alone (Table 3-1).
        uint32_t volatile* const out9 = reinterpret_cast<uint32_t volatile*>(PORT9);
        *out9 = 0x15u;
        aimed = receive_at(PORT9);
        harness.check(aimed.before == 200 and aimed.rc == 201 and aimed.after == 202 and *out9 == 0x15u,
                      "one aimed at a device goes nowhere, and the port goes on");
        *out9 = 0u;
        close();
        harness.check(g_eth.open_looped(0u) == 0, "and leaves nothing to the next open");
        close();
        for (uint32_t source : {PORT9, FLASH})
        {
            rc = send_from(source);
            int32_t const again = kos_eth_send(&g_eth.port, g_eth.out, 100u);
            close();
            harness.check(rc == -KOS_EIO and again == -KOS_EIO and g_eth.open_looped(0u) == 0 and g_eth.send(99u, 4u)
                              and g_eth.comes(99u, 4u),
                          "a frame sent from outside them stops the controller until the next open");
            close();
        }
    }
}

int main(int, char**)
{
    harness.check(kos_notify_bind(kos_grant_notify("/init/events")) == 0, "the notification");

    struct kos_eth_link_state link = {};
    harness.check(g_eth.open_looped(0u) == 0 and kos_eth_link(&g_eth.port, &link) == 0 and link.up == 1u
                      and link.mbps == 100u,
                  "the port opens over the PHY's loopback");
    harness.check(g_eth.every_length(), "a frame of every length comes back whole");
    harness.check(g_eth.padded(), "a short one is padded with zeroes to 60 bytes");
    harness.check(g_eth.send(SHORTEST, 1u, STRANGER) and g_eth.drain() == 0, "one for another station is not heard");
    harness.check(counters_stay_quiet(), "the counters of the block raise nothing");
    phy_power_down();
    close();
    harness.check(g_eth.open_looped(0u) == 0 and g_eth.send(SHORTEST, 1u) and g_eth.comes(SHORTEST, 1u),
                  "an open wakes a PHY that was left powered down");
    close();
    harness.check(g_eth.open_looped(0u, DEPTH / 2u) == 0 and g_eth.full_ring()
                      and g_eth.port.rx_errors + g_eth.port.tx_errors == 0u,
                  "a full transmit ring tells of its room, and no frame is lost");
    harness.check(g_eth.no_send_is_lost(), "no frame is left behind, given as the last one ends");
    close();
    harness.check(g_eth.open_looped(0u, DEPTH, 1u) == 0 and never_written_over(),
                  "a receive ring of one writes over no frame that is lent");
    harness.check(no_buffer_is_lost(), "nor loses one that comes as its buffer does");
    close();
    harness.check(g_eth.open_looped({}, DEPTH, DEPTH, KOS_ETH_LOOP_MAC) == 0 and g_eth.every_length(),
                  "the MAC loops over RMII too");
    close();

    harness.check(g_eth.open_looped(4u) == 0 and g_eth.frames_to_a_wake(DEPTH) == 4u and g_eth.drain() == 4
                      and g_eth.frames_to_a_wake(DEPTH) == 4u,
                  "a count of 4 interrupts with the fourth frame");
    close();
    harness.check(g_eth.open_looped(DEPTH) == 0 and g_eth.counted_short_of_buffers(),
                  "a count past the buffers left interrupts with the last of them at the latest");
    close();
    harness.check(g_eth.open_looped(DEPTH) == 0 and g_eth.count_made_smaller(),
                  "a smaller count holds from the next frame on, and loses none");
    close();
    uint32_t at_once = 0;
    for (uint32_t usecs : {0u, 20u, 50u, 200u, 5000u})
    {
        harness.check(a_time_is_kept(usecs, &at_once), "a frame is told at its time, not before and not later");
        close();
    }
    struct kos_eth_coalesce both = {4u, 500u, 0u, 0u};
    harness.check(g_eth.open_looped(both) == 0 and g_eth.send(SHORTEST, 1u) and g_eth.send(SHORTEST, 2u)
                      and g_eth.send(SHORTEST, 3u) and not g_eth.told(300) and g_eth.send(SHORTEST, 4u)
                      and g_eth.told(100) and g_eth.drain() == 4,
                  "a count beside a time interrupts ahead of it");
    struct kos_eth_coalesce timed = {0u, 0u, 0u, 100u};
    harness.check(kos_eth_coalesce_set(&g_eth.port, &timed) == -KOS_ENOTSUP, "a time for sent frames is refused");
    close();

    harness.check(g_eth.open_looped(0u) == 0 and wakes_to_send(800u) >= 700u, "each frame sent tells of its room");
    close();
    struct kos_eth_coalesce sent = {0u, 0u, 4u, 0u};
    harness.check(g_eth.open_looped(sent) == 0, "sent frames are counted");
    uint32_t const wakes = wakes_to_send(800u);
    harness.note_rc("wakes for 800 frames", wakes);
    harness.check(wakes >= 150u and wakes <= 200u, "and tell of room four at a time");
    harness.check(told_of_an_empty_ring(), "or as the ring runs empty");
    close();
    harness.check(g_eth.open_looped(0u) == 0 and changed_under_traffic(),
                  "the coalescing changes under traffic, and no frame is lost");
    close();

    reach();

    if (g_eth.open_looped(0u) == 0)
    {
        g_eth.figures();
    }
    close();
    return harness.verdict();
}
