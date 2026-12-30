// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What a looped-back port over a Synopsys DesignWare MAC is asked beside eth_loopback.h: its coalescing, its counters
// and its shortest receive ring. A few arms write registers of the block (XMC4700/XMC4800 Reference Manual V1.3, 15.6)
// or read a descriptor, which only a driver that is wrong does.

#ifndef KICKOS_APPS_DW_MAC_LOOPBACK_H
#define KICKOS_APPS_DW_MAC_LOOPBACK_H

#include <kickos/apps/eth_loopback.h>

#include <stdint.h>
#include <string.h>

namespace kickos::apps
{
    constexpr EthEvents DW_MAC_EVENTS = {0x1014, 0x101C, 1u << 6, 16u}; // STATUS, INTERRUPT_ENABLE, RI

    struct DwMacLoopback
    {
        static constexpr uintptr_t MII_ADDRESS = 0x0010;
        static constexpr uintptr_t MII_DATA = 0x0014;
        static constexpr uintptr_t MMC_CONTROL = 0x0100;
        static constexpr uint32_t DEPTH = EthLoopback::DEPTH;
        static constexpr uint32_t SHORTEST = EthLoopback::SHORTEST;

        static constexpr struct kos_eth_coalesce SETTINGS[]
            = {{8u, 0u, 0u, 0u}, {0u, 0u, 4u, 0u}, {0u, 50u, 0u, 0u}, {4u, 100u, 8u, 0u}, {0u, 0u, 0u, 0u}};

        EthLoopback& eth;
        uint8_t stranger[KOS_ETH_ADDR_LEN]; // an address that is not the port's

        void close()
        {
            (void)kos_eth_close(&eth.port);
        }

        // With all rooms but two kept, the count is never reached: the ring that runs empty tells of the room.
        bool told_of_an_empty_ring()
        {
            kos::sleep_for(std::chrono::milliseconds{2}); // the frames of the run before leave
            void* kept[DEPTH - 2] = {};
            for (void*& room : kept)
            {
                if (kos_eth_tx_take(&eth.port, &room) < 0)
                {
                    return false;
                }
            }
            uint32_t const wakes = eth.wakes_to_send(200u, stranger);
            eth.harness.note_rc("wakes for 200 frames, two at a time", wakes);
            bool const told = wakes >= 90u;
            for (void* room : kept)
            {
                if (kos_eth_tx_give(&eth.port, room, 0u) != 0)
                {
                    return false;
                }
            }
            return told;
        }

        // The counters of the block count from the reset on, and one at half its range may interrupt.
        bool counters_stay_quiet()
        {
            *eth.reg(MMC_CONTROL) = 1u << 4; // each to just under a half
            for (uint32_t i = 0; i < 40u; i++)
            {
                if (not eth.send(1000u, i) or not eth.comes(1000u, i))
                {
                    return false;
                }
            }
            (void)eth.drain();
            return not eth.told(EthLoopback::QUIET_US);
        }

        void phy_power_down()
        {
            *eth.reg(MII_DATA) = 1u << 11;
            *eth.reg(MII_ADDRESS) = 1u << 2 | 1u << 1 | 1u << 0; // PHY 0, register 0, a write
            kos::sleep_for(std::chrono::milliseconds{1});
        }

        bool never_written_over()
        {
            void const* frame = nullptr;
            for (uint32_t i = 0; i < 100u; i++)
            {
                if (eth.send_and_take(SHORTEST, i, &frame) != static_cast<int32_t>(SHORTEST)
                    or not eth.send(SHORTEST, i + 1u) or not eth.send(SHORTEST, i + 2u))
                {
                    return false;
                }
                (void)eth.drain();
                eth.frame_make(eth.out, SHORTEST, i, eth.address);
                if (memcmp(frame, eth.out, SHORTEST) != 0 or kos_eth_rx_give(&eth.port, frame) != 0)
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
            if (eth.send_and_take(SHORTEST, 1u, &kept) != static_cast<int32_t>(SHORTEST) or eth.drain() != 0)
            {
                return false;
            }
            bool const whole = eth.no_buffer_is_lost();
            return kos_eth_rx_give(&eth.port, kept) == 0 and whole;
        }

        // From a closed port to a closed port.
        void coalescing()
        {
            ArmCount& harness = eth.harness;
            harness.check(eth.open_looped(4u) == 0 and eth.frames_to_a_wake(DEPTH) == 4u and eth.drain() == 4
                              and eth.frames_to_a_wake(DEPTH) == 4u,
                          "a count of 4 interrupts with the fourth frame");
            close();
            harness.check(eth.open_looped(DEPTH) == 0 and eth.counted_short_of_buffers(),
                          "a count past the buffers left interrupts with the last of them at the latest");
            close();
            harness.check(eth.open_looped(DEPTH) == 0 and eth.count_made_smaller(),
                          "a smaller count holds from the next frame on, and loses none");
            close();
            uint32_t at_once = 0;
            for (uint32_t usecs : {0u, 20u, 50u, 200u, 5000u})
            {
                harness.check(eth.a_time_is_kept(usecs, &at_once), "a frame is told at its time, not before and not later");
                close();
            }
            struct kos_eth_coalesce both = {4u, 500u, 0u, 0u};
            harness.check(eth.open_looped(both) == 0 and eth.send(SHORTEST, 1u) and eth.send(SHORTEST, 2u)
                              and eth.send(SHORTEST, 3u) and kos_eth_coalesce_get(&eth.port, &both) == 0
                              and not eth.told(both.rx_usecs / 2u) and eth.send(SHORTEST, 4u) and eth.told(50) and eth.drain() == 4,
                          "a count beside a time interrupts ahead of it");
            struct kos_eth_coalesce timed = {0u, 0u, 0u, 100u};
            harness.check(kos_eth_coalesce_set(&eth.port, &timed) == -KOS_ENOTSUP, "a time for sent frames is refused");
            close();

            harness.check(eth.open_looped(0u) == 0 and eth.wakes_to_send(800u, stranger) >= 700u, "each frame sent tells of its room");
            close();
            struct kos_eth_coalesce sent = {0u, 0u, 4u, 0u};
            harness.check(eth.open_looped(sent) == 0, "sent frames are counted");
            uint32_t const wakes = eth.wakes_to_send(800u, stranger);
            harness.note_rc("wakes for 800 frames", wakes);
            harness.check(wakes >= 150u and wakes <= 200u, "and tell of room four at a time");
            harness.check(told_of_an_empty_ring(), "or as the ring runs empty");
            close();
            harness.check(eth.open_looped(0u) == 0 and eth.changed_under_traffic(SETTINGS),
                          "the coalescing changes under traffic, and no frame is lost");
            close();
        }
    };
}

#endif
