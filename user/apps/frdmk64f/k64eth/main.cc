// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The ENET of the FRDM-K64F, whose PHY returns what it is sent, so no cable is needed. The arms that aim the
// controller's DMA write its descriptors by hand (K64P144M120SF5RM Rev. 5, 45.5.14), which only a driver that is
// wrong or hostile does: the kernel holds the ENET to its own block all the same.
//
// The last lines are figures, and nothing judges them.

#include <kickos/driver/eth.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <kickos/apps/arm_count.h>

#include <initializer_list>
#include <stdint.h>
#include <string.h>

namespace
{
    constexpr uint32_t PORT = 1u << 0; // the first entry of `watches`
    constexpr uint16_t DEPTH = 8;
    constexpr uint32_t SHORTEST = 60u;
    constexpr uint8_t ADDRESS[KOS_ETH_ADDR_LEN] = {0x02, 0x4B, 0x36, 0x34, 0x00, 0x01};
    constexpr uint8_t STRANGER[KOS_ETH_ADDR_LEN] = {0x02, 0x4B, 0x36, 0x34, 0x00, 0x02};
    // Longer than the longest frame takes there and back.
    constexpr int64_t QUIET_US = 2000;

    kickos::apps::ArmCount harness("k64eth");
    struct kos_eth g_port;
    uint8_t* g_block = nullptr; // the ENET's memory, the same at every open
    alignas(4) uint8_t g_out[KOS_ETH_FRAME_MAX + 1u];
    alignas(4) uint8_t g_in[KOS_ETH_FRAME_MAX + 1u];
    // In this task's memory, and in no block of the ENET's. Aligned as a frame's buffer is.
    alignas(16) uint8_t g_outside[KOS_ETH_FRAME_MAX + 18u];

    uint32_t volatile* reg(uintptr_t offset)
    {
        return reinterpret_cast<uint32_t volatile*>(g_port.regs + offset);
    }

    constexpr uintptr_t EIR = 0x004;
    constexpr uintptr_t EIMR = 0x008;
    constexpr uintptr_t TDAR = 0x014;
    constexpr uintptr_t IAUR = 0x118; // half a hash table, 0 while the port runs
    constexpr uint32_t ENET = 0x400C0000u;
    constexpr uint32_t GPIO = 0x400FF000u;
    constexpr uint32_t EIR_RXF = 1u << 25;

    bool told(int64_t usecs)
    {
        return kos_notify_wait(PORT, kos_after(kos_monotonic_now(), kos_us(usecs)), nullptr) == 0;
    }

    // Takes every frame there is until nothing more is raised for a while. How many frames, or a refusal.
    int32_t drain(int64_t usecs = QUIET_US)
    {
        int32_t frames = 0;
        while (true)
        {
            int32_t const rc = kos_eth_receive(&g_port, g_in, sizeof(g_in));
            if (rc == -KOS_EAGAIN)
            {
                if (not told(usecs))
                {
                    return frames;
                }
            }
            else if (rc < 0)
            {
                return rc;
            }
            else
            {
                frames++;
            }
        }
    }

    int32_t open(struct kos_eth_config cfg)
    {
        cfg.notify = kos_grant_notify("/init/events");
        memcpy(cfg.mac, ADDRESS, sizeof(ADDRESS));
        int32_t const rc = kos_eth_open(&g_port, "/dev/eth0", &cfg);
        if (rc != 0)
        {
            return rc;
        }
        g_block = g_port.memory;
        return drain();
    }

    int32_t open_looped(uint32_t rx_frames, uint16_t tx_count = DEPTH, uint16_t rx_count = DEPTH)
    {
        struct kos_eth_config cfg = {};
        cfg.rx_count = rx_count;
        cfg.tx_count = tx_count;
        cfg.loopback = KOS_ETH_LOOP_PHY;
        cfg.coalesce.rx_frames = rx_frames;
        return open(cfg);
    }

    void frame_make(uint8_t* at, uint32_t len, uint32_t seed, uint8_t const* to)
    {
        memcpy(at, to, KOS_ETH_ADDR_LEN);
        memcpy(at + KOS_ETH_ADDR_LEN, ADDRESS, KOS_ETH_ADDR_LEN);
        at[12] = 0x88;
        at[13] = 0xB5;
        for (uint32_t i = 14u; i < len; i++)
        {
            at[i] = static_cast<uint8_t>(seed * 31u + i * 7u + (i >> 8));
        }
    }

    bool send(uint32_t len, uint32_t seed, uint8_t const* to = ADDRESS)
    {
        frame_make(g_out, len, seed, to);
        int32_t const rc = kos_eth_send(&g_port, g_out, len);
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
        int32_t rc = kos_eth_receive(&g_port, g_in, sizeof(g_in));
        while (rc == -KOS_EAGAIN)
        {
            if (not told(QUIET_US))
            {
                break;
            }
            rc = kos_eth_receive(&g_port, g_in, sizeof(g_in));
        }
        if (rc != static_cast<int32_t>(len))
        {
            harness.note_rc("kos_eth_receive", rc);
            return false;
        }
        frame_make(g_out, len, seed, ADDRESS);
        return memcmp(g_in, g_out, len) == 0;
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
        if (not send(20u, 3u) or not told(QUIET_US)
            or kos_eth_receive(&g_port, g_in, sizeof(g_in)) != static_cast<int32_t>(SHORTEST))
        {
            return false;
        }
        for (uint32_t i = 20u; i < SHORTEST; i++)
        {
            if (g_in[i] != 0u)
            {
                return false;
            }
        }
        return memcmp(g_in, g_out, 20u) == 0;
    }

    // Sends as fast as the ring takes them, with never more under way than the receive ring holds.
    bool full_ring()
    {
        constexpr uint32_t FRAMES = 1000u;
        uint32_t sent = 0u;
        uint32_t came = 0u;
        uint32_t refused = 0u;
        frame_make(g_out, KOS_ETH_FRAME_MAX, 1u, ADDRESS);
        while (came < FRAMES)
        {
            while (sent < FRAMES and sent - came < DEPTH)
            {
                void* room = nullptr;
                if (kos_eth_tx_take(&g_port, &room) < 0)
                {
                    refused++;
                    break;
                }
                // Each room still holds this frame from its last use, but for the number.
                uint8_t* const at = static_cast<uint8_t*>(room);
                if (sent < DEPTH)
                {
                    memcpy(at, g_out, KOS_ETH_FRAME_MAX);
                }
                at[14] = static_cast<uint8_t>(sent);
                at[15] = static_cast<uint8_t>(sent >> 8);
                if (kos_eth_tx_give(&g_port, room, KOS_ETH_FRAME_MAX) != 0)
                {
                    return false;
                }
                sent++;
            }
            void const* frame = nullptr;
            int32_t len = kos_eth_rx_take(&g_port, &frame);
            if (len == -KOS_EAGAIN and not told(QUIET_US))
            {
                harness.note_rc("no wake after the frame", static_cast<int64_t>(came));
                return false;
            }
            if (len > 0)
            {
                uint8_t const* const at = static_cast<uint8_t const*>(frame);
                if (len != KOS_ETH_FRAME_MAX or at[14] != static_cast<uint8_t>(came)
                    or at[15] != static_cast<uint8_t>(came >> 8) or memcmp(at + 16, g_out + 16, 1502u) != 0)
                {
                    harness.note_rc("the frame", static_cast<int64_t>(came));
                    return false;
                }
                came++;
                (void)kos_eth_rx_give(&g_port, frame);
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
    constexpr uint32_t POINTS = 400u; // past a frame's way there and back

    bool no_send_is_lost()
    {
        for (uint32_t i = 0; i < 25u * POINTS; i++)
        {
            if (not send(SHORTEST, i))
            {
                return false;
            }
            spin(i % POINTS);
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
            int32_t rc = kos_eth_rx_take(&g_port, &frame);
            while (rc == -KOS_EAGAIN and told(QUIET_US))
            {
                rc = kos_eth_rx_take(&g_port, &frame);
            }
            if (rc != static_cast<int32_t>(SHORTEST) or not send(SHORTEST, i + 1u))
            {
                return false;
            }
            spin(i % POINTS);
            if (kos_eth_rx_give(&g_port, frame) != 0 or not comes(SHORTEST, i + 1u))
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
            if (not send(SHORTEST, 1u))
            {
                return false;
            }
            (void)told(QUIET_US);
            if (kos_eth_rx_take(&g_port, &frame) != static_cast<int32_t>(SHORTEST))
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
            if (kos_eth_rx_give(&g_port, frame) != 0)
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
        if (kos_eth_coalesce_set(&g_port, &off) != 0 or not comes(100u, 1u) or not comes(101u, 2u) or drain() != 0)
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

    void order()
    {
        __asm volatile("dsb" ::: "memory");
    }

    // The descriptor of slot `i` of the receive ring, or of the transmit one behind it.
    uint32_t volatile* descriptor(uint32_t i)
    {
        return reinterpret_cast<uint32_t volatile*>(g_port.memory + 32u * i);
    }

    struct Aimed
    {
        int32_t before; // the frame ahead of the aimed transfer
        int32_t rc;     // what the port answers after it
    };

    // Has the ENET write a received frame at `target`, through the second slot, which it has not read yet.
    Aimed receive_at(uint32_t target)
    {
        Aimed out = {0, 0};
        if (open_looped(0u) < 0)
        {
            return out;
        }
        descriptor(1u)[1] = target;
        order();
        if (not send(200u, 1u) or not send(201u, 2u))
        {
            return out;
        }
        kos::sleep_for(std::chrono::milliseconds{2});
        out.before = kos_eth_receive(&g_port, g_in, sizeof(g_in));
        out.rc = kos_eth_receive(&g_port, g_in, sizeof(g_in));
        return out;
    }

    // Has it send the 200 bytes at `source`. What comes back is in g_in.
    Aimed send_from(uint32_t source)
    {
        Aimed out = {0, 0};
        if (open_looped(0u) < 0)
        {
            return out;
        }
        uint32_t volatile* const bd = descriptor(DEPTH);
        bd[1] = source;
        bd[2] = 0u;
        bd[4] = 0u;
        order();
        bd[0] = 1u << 31 | 1u << 27 | 1u << 26 | 200u; // R, L, TC
        order();
        *reg(TDAR) = 1u << 24;
        kos::sleep_for(std::chrono::milliseconds{2});
        out.rc = kos_eth_receive(&g_port, g_in, sizeof(g_in));
        return out;
    }

    bool filled(uint8_t const* at, uint32_t len, uint8_t value)
    {
        for (uint32_t i = 0; i < len; i++)
        {
            if (at[i] != value)
            {
                return false;
            }
        }
        return true;
    }

    uint32_t address_of(void const* p)
    {
        return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p));
    }

    void confinement()
    {
        // The buffer of the last receive slot, which no case here comes to.
        uint32_t const spare = 2u * DEPTH * 32u + (DEPTH - 1u) * 1536u;

        Aimed aimed = receive_at(address_of(g_block) + spare);
        frame_make(g_out, 201u, 2u, ADDRESS);
        harness.check(aimed.before == 200 and aimed.rc == 201 and memcmp(g_block + spare, g_out, 201u) == 0,
                      "a received frame lands where its descriptor says, in the block");
        (void)kos_eth_close(&g_port);

        memset(g_outside, 0x5A, sizeof(g_outside));
        aimed = receive_at(address_of(g_outside));
        harness.note_rc("the port answers", aimed.rc);
        harness.check(aimed.before == 200 and aimed.rc == -KOS_EIO, "one aimed outside it stops the controller");
        harness.check(filled(g_outside, sizeof(g_outside), 0x5A), "and the memory there is unchanged");
        int32_t const again = kos_eth_send(&g_port, g_out, 100u);
        (void)kos_eth_close(&g_port);
        harness.check(again == -KOS_EIO and open_looped(0u) == 0 and send(99u, 4u) and comes(99u, 4u),
                      "until the port is opened again");

        (void)kos_eth_close(&g_port);
        frame_make(g_block + spare, 200u, 5u, ADDRESS); // which the open does not clear: the block is this task's
        aimed = send_from(address_of(g_block) + spare);
        frame_make(g_out, 200u, 5u, ADDRESS);
        harness.check(aimed.rc == 200 and memcmp(g_in, g_out, 200u) == 0, "a frame is sent from the block");
        (void)kos_eth_close(&g_port);
        frame_make(g_outside, 200u, 6u, ADDRESS);
        aimed = send_from(address_of(g_outside));
        harness.note_rc("the port answers", aimed.rc);
        harness.check(aimed.rc == -KOS_EIO, "and none from outside it");
        (void)kos_eth_close(&g_port);

        // The chip's own rule, and not the SYSMPU's, which guards neither (K64 4.2, note 1).
        aimed = send_from(GPIO);
        harness.check(aimed.rc == -KOS_EIO, "nor from the GPIO ports");
        (void)kos_eth_close(&g_port);
        aimed = receive_at((ENET + IAUR) & ~15u);
        harness.check(aimed.before == 200 and aimed.rc == -KOS_EIO and *reg(IAUR) == 0u,
                      "nor does a received one land in the registers of a device");
        (void)kos_eth_close(&g_port);
    }

    // -------------------------------------------------------------------------------------------------
    // Figures.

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
        ksnprintf(msg, sizeof(msg), "[k64eth] %s, %u bytes: %d ns, %d at worst\n", what, static_cast<unsigned>(len),
                  static_cast<int>(s.sum / s.n), static_cast<int>(s.most));
        kos::print(msg);
    }

    // `skew`: how far off a word the program's own buffer is.
    void calls(uint32_t len, uint32_t skew, int64_t clock)
    {
        Span copied_out;
        Span copied_in;
        Span lent_out;
        Span lent_in;
        uint8_t* const out = g_out + skew;
        uint8_t* const in = g_in + skew;
        frame_make(out, len, 1u, ADDRESS);
        for (uint32_t i = 0; i < 200u; i++)
        {
            int64_t from = now();
            int32_t rc = kos_eth_send(&g_port, out, len);
            copied_out.add(now() - from - clock);
            kos::sleep_for(std::chrono::microseconds{500});
            from = now();
            rc = kos_eth_receive(&g_port, in, KOS_ETH_FRAME_MAX);
            copied_in.add(now() - from - clock);
            void* room = nullptr;
            from = now();
            (void)kos_eth_tx_take(&g_port, &room);
            int64_t spent = now() - from - clock;
            memcpy(room, out, len);
            from = now();
            (void)kos_eth_tx_give(&g_port, room, len);
            lent_out.add(spent + now() - from - clock);
            kos::sleep_for(std::chrono::microseconds{500});
            void const* frame = nullptr;
            from = now();
            rc = kos_eth_rx_take(&g_port, &frame);
            (void)kos_eth_rx_give(&g_port, frame);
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

    // From a frame given to the clock read after it is seen: by the event in EIR with the line shut, then by the
    // wait. What the second takes more is the way from the interrupt to the thread.
    void interrupt_to_thread(int64_t clock)
    {
        Span seen;
        Span woken;
        uint32_t const mask = *reg(EIMR);
        frame_make(g_out, SHORTEST, 1u, ADDRESS);
        for (uint32_t i = 0; i < 4000u; i++)
        {
            (void)drain(100);
            void* room = nullptr;
            (void)kos_eth_tx_take(&g_port, &room);
            memcpy(room, g_out, SHORTEST);
            bool const by_wait = (i & 1u) != 0u;
            if (not by_wait)
            {
                *reg(EIMR) = 0u;
            }
            int64_t const from = now();
            (void)kos_eth_tx_give(&g_port, room, SHORTEST);
            if (by_wait)
            {
                (void)kos_notify_wait(PORT, KOS_NEVER, nullptr);
                woken.add(now() - from - clock);
            }
            else
            {
                while ((*reg(EIR) & EIR_RXF) == 0u)
                {
                }
                seen.add(now() - from - clock);
            }
            *reg(EIMR) = mask;
        }
        char msg[128];
        ksnprintf(msg, sizeof(msg), "[k64eth] a frame seen by its event: %d ns, %d to %d\n",
                  static_cast<int>(seen.sum / seen.n), static_cast<int>(seen.least), static_cast<int>(seen.most));
        kos::print(msg);
        ksnprintf(msg, sizeof(msg), "[k64eth] from the interrupt to the thread: %d ns, %d at worst\n",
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
}

int main(int, char**)
{
    harness.check(kos_notify_bind(kos_grant_notify("/init/events")) == 0, "the notification");

    struct kos_eth_link_state link = {};
    harness.check(open_looped(0u) == 0 and kos_eth_link(&g_port, &link) == 0 and link.up == 1u and link.mbps == 100u,
                  "the port opens over the PHY's loopback");
    harness.check(every_length(), "a frame of every length comes back whole");
    harness.check(padded(), "a short one is padded with zeroes to 60 bytes");
    harness.check(send(SHORTEST, 1u, STRANGER) and drain() == 0, "one for another station is not heard");
    (void)kos_eth_close(&g_port);
    harness.check(open_looped(0u, DEPTH / 2u) == 0 and full_ring() and g_port.rx_errors + g_port.tx_errors == 0u,
                  "a full transmit ring tells of its room, and no frame is lost");
    harness.check(no_send_is_lost(), "no frame is left behind, given as the last one ends");
    (void)kos_eth_close(&g_port);
    harness.check(open_looped(0u, DEPTH, 1u) == 0 and no_buffer_is_lost(),
                  "nor one that comes as its buffer does");
    (void)kos_eth_close(&g_port);
    struct kos_eth_config in_mac = {};
    in_mac.rx_count = DEPTH;
    in_mac.tx_count = DEPTH;
    in_mac.loopback = KOS_ETH_LOOP_MAC;
    harness.check(open(in_mac) == -KOS_ENOTSUP, "a loopback in the MAC is refused over RMII");
    in_mac.loopback = KOS_ETH_LOOP_PHY;
    in_mac.coalesce.rx_usecs = 100u;
    harness.check(open(in_mac) == -KOS_ENOTSUP and open_looped(0u) == 0, "an open with a time to coalesce by too");
    struct kos_eth_coalesce timed = {4u, 100u, 0u, 0u};
    harness.check(kos_eth_coalesce_set(&g_port, &timed) == -KOS_ENOTSUP, "a time to coalesce by is refused");
    (void)kos_eth_close(&g_port);

    harness.check(open_looped(4u) == 0 and frames_to_a_wake(DEPTH) == 4u and drain() == 4
                      and frames_to_a_wake(DEPTH) == 4u,
                  "a count of 4 interrupts with the fourth frame");
    (void)kos_eth_close(&g_port);
    harness.check(open_looped(DEPTH) == 0 and counted_short_of_buffers(),
                  "a count past the buffers left interrupts with the last of them at the latest");
    (void)kos_eth_close(&g_port);
    harness.check(open_looped(DEPTH) == 0 and count_made_smaller(),
                  "a smaller count holds from the next frame on, and loses none");
    (void)kos_eth_close(&g_port);

    if (open_looped(0u) == 0)
    {
        figures();
    }
    (void)kos_eth_close(&g_port);
    confinement();
    return harness.verdict();
}
