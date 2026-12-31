// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// An Ethernet port that returns what it is sent, in its PHY or in the MAC, so no cable is needed: what every board with one is asked, over
// <kickos/driver/eth.h> alone. The figures at its end are printed, and nothing judges them.

#ifndef KICKOS_APPS_ETH_LOOPBACK_H
#define KICKOS_APPS_ETH_LOOPBACK_H

#include <kickos/driver/eth.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <kickos/apps/arm_count.h>

#include <initializer_list>
#include <stdint.h>
#include <string.h>

namespace kickos::apps
{
    // Where the controller tells of a received frame, for the time from its interrupt to the thread.
    struct EthEvents
    {
        uintptr_t status;
        uintptr_t mask; // 0 there keeps the line low
        uint32_t received;
        uint32_t descriptor_bytes; // of one slot, whose first word has CONTROLLERS set while the controller owns it
    };

    // One per program, whose composition watches /dev/eth0.
    struct EthLoopback
    {
        static constexpr uint16_t DEPTH = 8;
        static constexpr uint32_t SHORTEST = 60u;
        // Longer than the longest frame takes there and back.
        static constexpr int64_t QUIET_US = 2000;
        static constexpr uint32_t CONTROLLERS = 1u << 31;

        ArmCount& harness;
        char const* name;
        uint8_t address[KOS_ETH_ADDR_LEN];
        EthEvents events;
        uint8_t loopback = KOS_ETH_LOOP_PHY; // an enum kos_eth_loopback, for the opens that name none
        uint32_t pace = 1u; // turns of spin() to a point of POINTS: more on a faster core

        struct kos_eth port = {};
        kos_cap_t notify = KOS_CAP_NONE;
        uint32_t event = 0; // what the port raises
        uint8_t* block = nullptr; // the controller's memory, the same at every open
        alignas(8) uint8_t out[KOS_ETH_FRAME_MAX + 1u] = {};
        alignas(8) uint8_t in[KOS_ETH_FRAME_MAX + 1u] = {};

        uint32_t volatile* reg(uintptr_t offset)
        {
            return reinterpret_cast<uint32_t volatile*>(port.regs + offset);
        }

        bool told(int64_t usecs)
        {
            kos_monotonic_t const until = kos_after(kos_monotonic_now(), kos_us(usecs));
            return kos_notify_wait(notify, event, until, nullptr) == 0;
        }

        // Takes every frame there is until nothing more is raised for a while. How many frames, or a refusal.
        int32_t drain(int64_t usecs = QUIET_US)
        {
            int32_t frames = 0;
            uint32_t empty = 0;
            while (empty < 1000u) // a line that never comes down wakes for good
            {
                int32_t const rc = kos_eth_receive(&port, in, sizeof(in));
                if (rc == -KOS_EAGAIN)
                {
                    if (not told(usecs))
                    {
                        return frames;
                    }
                    empty++;
                }
                else if (rc < 0)
                {
                    return rc;
                }
                else
                {
                    frames++;
                    empty = 0;
                }
            }
            return -KOS_EIO;
        }

        int32_t open(struct kos_eth_config cfg)
        {
            notify = kos_grant_notify("/self/events");
            event = kos_grant_watch("/dev/eth0");
            memcpy(cfg.mac, address, sizeof(address));
            int32_t const rc = kos_eth_open(&port, "/dev/eth0", &cfg);
            if (rc != 0)
            {
                return rc;
            }
            block = port.memory;
            return drain();
        }

        int32_t open_looped(struct kos_eth_coalesce const& coalesce, uint16_t tx_count = DEPTH, uint16_t rx_count = DEPTH)
        {
            return open_looped(coalesce, tx_count, rx_count, loopback);
        }

        int32_t open_looped(struct kos_eth_coalesce const& coalesce, uint16_t tx_count, uint16_t rx_count, uint8_t where)
        {
            struct kos_eth_config cfg = {};
            cfg.rx_count = rx_count;
            cfg.tx_count = tx_count;
            cfg.loopback = where;
            cfg.coalesce = coalesce;
            return open(cfg);
        }

        int32_t open_looped(uint32_t rx_frames, uint16_t tx_count = DEPTH, uint16_t rx_count = DEPTH)
        {
            struct kos_eth_coalesce coalesce = {};
            coalesce.rx_frames = rx_frames;
            return open_looped(coalesce, tx_count, rx_count);
        }

        void frame_make(uint8_t* at, uint32_t len, uint32_t seed, uint8_t const* to)
        {
            memcpy(at, to, KOS_ETH_ADDR_LEN);
            memcpy(at + KOS_ETH_ADDR_LEN, address, KOS_ETH_ADDR_LEN);
            at[12] = 0x88;
            at[13] = 0xB5;
            for (uint32_t i = 14u; i < len; i++)
            {
                at[i] = static_cast<uint8_t>(seed * 31u + i * 7u + (i >> 8));
            }
        }

        bool send(uint32_t len, uint32_t seed, uint8_t const* to = nullptr)
        {
            if (to == nullptr)
            {
                to = address;
            }
            frame_make(out, len, seed, to);
            int32_t const rc = kos_eth_send(&port, out, len);
            if (rc != static_cast<int32_t>(len))
            {
                harness.note_rc("kos_eth_send", rc);
                return false;
            }
            return true;
        }

        // Whether the frame of `seed` comes next, in time.
        bool comes(uint32_t len, uint32_t seed)
        {
            int32_t rc = kos_eth_receive(&port, in, sizeof(in));
            while (rc == -KOS_EAGAIN)
            {
                if (not told(QUIET_US))
                {
                    break;
                }
                rc = kos_eth_receive(&port, in, sizeof(in));
            }
            if (rc != static_cast<int32_t>(len))
            {
                harness.note_rc("kos_eth_receive", rc);
                return false;
            }
            frame_make(out, len, seed, address);
            return memcmp(in, out, len) == 0;
        }

        // Sends a frame that has to wake, and takes it. No event stands past the drain, so the wake is this frame's.
        int32_t send_and_take(uint32_t len, uint32_t seed, void const** frame)
        {
            (void)drain();
            if (not send(len, seed) or not told(QUIET_US))
            {
                return -KOS_EIO;
            }
            return kos_eth_rx_take(&port, frame);
        }

        // The next frame, whether it interrupts or not. An event that stands since the last frame wakes ahead of it.
        int32_t take(void const** frame)
        {
            int32_t rc = -KOS_EAGAIN;
            for (uint32_t i = 0; i < 3u and rc == -KOS_EAGAIN; i++)
            {
                (void)told(QUIET_US);
                rc = kos_eth_rx_take(&port, frame);
            }
            return rc;
        }

        bool every_length()
        {
            for (uint32_t len = SHORTEST; len <= KOS_ETH_FRAME_MAX; len++)
            {
                if (not send(len, len) or not comes(len, len))
                {
                    harness.note_rc("the length", static_cast<int64_t>(len));
                    return false;
                }
            }
            return true;
        }

        bool padded()
        {
            void const* frame = nullptr;
            if (send_and_take(20u, 3u, &frame) != static_cast<int32_t>(SHORTEST))
            {
                return false;
            }
            memcpy(in, frame, SHORTEST);
            (void)kos_eth_rx_give(&port, frame);
            for (uint32_t i = 20u; i < SHORTEST; i++)
            {
                if (in[i] != 0u)
                {
                    return false;
                }
            }
            return memcmp(in, out, 20u) == 0;
        }

        // Sends as fast as the ring takes them, with never more under way than the receive ring holds. Every frame there is
        // taken before the next is sent: a program slower than the wire finds the transmit ring full too.
        bool full_ring()
        {
            constexpr uint32_t FRAMES = 1000u;
            uint32_t sent = 0u;
            uint32_t came = 0u;
            uint32_t refused = 0u;
            frame_make(out, KOS_ETH_FRAME_MAX, 1u, address);
            while (came < FRAMES)
            {
                while (sent < FRAMES and sent - came < DEPTH)
                {
                    void* room = nullptr;
                    if (kos_eth_tx_take(&port, &room) < 0)
                    {
                        refused++;
                        break;
                    }
                    // Each room still holds this frame from its last use, but for the number.
                    uint8_t* const at = static_cast<uint8_t*>(room);
                    if (sent < DEPTH)
                    {
                        memcpy(at, out, KOS_ETH_FRAME_MAX);
                    }
                    at[14] = static_cast<uint8_t>(sent);
                    at[15] = static_cast<uint8_t>(sent >> 8);
                    if (kos_eth_tx_give(&port, room, KOS_ETH_FRAME_MAX) != 0)
                    {
                        return false;
                    }
                    sent++;
                }
                void const* frame = nullptr;
                int32_t len = kos_eth_rx_take(&port, &frame);
                if (len == -KOS_EAGAIN and not told(QUIET_US))
                {
                    harness.note_rc("no wake after the frame", static_cast<int64_t>(came));
                    return false;
                }
                while (len > 0)
                {
                    uint8_t const* const at = static_cast<uint8_t const*>(frame);
                    if (len != KOS_ETH_FRAME_MAX or at[14] != static_cast<uint8_t>(came)
                        or at[15] != static_cast<uint8_t>(came >> 8) or memcmp(at + 16, out + 16, 1502u) != 0)
                    {
                        harness.note_rc("the frame", static_cast<int64_t>(came));
                        return false;
                    }
                    came++;
                    (void)kos_eth_rx_give(&port, frame);
                    len = kos_eth_rx_take(&port, &frame);
                }
            }
            return refused != 0u;
        }

        void spin(uint32_t turns)
        {
            for (uint32_t volatile i = 0; i < turns;)
            {
                i = i + 1u;
            }
        }

        // The controller stops asking for descriptors at one that is not ready, and a store to TDAR or RDAR has it ask
        // again. Here the store falls at each point of the moment it stops: a frame whose store were lost stays there.
        static constexpr uint32_t POINTS = 400u; // past a frame's way there and back

        bool no_send_is_lost()
        {
            for (uint32_t i = 0; i < 25u * POINTS; i++)
            {
                if (not send(SHORTEST, i))
                {
                    return false;
                }
                spin(i % POINTS * pace);
                if (not send(SHORTEST, i + 1u) or not comes(SHORTEST, i) or not comes(SHORTEST, i + 1u))
                {
                    harness.note_rc("the point", i % POINTS);
                    return false;
                }
            }
            return true;
        }

        // Over a receive ring of one frame.
        bool no_buffer_is_lost()
        {
            for (uint32_t i = 0; i < 25u * POINTS; i++)
            {
                void const* frame = nullptr;
                if (not send(SHORTEST, i) or not told(QUIET_US))
                {
                    return false;
                }
                int32_t rc = kos_eth_rx_take(&port, &frame);
                while (rc == -KOS_EAGAIN and told(QUIET_US))
                {
                    rc = kos_eth_rx_take(&port, &frame);
                }
                if (rc != static_cast<int32_t>(SHORTEST) or not send(SHORTEST, i + 1u))
                {
                    return false;
                }
                spin(i % POINTS * pace);
                if (kos_eth_rx_give(&port, frame) != 0 or not comes(SHORTEST, i + 1u))
                {
                    harness.note_rc("the point", i % POINTS);
                    return false;
                }
            }
            return true;
        }

        // How many frames of a run sent one after the other it takes to raise the bit, 0 for none of `most`.
        uint32_t frames_to_a_wake(uint32_t most)
        {
            for (uint32_t i = 1u; i <= most; i++)
            {
                if (not send(SHORTEST, i))
                {
                    return 0u;
                }
                if (told(QUIET_US))
                {
                    return i;
                }
            }
            return 0u;
        }

        bool counted_short_of_buffers()
        {
            // The last slot of the ring as the open lays it out is marked by the count itself: past it first.
            for (uint32_t i = 0; i < 3u; i++)
            {
                if (not send(SHORTEST, i))
                {
                    return false;
                }
                kos::sleep_for(std::chrono::milliseconds{1});
                if (drain() != 1)
                {
                    return false;
                }
            }
            void const* kept[DEPTH - 2] = {};
            for (void const*& frame : kept)
            {
                if (not send(SHORTEST, 1u) or take(&frame) != static_cast<int32_t>(SHORTEST))
                {
                    return false;
                }
            }
            if (drain() != 0)
            {
                return false;
            }
            uint32_t const frames = frames_to_a_wake(DEPTH);
            for (void const* frame : kept)
            {
                if (kos_eth_rx_give(&port, frame) != 0)
                {
                    return false;
                }
            }
            return frames >= 1u and frames <= 2u and drain() == static_cast<int32_t>(frames);
        }

        bool count_made_smaller()
        {
            if (not send(100u, 1u) or not send(101u, 2u) or told(QUIET_US))
            {
                return false;
            }
            struct kos_eth_coalesce off = {};
            if (kos_eth_coalesce_set(&port, &off) != 0 or not comes(100u, 1u) or not comes(101u, 2u) or drain() != 0)
            {
                return false;
            }
            for (uint32_t i = 0u; i < 2u * DEPTH; i++)
            {
                if (frames_to_a_wake(1u) != 1u or drain() != 1)
                {
                    return false;
                }
            }
            return true;
        }

        // From a frame there in its slot to the wake it raises: the mean and the worst in us, over frames sent at every
        // phase of the watchdog's clock. False for one that is not told.
        bool time_to_a_wake(uint32_t* mean, uint32_t* worst)
        {
            constexpr uint32_t FRAMES = 200u;
            int64_t sum = 0;
            int64_t most = 0;
            for (uint32_t i = 0; i < FRAMES; i++)
            {
                (void)drain(1000);
                uint32_t volatile const* const slot
                    = reinterpret_cast<uint32_t volatile*>(port.memory + events.descriptor_bytes * port.rx.next);
                spin(i * 7u % 61u);
                if (not send(SHORTEST, i))
                {
                    return false;
                }
                while ((slot[0] & CONTROLLERS) != 0u)
                {
                }
                int64_t const from = now();
                if (not told(5000))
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

        // The timer ends up to a step early, 4 us at most, and the thread runs within `late` of it. `at_once` is the way
        // to the thread, the mean with no time to wait for, which a call for 0 us measures.
        bool a_time_is_kept(uint32_t usecs, uint32_t* at_once, uint32_t late = 25u)
        {
            struct kos_eth_coalesce set = {0u, usecs, 0u, 0u};
            uint32_t mean = 0;
            uint32_t worst = 0;
            if (open_looped(set) != 0 or kos_eth_coalesce_get(&port, &set) != 0
                or not time_to_a_wake(&mean, &worst))
            {
                return false;
            }
            char msg[96];
            ksnprintf(msg, sizeof(msg), "[%s] a time of %u us, set as %u: %u us, %u at worst\n", name,
                      static_cast<unsigned>(usecs), static_cast<unsigned>(set.rx_usecs), static_cast<unsigned>(mean),
                      static_cast<unsigned>(worst));
            kos::print(msg);
            if (usecs == 0u)
            {
                *at_once = mean;
                return worst <= late;
            }
            return mean + 4u >= *at_once + set.rx_usecs and worst <= set.rx_usecs + late;
        }

        // Keeps the transmit ring full of frames nobody takes, and counts the wakes of its refusals. The rooms still hold
        // the frame from their last use, so that filling one takes no longer than the wire does.
        uint32_t wakes_to_send(uint32_t frames, uint8_t const* to)
        {
            uint32_t waits = 0;
            frame_make(out, 1000u, 1u, to);
            for (uint32_t i = 0; i < frames;)
            {
                void* room = nullptr;
                int32_t const rc = kos_eth_tx_take(&port, &room);
                if (rc == -KOS_EAGAIN)
                {
                    waits++;
                    if (not told(5000))
                    {
                        return 0u;
                    }
                }
                else if (rc < 0)
                {
                    return 0u;
                }
                else
                {
                    if (i < DEPTH)
                    {
                        memcpy(room, out, 1000u);
                    }
                    if (kos_eth_tx_give(&port, room, 1000u) != 0)
                    {
                        return 0u;
                    }
                    i++;
                }
            }
            return waits;
        }

        // Changes the coalescing with frames under way.
        bool changed_under_traffic(struct kos_eth_coalesce const (&settings)[5])
        {
            uint32_t sent = 0;
            uint32_t came = 0;
            for (uint32_t round = 0; round < 500u; round++)
            {
                for (uint32_t i = 0; i < 6u; i++)
                {
                    if (not send(SHORTEST + sent % 200u, sent))
                    {
                        return false;
                    }
                    sent++;
                }
                spin(round * 13u % 400u);
                struct kos_eth_coalesce set = settings[round % 5u];
                if (kos_eth_coalesce_set(&port, &set) != 0)
                {
                    return false;
                }
                while (came < sent)
                {
                    if (not comes(SHORTEST + came % 200u, came))
                    {
                        harness.note_rc("the frame", static_cast<int64_t>(came));
                        return false;
                    }
                    came++;
                }
            }
            return port.rx_errors + port.tx_errors == 0u;
        }

        struct Span
        {
            int64_t least = INT64_MAX;
            int64_t most = 0;
            int64_t sum = 0;
            int64_t n = 0;

            void add(int64_t ns)
            {
                if (ns < least)
                {
                    least = ns;
                }
                if (ns > most)
                {
                    most = ns;
                }
                sum += ns;
                n++;
            }
        };

        int64_t now()
        {
            return kos_monotonic_now().ns;
        }

        void line(char const* what, uint32_t len, Span const& s)
        {
            char msg[128];
            ksnprintf(msg, sizeof(msg), "[%s] %s, %u bytes: %d ns, %d at worst\n", name, what,
                      static_cast<unsigned>(len), static_cast<int>(s.sum / s.n), static_cast<int>(s.most));
            kos::print(msg);
        }

        // `skew`: how far off a word the program's own buffer is.
        void calls(uint32_t len, uint32_t skew, int64_t clock)
        {
            Span copied_out;
            Span copied_in;
            Span lent_out;
            Span lent_in;
            uint8_t* const from_me = out + skew;
            uint8_t* const to_me = in + skew;
            frame_make(from_me, len, 1u, address);
            for (uint32_t i = 0; i < 200u; i++)
            {
                int64_t from = now();
                int32_t rc = kos_eth_send(&port, from_me, len);
                copied_out.add(now() - from - clock);
                kos::sleep_for(std::chrono::microseconds{500});
                from = now();
                rc = kos_eth_receive(&port, to_me, KOS_ETH_FRAME_MAX);
                copied_in.add(now() - from - clock);
                void* room = nullptr;
                from = now();
                (void)kos_eth_tx_take(&port, &room);
                int64_t spent = now() - from - clock;
                memcpy(room, from_me, len);
                from = now();
                (void)kos_eth_tx_give(&port, room, len);
                lent_out.add(spent + now() - from - clock);
                kos::sleep_for(std::chrono::microseconds{500});
                void const* frame = nullptr;
                from = now();
                rc = kos_eth_rx_take(&port, &frame);
                (void)kos_eth_rx_give(&port, frame);
                lent_in.add(now() - from - clock);
                if (rc != static_cast<int32_t>(len))
                {
                    harness.note_rc("a frame did not come back", rc);
                    return;
                }
            }
            if (skew != 0u)
            {
                line("kos_eth_send off a word", len, copied_out);
                line("kos_eth_receive off a word", len, copied_in);
                return;
            }
            line("kos_eth_send", len, copied_out);
            line("kos_eth_receive", len, copied_in);
            line("tx_take and tx_give", len, lent_out);
            line("rx_take and rx_give", len, lent_in);
        }

        // From a frame given to the clock read after it is seen: by its event with the line shut, then by the
        // wait. What the second takes more is the way from the interrupt to the thread.
        void interrupt_to_thread(int64_t clock)
        {
            Span seen;
            Span woken;
            uint32_t const open_mask = *reg(events.mask);
            frame_make(out, SHORTEST, 1u, address);
            for (uint32_t i = 0; i < 4000u; i++)
            {
                (void)drain(100);
                void* room = nullptr;
                (void)kos_eth_tx_take(&port, &room);
                memcpy(room, out, SHORTEST);
                bool const by_wait = (i & 1u) != 0u;
                if (not by_wait)
                {
                    *reg(events.mask) = 0u;
                }
                int64_t const from = now();
                (void)kos_eth_tx_give(&port, room, SHORTEST);
                if (by_wait)
                {
                    (void)kos_notify_wait(notify, event, KOS_NEVER, nullptr);
                    woken.add(now() - from - clock);
                }
                else
                {
                    while ((*reg(events.status) & events.received) == 0u)
                    {
                    }
                    seen.add(now() - from - clock);
                }
                *reg(events.mask) = open_mask;
            }
            char msg[128];
            ksnprintf(msg, sizeof(msg), "[%s] a frame seen by its event: %d ns, %d to %d\n", name,
                      static_cast<int>(seen.sum / seen.n), static_cast<int>(seen.least), static_cast<int>(seen.most));
            kos::print(msg);
            ksnprintf(msg, sizeof(msg), "[%s] from the interrupt to the thread: %d ns, %d at worst\n", name,
                      static_cast<int>(woken.sum / woken.n - seen.sum / seen.n),
                      static_cast<int>(woken.most - seen.least));
            kos::print(msg);
        }

        void figures()
        {
            Span clock;
            for (uint32_t i = 0; i < 100u; i++)
            {
                int64_t const from = now();
                clock.add(now() - from);
            }
            for (uint32_t len : {SHORTEST, static_cast<uint32_t>(KOS_ETH_FRAME_MAX)})
            {
                calls(len, 0u, clock.least);
                calls(len, 1u, clock.least);
            }
            interrupt_to_thread(clock.least);
        }
    };
}

#endif
