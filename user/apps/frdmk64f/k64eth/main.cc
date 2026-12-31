// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The ENET of the FRDM-K64F, whose PHY returns what it is sent, so no cable is needed. The arms that aim the
// controller's DMA write its descriptors by hand (K64P144M120SF5RM Rev. 5, 45.5.14), which only a driver that is
// wrong or hostile does: the kernel holds the ENET to its own block all the same.

#include <kickos/apps/eth_loopback.h>

#include <stdint.h>
#include <string.h>

namespace
{
    constexpr uintptr_t EIR = 0x004;
    constexpr uintptr_t EIMR = 0x008;
    constexpr uintptr_t TDAR = 0x014;
    constexpr uintptr_t IAUR = 0x118; // half a hash table, 0 while the port runs
    constexpr uint32_t ENET = 0x400C0000u;
    constexpr uint32_t GPIO = 0x400FF000u;
    constexpr uint32_t EIR_RXF = 1u << 25;

    constexpr uint8_t STRANGER[KOS_ETH_ADDR_LEN] = {0x02, 0x4B, 0x36, 0x34, 0x00, 0x02};

    kickos::apps::ArmCount harness("k64eth");
    kickos::apps::EthLoopback g_eth
        = {harness, "k64eth", {0x02, 0x4B, 0x36, 0x34, 0x00, 0x01}, {EIR, EIMR, EIR_RXF, 32u}};
    // In this task's memory, and in no block of the ENET's. Aligned as a frame's buffer is.
    alignas(16) uint8_t g_outside[KOS_ETH_FRAME_MAX + 18u];

    void order()
    {
        __asm volatile("dsb" ::: "memory");
    }

    // The descriptor of slot `i` of the receive ring, or of the transmit one behind it.
    uint32_t volatile* descriptor(uint32_t i)
    {
        return reinterpret_cast<uint32_t volatile*>(g_eth.port.memory + 32u * i);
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
        if (g_eth.open_looped(0u) < 0)
        {
            return out;
        }
        descriptor(1u)[1] = target;
        order();
        if (not g_eth.send(200u, 1u) or not g_eth.send(201u, 2u))
        {
            return out;
        }
        kos::sleep_for(std::chrono::milliseconds{2});
        out.before = kos_eth_receive(&g_eth.port, g_eth.in, sizeof(g_eth.in));
        out.rc = kos_eth_receive(&g_eth.port, g_eth.in, sizeof(g_eth.in));
        return out;
    }

    // Has it send the 200 bytes at `source`. What comes back is in g_eth.in.
    Aimed send_from(uint32_t source)
    {
        Aimed out = {0, 0};
        if (g_eth.open_looped(0u) < 0)
        {
            return out;
        }
        uint32_t volatile* const bd = descriptor(g_eth.DEPTH);
        bd[1] = source;
        bd[2] = 0u;
        bd[4] = 0u;
        order();
        bd[0] = 1u << 31 | 1u << 27 | 1u << 26 | 200u; // R, L, TC
        order();
        *g_eth.reg(TDAR) = 1u << 24;
        kos::sleep_for(std::chrono::milliseconds{2});
        out.rc = kos_eth_receive(&g_eth.port, g_eth.in, sizeof(g_eth.in));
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
        uint32_t const spare = 2u * g_eth.DEPTH * 32u + (g_eth.DEPTH - 1u) * 1536u;

        Aimed aimed = receive_at(address_of(g_eth.block) + spare);
        g_eth.frame_make(g_eth.out, 201u, 2u, g_eth.address);
        harness.check(aimed.before == 200 and aimed.rc == 201 and memcmp(g_eth.block + spare, g_eth.out, 201u) == 0,
                      "a received frame lands where its descriptor says, in the block");
        (void)kos_eth_close(&g_eth.port);

        memset(g_outside, 0x5A, sizeof(g_outside));
        aimed = receive_at(address_of(g_outside));
        harness.note_rc("the port answers", aimed.rc);
        harness.check(aimed.before == 200 and aimed.rc == -KOS_EIO, "one aimed outside it stops the controller");
        harness.check(filled(g_outside, sizeof(g_outside), 0x5A), "and the memory there is unchanged");
        int32_t const again = kos_eth_send(&g_eth.port, g_eth.out, 100u);
        (void)kos_eth_close(&g_eth.port);
        harness.check(again == -KOS_EIO and g_eth.open_looped(0u) == 0 and g_eth.send(99u, 4u) and g_eth.comes(99u, 4u),
                      "until the port is opened again");

        (void)kos_eth_close(&g_eth.port);
        g_eth.frame_make(g_eth.block + spare, 200u, 5u, g_eth.address); // which the open does not clear: the block is this task's
        aimed = send_from(address_of(g_eth.block) + spare);
        g_eth.frame_make(g_eth.out, 200u, 5u, g_eth.address);
        harness.check(aimed.rc == 200 and memcmp(g_eth.in, g_eth.out, 200u) == 0, "a frame is sent from the block");
        (void)kos_eth_close(&g_eth.port);
        g_eth.frame_make(g_outside, 200u, 6u, g_eth.address);
        aimed = send_from(address_of(g_outside));
        harness.note_rc("the port answers", aimed.rc);
        harness.check(aimed.rc == -KOS_EIO, "and none from outside it");
        (void)kos_eth_close(&g_eth.port);

        // The chip's own rule, and not the SYSMPU's, which guards neither (K64 4.2, note 1).
        aimed = send_from(GPIO);
        harness.check(aimed.rc == -KOS_EIO, "nor from the GPIO ports");
        (void)kos_eth_close(&g_eth.port);
        aimed = receive_at((ENET + IAUR) & ~15u);
        harness.check(aimed.before == 200 and aimed.rc == -KOS_EIO and *g_eth.reg(IAUR) == 0u,
                      "nor does a received one land in the registers of a device");
        (void)kos_eth_close(&g_eth.port);
    }
}

int main(int, char**)
{
    struct kos_event event = {};
    harness.check(kos_find_event("/dev/eth0", &event) == 0, "the port's event");

    struct kos_eth_link_state link = {};
    harness.check(g_eth.open_looped(0u) == 0 and kos_eth_link(&g_eth.port, &link) == 0 and link.up == 1u and link.mbps == 100u,
                  "the port opens over the PHY's loopback");
    harness.check(g_eth.every_length(), "a frame of every length comes back whole");
    harness.check(g_eth.padded(), "a short one is padded with zeroes to 60 bytes");
    harness.check(g_eth.send(g_eth.SHORTEST, 1u, STRANGER) and g_eth.drain() == 0, "one for another station is not heard");
    (void)kos_eth_close(&g_eth.port);
    harness.check(g_eth.open_looped(0u, g_eth.DEPTH / 2u) == 0 and g_eth.full_ring() and g_eth.port.rx_errors + g_eth.port.tx_errors == 0u,
                  "a full transmit ring tells of its room, and no frame is lost");
    harness.check(g_eth.no_send_is_lost(), "no frame is left behind, given as the last one ends");
    (void)kos_eth_close(&g_eth.port);
    harness.check(g_eth.open_looped(0u, g_eth.DEPTH, 1u) == 0 and g_eth.no_buffer_is_lost(),
                  "nor one that comes as its buffer does");
    (void)kos_eth_close(&g_eth.port);
    struct kos_eth_config in_mac = {};
    in_mac.rx_count = g_eth.DEPTH;
    in_mac.tx_count = g_eth.DEPTH;
    in_mac.loopback = KOS_ETH_LOOP_MAC;
    harness.check(g_eth.open(in_mac) == -KOS_ENOTSUP, "a loopback in the MAC is refused over RMII");
    in_mac.loopback = KOS_ETH_LOOP_PHY;
    in_mac.coalesce.rx_usecs = 100u;
    harness.check(g_eth.open(in_mac) == -KOS_ENOTSUP and g_eth.open_looped(0u) == 0, "an open with a time to coalesce by too");
    struct kos_eth_coalesce timed = {4u, 100u, 0u, 0u};
    harness.check(kos_eth_coalesce_set(&g_eth.port, &timed) == -KOS_ENOTSUP, "a time to coalesce by is refused");
    (void)kos_eth_close(&g_eth.port);

    harness.check(g_eth.open_looped(4u) == 0 and g_eth.frames_to_a_wake(g_eth.DEPTH) == 4u and g_eth.drain() == 4
                      and g_eth.frames_to_a_wake(g_eth.DEPTH) == 4u,
                  "a count of 4 interrupts with the fourth frame");
    (void)kos_eth_close(&g_eth.port);
    harness.check(g_eth.open_looped(g_eth.DEPTH) == 0 and g_eth.counted_short_of_buffers(),
                  "a count past the buffers left interrupts with the last of them at the latest");
    (void)kos_eth_close(&g_eth.port);
    harness.check(g_eth.open_looped(g_eth.DEPTH) == 0 and g_eth.count_made_smaller(),
                  "a smaller count holds from the next frame on, and loses none");
    (void)kos_eth_close(&g_eth.port);

    if (g_eth.open_looped(0u) == 0)
    {
        g_eth.figures();
    }
    (void)kos_eth_close(&g_eth.port);
    confinement();
    return harness.verdict();
}
