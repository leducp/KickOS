// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What the engines of the Ethernet class share, whose controllers all walk a ring of descriptors in memory: the slots
// and buffers of a ring, and the open but for the block itself. An engine includes it with its chip's REGDIR on its
// path.

#ifndef KICKOS_SYSTEM_DRIVER_FRONT_ETH_PORT_H
#define KICKOS_SYSTEM_DRIVER_FRONT_ETH_PORT_H

#include <kickos/driver/board_lookup.h>
#include <kickos/driver/eth.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <board_devices.h>

#include "eth_engine.h"
#include "eth_phy.h"
#include "eth_phy_dp83825.h"

#include <stdint.h>

namespace kickos::eth
{
    namespace board = KICKOS_CHIP_NAMESPACE::board;

    constexpr uint32_t FCS_BYTES = 4u;
    // The longest frame and its FCS, rounded up to what a buffer is aligned on, whichever the chip.
    constexpr uint32_t BUFFER_BYTES = 1536u;
    static_assert(KOS_ETH_FRAME_MAX + FCS_BYTES <= BUFFER_BYTES);

    // One direction of an open port, and where its slots and buffers are. A descriptor is `WORDS` 32-bit words, and
    // its word `AT` the device's address of its buffer.
    //
    // The controller walks the slots in order and stops at the first that is not armed. Taking a frame or a room
    // empties the slot at `next` of its buffer, and giving one puts it in the oldest empty slot, so buffers may come
    // back in any order and one kept for long stops nothing. The slots that hold a buffer are
    // [next, next + count - lent).
    template <uint32_t WORDS, uint32_t AT>
    struct RingSide
    {
        struct kos_eth* e;
        struct kos_eth_ring* ring;
        uint32_t slots;   // the offset of its descriptors in the DMA memory
        uint32_t buffers; // and of its buffers

        uint32_t volatile* slot(uint32_t i) const
        {
            return reinterpret_cast<uint32_t volatile*>(e->memory + slots + i * WORDS * 4u);
        }

        // `bit` in the last slot of the ring.
        uint32_t end(uint32_t i, uint32_t bit) const
        {
            if (i + 1u == ring->count)
            {
                return bit;
            }
            return 0u;
        }

        uint32_t after(uint32_t i, uint32_t steps) const
        {
            return (i + steps) % ring->count;
        }

        // The oldest empty slot. There is one while a buffer is lent.
        uint32_t vacant() const
        {
            return after(ring->next, ring->count - ring->lent);
        }

        // The device's address of the buffer that starts at `p`, or 0 for a pointer to none.
        uint32_t device_of(void const* p) const
        {
            uintptr_t const first = reinterpret_cast<uintptr_t>(e->memory) + buffers;
            uintptr_t const at = reinterpret_cast<uintptr_t>(p);
            if (at < first or at - first >= static_cast<uintptr_t>(ring->count) * BUFFER_BYTES
                or (at - first) % BUFFER_BYTES != 0u)
            {
                return 0u;
            }
            return e->device + buffers + static_cast<uint32_t>(at - first);
        }

        // Empties the slot at `next` of its buffer.
        void* take() const
        {
            uint32_t const at = slot(ring->next)[AT];
            ring->next = static_cast<uint16_t>(after(ring->next, 1u));
            ring->lent++;
            return e->memory + (at - e->device);
        }

        // Undoes the last take, whichever buffer comes back: into the empty slot just ahead of `next`, for the next
        // take to find.
        void untake(uint32_t device) const
        {
            uint32_t const back = after(ring->next, static_cast<uint32_t>(ring->count) - 1u);
            slot(back)[AT] = device;
            ring->next = static_cast<uint16_t>(back);
            ring->lent--;
        }
    };

    inline void raise(struct kos_eth const* e)
    {
        (void)kos_notify(e->notify); // -KOS_EALREADY is a bit still raised
    }

    // How long a block may take over a register access of its own. passed() is asked after a look that found
    // nothing, and allows one look more past the time: the thread may have been off the core since the last.
    class Bound
    {
    public:
        explicit Bound(int64_t usecs) : until_(kos_after(kos_monotonic_now(), kos_us(usecs))) {}

        bool passed()
        {
            bool const was = late_;
            late_ = kos_monotonic_now().ns >= until_.ns;
            return was;
        }

    private:
        kos_monotonic_t until_;
        bool late_ = false;
    };

    inline board::eth_port const* port_named(char const* name)
    {
        return kickos::driver::board_device_named(board::eth_ports, board::eth_port_count, name);
    }

    inline int32_t pins_route(char const* name)
    {
        board::device const* const row
            = kickos::driver::board_device_named(board::devices, board::device_count, name);
        for (uint32_t i = 0u; i < row->pin_count; i++)
        {
            int32_t const rc = kos_pinmux_set(row->pins[i].pin, row->pins[i].select);
            if (rc != 0)
            {
                return rc;
            }
        }
        return 0;
    }

    constexpr bool board_names_parts()
    {
        for (uint32_t i = 0u; i < board::eth_port_count; i++)
        {
            if (board::eth_ports[i].part != board::phy_part::standard)
            {
                return true;
            }
        }
        return false;
    }

    // Whether a PHY of the board needs more than clause 22. Where none does, no code for one is built in.
    constexpr bool PARTS = board_names_parts();

    // phy::start, and beside it what the PHY of the port needs of its own.
    inline int32_t phy_start(struct kos_eth const* e, phy::Mdio const& mdio, bool gigabit)
    {
        bool const loopback = e->loopback == KOS_ETH_LOOP_PHY;
        if constexpr (PARTS)
        {
            if (e->part == static_cast<uint8_t>(board::phy_part::dp83825))
            {
                return phy::dp83825::start(mdio, e->phy, loopback);
            }
        }
        return phy::start(mdio, e->phy, gigabit, loopback);
    }

    // The port's memory, `bytes` of it: 0 with the two addresses in `e`, or a refusal. The device is stopped.
    inline int32_t memory_get(struct kos_eth* e, uint32_t bytes)
    {
        struct kos_dma_block block = {};
        int const rc = kos_dma_get(e->window, bytes, &block);
        if (rc == -KOS_ENOENT or rc == -KOS_EINVAL)
        {
            return -KOS_ENOMEM; // the composition gives it none, or less
        }
        if (rc != 0)
        {
            return rc;
        }
        if (block.device + bytes > (static_cast<uint64_t>(1) << 32))
        {
            return -KOS_ENOTSUP;
        }
        e->memory = static_cast<unsigned char*>(block.at);
        e->device = static_cast<uint32_t>(block.device);
        return 0;
    }

    // A capability on the bit the line of the port raises (struct kos_eth_config), which the handle owns.
    inline int32_t bit_mint(char const* name, struct kos_eth_config const* cfg, kos_cap_t* out)
    {
        if (cfg->notify != NOT_NAMED)
        {
            return kos_notify_badge(cfg->notify, cfg->notify_bit, out);
        }
        uint32_t const watched = kos_grant_watch(name);
        if (watched == 0u)
        {
            return -KOS_EINVAL;
        }
        return kos_notify_badge(kos_grant_notify("/init/events"), static_cast<uint32_t>(__builtin_ctz(watched)), out);
    }

    // What an open does around the block. `bring_up` goes from a block that is on to a port that waits for its link,
    // and `stop` stops its DMA after a refusal of that.
    inline int32_t port_open(struct kos_eth* e, uintptr_t regs, uint32_t window, char const* name,
                             struct kos_eth_config* cfg, int32_t (*bring_up)(struct kos_eth*, struct kos_eth_config*),
                             void (*stop)(struct kos_eth const*))
    {
        board::eth_port const* const port = port_named(name);
        e->regs = regs;
        e->window = static_cast<uint16_t>(window);
        e->phy = port->phy_address;
        e->mode = static_cast<uint8_t>(port->mode);
        if constexpr (PARTS)
        {
            e->part = static_cast<uint8_t>(port->part);
        }
        e->rx.count = cfg->rx_count;
        e->tx.count = cfg->tx_count;
        e->promiscuous = cfg->promiscuous;
        e->loopback = cfg->loopback;

        kos_cap_t bit = KOS_CAP_NONE;
        int32_t rc = bit_mint(name, cfg, &bit);
        if (rc != 0)
        {
            return rc;
        }
        e->notify = bit;
        // A capability that may not signal is refused here, not at the first wake it owes.
        rc = kos_notify(bit);
        if (rc == 0 or rc == -KOS_EALREADY)
        {
            rc = pins_route(name);
        }
        if (rc == 0)
        {
            rc = kos_periph_enable(window);
        }
        if (rc == 0)
        {
            rc = bring_up(e, cfg);
            if (rc != 0)
            {
                stop(e);
                (void)kos_periph_disable(window);
            }
        }
        if (rc != 0)
        {
            (void)kos_handle_close(bit);
        }
        return rc;
    }

    // And a close, the DMA being stopped.
    inline int32_t port_close(struct kos_eth const* e)
    {
        int32_t const rc = kos_periph_disable(e->window);
        if (rc != 0)
        {
            return rc;
        }
        (void)kos_handle_close(e->notify);
        return 0;
    }
}

#endif
