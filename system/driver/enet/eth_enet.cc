// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// NXP's ENET behind the Ethernet class (../front/eth_engine.h), over its first ring of each direction. A chip
// joins by:
//   - a regs/enet.h in its REGDIR, the facts enet_regs.h asks of it;
//   - a `classes: { eth: [] }` on the device in its chip file, and a `/dev/eth0` with its `phy` in the board's;
//   - a kos_periph_enable that turns the block on, and a kos_periph_clock_hz that answers its module clock,
//     which nothing changes while a port is open.
//
// THE DMA MEMORY: the receive descriptors, the transmit ones, then a buffer for each, the receive ones first.
//
// A RING. The controller walks its slots in order and stops at the first that is not armed. Taking a frame or
// a room empties the slot at `next` of its buffer, and giving one puts it in the oldest empty slot, so buffers
// may come back in any order and one kept for long stops nothing. The slots that hold a buffer are
// [next, next + count - lent).
//
// COALESCING WITHOUT REGISTERS. A received frame interrupts where its slot carries INT, which is set as the slot is
// armed and not after: the controller may have read it. So of the armed slots one in every rx_frames carries it, and
// so does the last, or a ring that fills ahead of the next would never interrupt. Which slot is the last is known only
// when the program has no more to give back, so the newest one is kept unarmed until the next give, or until the call
// that finds nothing. A sent frame cannot be counted so: its slot is armed at once, and any may turn out to be the
// last one ahead of a program that holds the other rooms.
//
// THE LINE is EIR and EIMR, a level. Every -KOS_EAGAIN is answered in this order: the event is cleared, the
// clear is read back, and the slot is looked at again. The descriptor is written ahead of the event (IMX8MPRM
// 11.6.4.1.2.3, TXF and RXF), so a frame whose event the clear took is seen by that look, and one that comes
// later raises the event again and keeps the line up. What the clear takes of the other direction is owed to
// the caller, and kos_notify pays it.

#include <kickos/driver/board_lookup.h>
#include <kickos/driver/eth.h>
#include <kickos/driver/window.h>

#include <kickos/io/dma_order.h>
#include <kickos/io/mmio.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <board_devices.h>
#include <regs/enet.h>

#include "../front/eth_engine.h"
#include "../front/eth_phy.h"
#include "enet_regs.h"

#include <stdint.h>

namespace
{
    namespace board = KICKOS_CHIP_NAMESPACE::board;
    namespace reg = kickos::enet;
    namespace phy = kickos::eth::phy;

    constexpr uint32_t FCS_BYTES = 4u;
    constexpr uint32_t BD_BYTES = reg::BD_WORDS * 4u;
    // The longest frame and its FCS, rounded up to what a buffer is aligned on, whichever the chip.
    constexpr uint32_t BUFFER_BYTES = 1536u;
    constexpr uint32_t MAX_FL = KOS_ETH_FRAME_MAX + FCS_BYTES;
    static_assert(MAX_FL <= BUFFER_BYTES and BUFFER_BYTES % reg::DMA_ALIGN == 0u);

    // What wakes the task while no send was refused.
    constexpr uint32_t EVENTS = reg::EIR_RXF | reg::EIR_EBERR;

    constexpr uint32_t RX_BAD = reg::RX_LG | reg::RX_NO | reg::RX_CR | reg::RX_OV | reg::RX_TR;
    constexpr uint32_t RXC_BAD = reg::RXC_ME | reg::RXC_PE | reg::RXC_CE;

    // An MDIO access is 64 bits at 2.5 MHz at most (11.6.2.17.1, 11.6.4.1.8).
    constexpr uint32_t MDC_MAX_HZ = 2500000u;
    constexpr uint32_t MDIO_HOLD_NS = 10u;
    constexpr int64_t MDIO_ACCESS_US = 26;
    constexpr int64_t BLOCK_BOUND_US = 1000;

    constexpr uint32_t round_up(uint32_t bytes)
    {
        return (bytes + reg::DMA_ALIGN - 1u) / reg::DMA_ALIGN * reg::DMA_ALIGN;
    }

    // One direction of an open port, and where its slots and buffers are.
    struct Side
    {
        struct kos_eth* e;
        struct kos_eth_ring* ring;
        uint32_t slots;   // the offset of its descriptors in the DMA memory
        uint32_t buffers; // and of its buffers
        uint32_t wrap;    // what the last slot's status has beside the others'

        uint32_t volatile* slot(uint32_t i) const
        {
            return reinterpret_cast<uint32_t volatile*>(e->memory + slots + i * BD_BYTES);
        }

        uint32_t wrap_of(uint32_t i) const
        {
            if (i + 1u == ring->count)
            {
                return wrap;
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
            uint32_t const at = slot(ring->next)[reg::BD_BUFFER];
            ring->next = static_cast<uint16_t>(after(ring->next, 1u));
            ring->lent++;
            return e->memory + (at - e->device);
        }

        // Turns the slots so that `first` becomes slot 0, which is where the controller starts.
        void turn(uint32_t first) const
        {
            reverse(0u, first);
            reverse(first, ring->count);
            reverse(0u, ring->count);
            for (uint32_t i = 0u; i < ring->count; i++)
            {
                slot(i)[reg::BD_STATUS] = (slot(i)[reg::BD_STATUS] & ~wrap) | wrap_of(i);
            }
            ring->next = static_cast<uint16_t>(after(ring->next, ring->count - first));
        }

        // How many of the `among` slots from `next` on the controller is done with, `armed` being its bit.
        uint32_t done(uint32_t among, uint32_t armed) const
        {
            uint32_t n = 0u;
            while (n < among and (slot(after(ring->next, n))[reg::BD_STATUS] & armed) == 0u)
            {
                n++;
            }
            return n;
        }

    private:
        void reverse(uint32_t from, uint32_t to) const
        {
            while (from + 1u < to)
            {
                to--;
                for (uint32_t word = reg::BD_STATUS; word <= reg::BD_CONTROL; word++) // the buffer is between
                {
                    uint32_t const kept = slot(from)[word];
                    slot(from)[word] = slot(to)[word];
                    slot(to)[word] = kept;
                }
                from++;
            }
        }
    };

    uint32_t descriptor_bytes(uint32_t count)
    {
        return round_up(count * BD_BYTES);
    }

    Side receiver(struct kos_eth* e)
    {
        return {e, &e->rx, 0u, descriptor_bytes(e->rx.count) + descriptor_bytes(e->tx.count), reg::RX_W};
    }

    Side sender(struct kos_eth* e)
    {
        uint32_t const buffers = descriptor_bytes(e->rx.count) + descriptor_bytes(e->tx.count);
        return {e, &e->tx, descriptor_bytes(e->rx.count), buffers + e->rx.count * BUFFER_BYTES, reg::TX_W};
    }

    // How many received frames the slots count for one interrupt.
    uint32_t rx_every(struct kos_eth const* e)
    {
        if (reg::COALESCES or e->coalesce.rx_frames == 0u)
        {
            return 1u;
        }
        return e->coalesce.rx_frames;
    }

    // Gives the controller slot `i` and the buffer in it, after every other it has. `last`: none is sure to follow.
    void rx_arm(Side const& rx, uint32_t i, bool last)
    {
        struct kos_eth* const e = rx.e;
        uint32_t volatile* const bd = rx.slot(i);
        uint32_t control = 0u;
        e->rx_silent++;
        if (last or e->rx_silent >= rx_every(e))
        {
            control = reg::RXC_INT;
            e->rx_silent = 0u;
        }
        bd[reg::BD_CONTROL] = control;
        bd[reg::BD_UPDATE] = 0u;
        dma_order();
        bd[reg::BD_STATUS] = reg::RX_E | rx.wrap_of(i);
        dma_order();
    }

    void rx_go(struct kos_eth const* e)
    {
        r32(e->regs + reg::RDAR) = reg::DAR_ACTIVE;
    }

    // Puts `device` back in the ring, for the controller to fill.
    void rx_return(Side const& rx, uint32_t device)
    {
        struct kos_eth* const e = rx.e;
        uint32_t const i = rx.vacant();
        rx.slot(i)[reg::BD_BUFFER] = device;
        rx.ring->lent--;
        if (e->rx_kept != 0u)
        {
            rx_arm(rx, rx.after(i, rx.ring->count - 1u), false);
            rx_go(e);
        }
        e->rx_kept = static_cast<uint8_t>(rx_every(e) != 1u and e->rx_waits == 0u);
        if (e->rx_kept == 0u)
        {
            rx_arm(rx, i, true);
            rx_go(e);
        }
    }

    // Arms the slot rx_return keeps, as the last.
    void rx_release(Side const& rx)
    {
        if (rx.e->rx_kept != 0u)
        {
            rx.e->rx_kept = 0u;
            rx_arm(rx, rx.after(rx.vacant(), rx.ring->count - 1u), true);
            rx_go(rx.e);
        }
    }

    void raise(struct kos_eth const* e)
    {
        (void)kos_notify(e->notify); // -KOS_EALREADY is a bit still raised
    }

    // Clears `mine` before the caller's last look at its ring. The events there were, which that look is ordered
    // after.
    uint32_t events_clear(struct kos_eth const* e, uint32_t mine)
    {
        r32(e->regs + reg::EIR) = mine;
        uint32_t const events = r32(e->regs + reg::EIR);
        dma_order();
        return events;
    }

    // A bus error stopped the controller, for good: only an open clears it.
    bool dead(struct kos_eth const* e)
    {
        return (r32(e->regs + reg::EIR) & reg::EIR_EBERR) != 0u;
    }

    // What a call that found nothing answers, `other` being the event of the other direction that interrupts
    // too, or 0: it is taken off the line and told.
    int32_t nothing(struct kos_eth const* e, uint32_t events, uint32_t other)
    {
        if ((events & reg::EIR_EBERR) != 0u)
        {
            return -KOS_EIO;
        }
        if ((events & other) != 0u)
        {
            r32(e->regs + reg::EIR) = other;
            raise(e);
        }
        return -KOS_EAGAIN;
    }

    void tx_wanted_set(struct kos_eth* e, bool wanted)
    {
        uint32_t events = EVENTS;
        if (wanted)
        {
            events |= reg::EIR_TXF;
        }
        e->tx_wanted = static_cast<uint8_t>(wanted);
        r32(e->regs + reg::EIMR) = events;
    }

    uint32_t tx_event(struct kos_eth const* e)
    {
        if (e->tx_wanted != 0u)
        {
            return reg::EIR_TXF;
        }
        return 0u;
    }

    // How long the block may take over a register access of its own. passed() is asked after a look that found
    // nothing, and allows one look more past the time: the thread may have been off the core since the last.
    class Bound
    {
    public:
        bool passed()
        {
            bool const was = late_;
            late_ = kos_monotonic_now().ns >= until_.ns;
            return was;
        }

    private:
        kos_monotonic_t until_ = kos_after(kos_monotonic_now(), kos_us(BLOCK_BOUND_US));
        bool late_ = false;
    };

    // -------------------------------------------------------------------------------------------------
    // MDIO.

    int32_t mdio_access(void const* ctx, uint32_t frame)
    {
        uintptr_t const regs = static_cast<struct kos_eth const*>(ctx)->regs;
        r32(regs + reg::EIR) = reg::EIR_MII;
        r32(regs + reg::MMFR) = reg::MMFR_ST | reg::MMFR_TA | frame;
        Bound bound;
        while ((r32(regs + reg::EIR) & reg::EIR_MII) == 0u)
        {
            if (bound.passed())
            {
                return -KOS_EIO;
            }
            kos_sleep_for(kos_us(MDIO_ACCESS_US));
        }
        return static_cast<int32_t>(r32(regs + reg::MMFR) & reg::MMFR_DATA);
    }

    int32_t mdio_read(void const* ctx, uint32_t address, uint32_t at)
    {
        return mdio_access(ctx, reg::MMFR_READ | address << reg::MMFR_PA_SHIFT | at << reg::MMFR_RA_SHIFT);
    }

    int32_t mdio_write(void const* ctx, uint32_t address, uint32_t at, uint16_t value)
    {
        int32_t const rc = mdio_access(ctx, reg::MMFR_WRITE | address << reg::MMFR_PA_SHIFT
                                                | at << reg::MMFR_RA_SHIFT | value);
        if (rc < 0)
        {
            return rc;
        }
        return 0;
    }

    phy::Mdio mdio_of(struct kos_eth const* e)
    {
        return {e, mdio_read, mdio_write};
    }

    // Whether 1000 Mbit/s fits between the controller and its PHY.
    bool gigabit(struct kos_eth const* e)
    {
        return reg::GIGABIT and e->mode == static_cast<uint8_t>(board::phy_mode::rgmii);
    }

    // MSCR: the fastest MDC at or under 2.5 MHz, and the hold time of its data. 0 for a clock too fast for both.
    uint32_t mdio_speed(uint32_t clock_hz)
    {
        uint32_t const half = 2u * MDC_MAX_HZ;
        uint32_t speed = (clock_hz + half - 1u) / half - 1u;
        uint32_t const hold = static_cast<uint32_t>(
            (static_cast<uint64_t>(clock_hz) * MDIO_HOLD_NS + 999999999u) / 1000000000u - 1u);
        if (speed > reg::MSCR_SPEED_MAX or hold > reg::MSCR_HOLDTIME_MAX)
        {
            return 0u;
        }
        if (speed == 0u) // which turns MDC off
        {
            speed = 1u;
        }
        return hold << reg::MSCR_HOLDTIME_SHIFT | speed << reg::MSCR_SPEED_SHIFT;
    }

    // -------------------------------------------------------------------------------------------------
    // Coalescing.

    // The register of one direction's limits, whose ring is `depth` frames, and in them what it holds.
    uint32_t coalesce_word(uint32_t clock_hz, uint32_t depth, uint32_t* frames, uint32_t* usecs)
    {
        uint64_t const step = static_cast<uint64_t>(reg::IC_TICK_CLOCKS) * 1000000u;
        uint32_t most = reg::IC_FRAMES_MAX;
        if (depth < most)
        {
            most = depth;
        }
        uint32_t count = most;
        if (*frames != 0u and *frames < most)
        {
            count = *frames;
        }
        uint64_t ticks = reg::IC_TICKS_MAX;
        if (*usecs != 0u)
        {
            ticks = static_cast<uint64_t>(*usecs) * clock_hz / step;
        }
        if (ticks > reg::IC_TICKS_MAX)
        {
            ticks = reg::IC_TICKS_MAX;
        }
        if ((*frames == 0u and *usecs == 0u) or count == 1u or ticks == 0u)
        {
            *frames = 0u;
            *usecs = 0u;
            return 0u;
        }
        *frames = count;
        *usecs = static_cast<uint32_t>((ticks * step + clock_hz - 1u) / clock_hz);
        return reg::IC_EN | reg::IC_SYSTEM_CLOCK | count << reg::IC_FRAMES_SHIFT | static_cast<uint32_t>(ticks);
    }

    // The enable goes off ahead of new limits (11.6.2.20.2, 11.6.2.20.3).
    void coalesce_write(uintptr_t at, uint32_t word)
    {
        r32(at) = 0u;
        r32(at) = word & ~reg::IC_EN;
        r32(at) = word;
    }

    // 0 with *c as it was set, or -KOS_ENOTSUP with nothing changed.
    int32_t coalesce_apply(struct kos_eth* e, uint32_t clock_hz, struct kos_eth_coalesce* c)
    {
        if (reg::COALESCES)
        {
            coalesce_write(e->regs + reg::RXIC0,
                           coalesce_word(clock_hz, e->rx.count, &c->rx_frames, &c->rx_usecs));
            coalesce_write(e->regs + reg::TXIC0,
                           coalesce_word(clock_hz, e->tx.count, &c->tx_frames, &c->tx_usecs));
        }
        else
        {
            if (c->rx_usecs != 0u or c->tx_usecs != 0u)
            {
                return -KOS_ENOTSUP;
            }
            if (c->rx_frames > e->rx.count)
            {
                c->rx_frames = e->rx.count;
            }
            if (c->rx_frames == 1u)
            {
                c->rx_frames = 0u;
            }
            c->tx_frames = 0u;
        }
        e->coalesce = *c;
        return 0;
    }

    // -------------------------------------------------------------------------------------------------
    // The block.

    // ECR with frames stopped: the DMA is in reset, and its pointers are back at slot 0 (11.6.2.9.2).
    constexpr uint32_t ECR_IDLE = reg::ECR_FIXED | reg::ECR_DBSWP | reg::ECR_EN1588;

    void ecr_write(uintptr_t regs, uint32_t value)
    {
        r32(regs + reg::ECR) = value;
        (void)static_cast<uint32_t>(r32(regs + reg::ECR));
        dma_order();
    }

    // Through the block's reset, which clears ETHEREN first. The port's address outlives it, for the next open to
    // find. No manual says how long it lasts, and a store taken before its end would be lost: false for one that
    // does not end, or a block that takes no store after it.
    bool reset(uintptr_t regs)
    {
        uint32_t const high = r32(regs + reg::PALR);
        uint32_t const low = r32(regs + reg::PAUR);
        ecr_write(regs, reg::ECR_FIXED | reg::ECR_RESET);
        Bound bound;
        while ((r32(regs + reg::ECR) & reg::ECR_RESET) != 0u)
        {
            if (bound.passed())
            {
                return false;
            }
        }
        while (true)
        {
            r32(regs + reg::MRBR) = BUFFER_BYTES;
            if (r32(regs + reg::MRBR) == BUFFER_BYTES and r32(regs + reg::EIMR) == 0u)
            {
                r32(regs + reg::PALR) = high;
                r32(regs + reg::PAUR) = low;
                return true;
            }
            if (bound.passed())
            {
                return false;
            }
        }
    }

    // Every buffer in a slot, none of them lent.
    void rings_lay_out(struct kos_eth* e)
    {
        Side const sides[] = {receiver(e), sender(e)};
        for (Side const& side : sides)
        {
            side.ring->next = 0u;
            side.ring->lent = 0u;
            for (uint32_t i = 0u; i < side.ring->count; i++)
            {
                uint32_t volatile* const bd = side.slot(i);
                for (uint32_t word = 0u; word < reg::BD_WORDS; word++)
                {
                    bd[word] = 0u;
                }
                bd[reg::BD_BUFFER] = e->device + side.buffers + i * BUFFER_BYTES;
            }
        }
        // Armed, though nothing runs yet: an empty slot would read as a frame.
        Side const rx = receiver(e);
        for (uint32_t i = 0u; i < rx.ring->count; i++)
        {
            rx_arm(rx, i, i + 1u == rx.ring->count);
        }
    }

    uint32_t mac_high(uint8_t const* mac)
    {
        return static_cast<uint32_t>(mac[0]) << 24 | static_cast<uint32_t>(mac[1]) << 16
               | static_cast<uint32_t>(mac[2]) << 8 | mac[3];
    }

    uint32_t mac_low(uint8_t const* mac)
    {
        return static_cast<uint32_t>(mac[4]) << 24 | static_cast<uint32_t>(mac[5]) << 16;
    }

    // `cfg`'s address, or the one the block still holds from its last user. False for neither.
    bool address_settle(struct kos_eth* e, struct kos_eth_config const* cfg)
    {
        for (uint32_t i = 0u; i < KOS_ETH_ADDR_LEN; i++)
        {
            e->mac[i] = cfg->mac[i];
        }
        if ((mac_high(e->mac) | mac_low(e->mac)) != 0u)
        {
            return true;
        }
        uint32_t const high = r32(e->regs + reg::PALR);
        uint32_t const low = r32(e->regs + reg::PAUR);
        for (uint32_t i = 0u; i < 4u; i++)
        {
            e->mac[i] = static_cast<uint8_t>(high >> (24u - 8u * i));
        }
        e->mac[4] = static_cast<uint8_t>(low >> 24);
        e->mac[5] = static_cast<uint8_t>(low >> 16);
        return (mac_high(e->mac) | mac_low(e->mac)) != 0u and (e->mac[0] & 1u) == 0u;
    }

    // What no link state changes. It is written once, after the reset.
    void configure(struct kos_eth* e)
    {
        uintptr_t const regs = e->regs;
        r32(regs + reg::PALR) = mac_high(e->mac);
        r32(regs + reg::PAUR) = mac_low(e->mac);
        // The two hash tables, which are software's to initialise (11.6.4.1.17, 11.6.4.1.19): no other station,
        // and every group.
        r32(regs + reg::IAUR) = 0u;
        r32(regs + reg::IALR) = 0u;
        r32(regs + reg::GAUR) = ~0u;
        r32(regs + reg::GALR) = ~0u;
        // A frame is sent once the FIFO holds it whole, so a slow bus cuts none.
        r32(regs + reg::TFWR) = reg::TFWR_STRFWD;
        r32(regs + reg::FTRL) = BUFFER_BYTES;
    }

    // Has frames move at the speed and duplex of `state`, the controller starting at slot 0 of both rings. `keep`:
    // the frames received and not yet taken stay to be taken, and those not yet sent are sent.
    void start(struct kos_eth* e, struct kos_eth_link_state const& state, bool keep)
    {
        uintptr_t const regs = e->regs;
        Side const rx = receiver(e);
        Side const tx = sender(e);
        uint32_t const filled = static_cast<uint32_t>(rx.ring->count) - rx.ring->lent;
        // Ahead of the stop, which leaves anything in the descriptor of a frame it cuts (K64 45.5.9.2).
        uint32_t untaken = 0u;
        if (keep)
        {
            untaken = rx.done(filled - e->rx_kept, reg::RX_E);
        }
        ecr_write(regs, ECR_IDLE);

        // The empty buffers come first, then the empty slots, then the frames kept.
        rx.turn(rx.after(rx.ring->next, untaken));
        e->rx_kept = 0u;
        e->rx_silent = 0u;
        uint32_t const empty = filled - untaken;
        for (uint32_t i = 0u; i < empty; i++)
        {
            rx_arm(rx, i, i + 1u == empty);
        }
        for (uint32_t i = empty; i < static_cast<uint32_t>(rx.ring->count) - untaken; i++)
        {
            rx.slot(i)[reg::BD_STATUS] = rx.wrap_of(i);
        }

        // Slot 0 is the first frame not yet sent, or else the slot the next room given goes in.
        uint32_t const given = static_cast<uint32_t>(tx.ring->count) - tx.ring->lent;
        uint32_t sent = given;
        if (keep)
        {
            sent = tx.done(given, reg::TX_R);
        }
        tx.turn(tx.after(tx.ring->next, sent));
        for (uint32_t i = 0u; i < tx.ring->count and not keep; i++)
        {
            tx.slot(i)[reg::BD_CONTROL] = 0u;
            tx.slot(i)[reg::BD_STATUS] = tx.wrap_of(i);
        }

        uint32_t rcr = MAX_FL << reg::RCR_MAX_FL_SHIFT | reg::RCR_MII_MODE;
        uint32_t tcr = 0u;
        uint32_t ecr = ECR_IDLE | reg::ECR_ETHEREN;
        if (e->loopback == KOS_ETH_LOOP_MAC)
        {
            rcr |= reg::RCR_LOOP; // of the MII alone (11.6.4.1.10.3)
        }
        else if (e->mode == static_cast<uint8_t>(board::phy_mode::rmii))
        {
            rcr |= reg::RCR_RMII_MODE;
        }
        else if (e->mode == static_cast<uint8_t>(board::phy_mode::rgmii))
        {
            rcr |= reg::RCR_RGMII_EN;
        }
        if (e->promiscuous != 0u)
        {
            rcr |= reg::RCR_PROM;
        }
        if (state.mbps == 10u)
        {
            rcr |= reg::RCR_RMII_10T;
        }
        else if (state.mbps == 1000u)
        {
            ecr |= reg::ECR_SPEED;
        }
        if (state.full_duplex != 0u)
        {
            tcr |= reg::TCR_FDEN;
        }
        else
        {
            rcr |= reg::RCR_DRT;
        }
        r32(regs + reg::RCR) = rcr;
        r32(regs + reg::TCR) = tcr;
        // The K64F forgets these three as ETHEREN goes off, which its manual does not say. It then looks for its
        // descriptors at address 0.
        r32(regs + reg::RDSR) = e->device + rx.slots;
        r32(regs + reg::TDSR) = e->device + tx.slots;
        r32(regs + reg::MRBR) = BUFFER_BYTES;
        r32(regs + reg::EIR) = EVENTS | reg::EIR_TXF; // of the run before (11.6.4.1.6.3, ETHEREN)
        tx_wanted_set(e, false);
        ecr_write(regs, ecr);
        rx_go(e);
        if (sent != given)
        {
            r32(regs + reg::TDAR) = reg::DAR_ACTIVE;
        }
        e->run = state;
        e->link = state;
        raise(e);
    }

    board::eth_port const* port_named(char const* name)
    {
        return kickos::driver::board_device_named(board::eth_ports, board::eth_port_count, name);
    }

    int32_t pins_route(char const* name)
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

    // The port's memory: 0 with the device stopped and the two addresses in `e`, or a refusal.
    int32_t memory_get(struct kos_eth* e)
    {
        uint32_t const bytes = sender(e).buffers + e->tx.count * BUFFER_BYTES;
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

    // From a block that is on to a port that waits for its link.
    int32_t bring_up(struct kos_eth* e, struct kos_eth_config* cfg)
    {
        uint32_t const clock_hz = kos_periph_clock_hz(e->window);
        if (clock_hz == 0u or mdio_speed(clock_hz) == 0u)
        {
            return -KOS_ENOTSUP;
        }
        if (not reset(e->regs))
        {
            return -KOS_EIO;
        }
        if (not address_settle(e, cfg))
        {
            return -KOS_EINVAL;
        }
        int32_t rc = coalesce_apply(e, clock_hz, &cfg->coalesce);
        if (rc != 0)
        {
            return rc;
        }
        rc = memory_get(e);
        if (rc != 0)
        {
            return rc;
        }
        r32(e->regs + reg::MSCR) = mdio_speed(clock_hz);
        if (e->loopback != KOS_ETH_LOOP_MAC)
        {
            rc = phy::start(mdio_of(e), e->phy, gigabit(e), e->loopback == KOS_ETH_LOOP_PHY);
            if (rc != 0)
            {
                return rc;
            }
        }
        rings_lay_out(e);
        configure(e);
        if (e->loopback != KOS_ETH_LOOP_NONE)
        {
            start(e, {1u, 1u, 100u}, false);
        }
        return 0;
    }
}

namespace kickos::eth::engine
{

int32_t open(struct kos_eth* e, uint32_t window, char const* name, struct kos_eth_config* cfg)
{
    uintptr_t const regs = kos_device_block_regs(window, reg::SPAN);
    if (regs == 0u)
    {
        return -KOS_EBADF;
    }
    board::eth_port const* const port = port_named(name);
    if (not reg::GIGABIT and port->mode == board::phy_mode::rgmii)
    {
        return -KOS_ENOTSUP;
    }
    // The MAC loops MII alone, with both of its clocks from the pads (K64 45.5.12), and RMII brings one of its own.
    if (cfg->loopback == KOS_ETH_LOOP_MAC and port->mode == board::phy_mode::rmii)
    {
        return -KOS_ENOTSUP;
    }
    e->regs = regs;
    e->window = static_cast<uint16_t>(window);
    e->phy = port->phy_address;
    e->mode = static_cast<uint8_t>(port->mode);
    e->rx.count = cfg->rx_count;
    e->tx.count = cfg->tx_count;
    e->promiscuous = cfg->promiscuous;
    e->loopback = cfg->loopback;

    kos_cap_t bit = KOS_CAP_NONE;
    int32_t rc = kos_notify_badge(cfg->notify, cfg->notify_bit, &bit);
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
            (void)reset(regs);
            (void)kos_periph_disable(window);
        }
    }
    if (rc != 0)
    {
        (void)kos_handle_close(bit);
    }
    return rc;
}

int32_t rx_take(struct kos_eth* e, void const** frame)
{
    Side const rx = receiver(e);
    while (true)
    {
        if (rx.ring->lent == rx.ring->count)
        {
            e->rx_waits = 1u;
            return nothing(e, events_clear(e, reg::EIR_RXF), tx_event(e));
        }
        if (rx.ring->lent + 1u == rx.ring->count)
        {
            rx_release(rx); // it is the slot looked at, which reads as a frame until it is armed
        }
        uint32_t volatile const* const bd = rx.slot(rx.ring->next);
        if ((bd[reg::BD_STATUS] & reg::RX_E) != 0u)
        {
            rx_release(rx);
            uint32_t const events = events_clear(e, reg::EIR_RXF);
            if ((bd[reg::BD_STATUS] & reg::RX_E) != 0u)
            {
                e->rx_waits = 1u;
                return nothing(e, events, tx_event(e));
            }
        }
        e->rx_waits = 0u;
        dma_order();
        uint32_t const status = bd[reg::BD_STATUS];
        uint32_t const control = bd[reg::BD_CONTROL];
        uint32_t const len = status & reg::LENGTH_MASK; // the FCS included (Table 11-79)
        void* const buffer = rx.take();
        if ((status & reg::RX_L) != 0u and (status & RX_BAD) == 0u and (control & RXC_BAD) == 0u
            and len > FCS_BYTES)
        {
            *frame = buffer;
            return static_cast<int32_t>(len - FCS_BYTES);
        }
        e->rx_errors++;
        rx_return(rx, rx.device_of(buffer));
    }
}

int32_t rx_give(struct kos_eth* e, void const* frame)
{
    Side const rx = receiver(e);
    uint32_t const device = rx.device_of(frame);
    if (device == 0u or rx.ring->lent == 0u)
    {
        return -KOS_EINVAL;
    }
    rx_return(rx, device);
    return 0;
}

int32_t tx_take(struct kos_eth* e, void** room)
{
    if (e->link.up == 0u)
    {
        if (e->tx_wanted != 0u)
        {
            tx_wanted_set(e, false); // the controller runs on, and nobody waits for room any more
        }
        return -KOS_ENETDOWN;
    }
    if (dead(e))
    {
        return -KOS_EIO; // it sends nothing from now on, whatever room there is
    }
    Side const tx = sender(e);
    if (tx.ring->lent == tx.ring->count)
    {
        return nothing(e, events_clear(e, 0u), reg::EIR_RXF);
    }
    uint32_t volatile* const bd = tx.slot(tx.ring->next);
    if ((bd[reg::BD_STATUS] & reg::TX_R) != 0u)
    {
        tx_wanted_set(e, true);
        uint32_t const events = events_clear(e, reg::EIR_TXF);
        if ((bd[reg::BD_STATUS] & reg::TX_R) != 0u)
        {
            return nothing(e, events, reg::EIR_RXF);
        }
    }
    if (e->tx_wanted != 0u)
    {
        tx_wanted_set(e, false);
    }
    dma_order();
    if ((bd[reg::BD_CONTROL] & reg::TXC_TXE) != 0u)
    {
        e->tx_errors++;
        bd[reg::BD_CONTROL] = 0u;
    }
    *room = tx.take();
    return KOS_ETH_FRAME_MAX;
}

int32_t tx_give(struct kos_eth* e, void* room, uint32_t len)
{
    Side const tx = sender(e);
    uint32_t const device = tx.device_of(room);
    if (device == 0u or tx.ring->lent == 0u)
    {
        return -KOS_EINVAL;
    }
    if (len == 0u)
    {
        // Into the empty slot just ahead of `next`, for the next take to find.
        uint32_t const back = tx.after(tx.ring->next, static_cast<uint32_t>(tx.ring->count) - 1u);
        tx.slot(back)[reg::BD_BUFFER] = device;
        tx.ring->next = static_cast<uint16_t>(back);
        tx.ring->lent--;
        return 0;
    }
    uint32_t const i = tx.vacant();
    uint32_t volatile* const bd = tx.slot(i);
    bd[reg::BD_BUFFER] = device;
    bd[reg::BD_CONTROL] = reg::TXC_INT;
    bd[reg::BD_UPDATE] = 0u;
    dma_order();
    bd[reg::BD_STATUS] = reg::TX_R | tx.wrap_of(i) | reg::TX_L | reg::TX_TC | len;
    tx.ring->lent--;
    dma_order();
    r32(e->regs + reg::TDAR) = reg::DAR_ACTIVE;
    return 0;
}

int32_t link(struct kos_eth* e, struct kos_eth_link_state* out)
{
    if (dead(e))
    {
        return -KOS_EIO; // a restart would hide it
    }
    if (e->loopback != KOS_ETH_LOOP_NONE)
    {
        *out = e->link;
        return 0;
    }
    struct kos_eth_link_state now = {};
    int32_t const rc = phy::link(mdio_of(e), e->phy, gigabit(e), &now);
    if (rc != 0)
    {
        return rc;
    }
    if (now.up != 0u and (e->run.up == 0u or now.mbps != e->run.mbps or now.full_duplex != e->run.full_duplex))
    {
        start(e, now, false);
    }
    e->link = now;
    *out = now;
    return 0;
}

int32_t coalesce_set(struct kos_eth* e, struct kos_eth_coalesce* c)
{
    if (dead(e))
    {
        return -KOS_EIO;
    }
    uint32_t const every = rx_every(e);
    int32_t const rc = coalesce_apply(e, kos_periph_clock_hz(e->window), c);
    if (rc != 0)
    {
        return rc;
    }
    if (rx_every(e) < every and e->run.up != 0u)
    {
        struct kos_eth_link_state const link = e->link;
        start(e, e->run, true); // the armed slots count by the old setting
        e->link = link;
        return 0;
    }
    raise(e);
    return 0;
}

int32_t close(struct kos_eth* e)
{
    r32(e->regs + reg::EIMR) = 0u;
    (void)reset(e->regs);
    int32_t const rc = kos_periph_disable(e->window);
    if (rc != 0)
    {
        return rc;
    }
    (void)kos_handle_close(e->notify);
    return 0;
}

}
