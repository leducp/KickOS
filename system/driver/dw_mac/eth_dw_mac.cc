// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The Synopsys DesignWare MAC behind the Ethernet class (../front/eth_engine.h). A chip joins by:
//   - a regs/dw_mac.h in its REGDIR, the facts this file asks of it;
//   - a `classes: { eth: [] }` on the device in its chip file, and a `/dev/eth0` with its `phy` in the board's;
//   - a kos_periph_enable that turns the block on, wired to its PHY as the board says, and a kos_periph_clock_hz
//     that answers its application clock, which nothing changes while a port is open.
//
// THE DMA MEMORY: the receive descriptors, the transmit ones, then a buffer for each, the receive ones first.
//
// THE RINGS are ../front/eth_port.h's.
//
// COALESCING. A slot says whether its frame interrupts, and that is written as the slot is given to the controller.
// So one received frame in every rx_frames does, and the watchdog of the block tells of the others rx_usecs after the
// first of them. Without a time nothing tells of the others: the last slot armed interrupts too, or a ring that fills
// ahead of the count would never. Which slot is the last is known only when the program has no more to give back, so
// the newest one is kept unarmed until the next give, or until the call that finds nothing. One sent frame in every
// tx_frames interrupts, and so does a transmit ring that runs empty.
//
// THE LINE is STATUS and INTERRUPT_ENABLE, a level. Every -KOS_EAGAIN is answered in this order: the event is
// cleared, the clear is read back, and the slot is looked at again. The descriptor is written ahead of the event
// (15.2.3.3, p.15-38), so a frame whose event the clear took is seen by that look, and one that comes later raises
// the event again and keeps the line up. What the clear takes of the other direction is owed to the caller, and
// kos_notify pays it.

#include <kickos/driver/eth.h>
#include <kickos/driver/window.h>

#include <kickos/io/dma_order.h>
#include <kickos/io/mmio.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <regs/dw_mac.h>

#include "../front/eth_engine.h"
#include "../front/eth_phy.h"
#include "../front/eth_port.h"
#include "dw_mac_regs.h"

#include <stdint.h>

namespace
{
    namespace board = kickos::eth::board;
    namespace reg = kickos::dw_mac;
    namespace phy = kickos::eth::phy;
    using kickos::eth::BUFFER_BYTES;
    using kickos::eth::Bound;
    using kickos::eth::FCS_BYTES;
    using kickos::eth::raise;
    using Side = kickos::eth::RingSide<reg::BD_WORDS, reg::BD_BUFFER>;

    constexpr uint32_t BD_BYTES = reg::BD_WORDS * 4u;

    // What wakes the task while no send was refused.
    constexpr uint32_t EVENTS = reg::ST_NIS | reg::ST_RI | reg::ST_AIS | reg::ST_FBI;
    constexpr uint32_t RX_EVENTS = reg::ST_NIS | reg::ST_RI;

    constexpr int64_t MDIO_ACCESS_US = 28; // 64 bits at 2.3 MHz
    constexpr int64_t BLOCK_BOUND_US = 3000;
    // How long the frames on the wire may take: two of the longest at 10 Mbit/s, or one in half duplex that collides
    // 16 times (its waits are 512 bits, up to 1023 of them).
    constexpr int64_t WIRE_BOUND_US = 1000000;
    // How long the DMA may take to stop ahead of a reset of the block: two of the longest frames at 10 Mbit/s. A sender that
    // takes longer waits for the wire with its frame whole in the FIFO, off the bus.
    constexpr int64_t STOP_BOUND_US = 3000;
    // How long a PHY may take out of its own reset at power on.
    constexpr int64_t PHY_BOUND_US = 1000000;
    constexpr int64_t POLL_US = 50;

    // The block reads the descriptor behind the one it fills before it hands that one over (p.15-42): in a ring of
    // one it reads the same again, and writes the next frame over a buffer that is the program's.
    constexpr uint16_t RX_COUNT_MIN = 2;

    Side receiver(struct kos_eth* e)
    {
        return {e, &e->rx, 0u, (e->rx.count + e->tx.count) * BD_BYTES};
    }

    Side sender(struct kos_eth* e)
    {
        return {e, &e->tx, e->rx.count * BD_BYTES,
                (e->rx.count + e->tx.count) * BD_BYTES + e->rx.count * BUFFER_BYTES};
    }

    // How many received frames the slots count for one interrupt, and whether nothing else would tell of fewer.
    uint32_t rx_every(struct kos_eth const* e)
    {
        if (e->coalesce.rx_frames != 0u)
        {
            return e->coalesce.rx_frames;
        }
        if (e->coalesce.rx_usecs != 0u)
        {
            return UINT32_MAX;
        }
        return 1u;
    }

    bool rx_untimed(struct kos_eth const* e)
    {
        return e->coalesce.rx_frames != 0u and e->coalesce.rx_usecs == 0u;
    }

    // The control word of slot `i`, armed behind every other. `last`: none is sure to follow it.
    uint32_t rx_control(Side const& rx, uint32_t i, bool last)
    {
        struct kos_eth* const e = rx.e;
        uint32_t const control = rx.end(i, reg::BD.rxc_rer) | BUFFER_BYTES;
        e->rx_silent++;
        if ((last and rx_untimed(e)) or e->rx_silent >= rx_every(e))
        {
            e->rx_silent = 0u;
            return control;
        }
        return control | reg::RXC_DIC;
    }

    // Gives the controller slot `i` and the buffer in it, after every other it has.
    void rx_arm(Side const& rx, uint32_t i, bool last)
    {
        uint32_t volatile* const bd = rx.slot(i);
        bd[reg::BD_CONTROL] = rx_control(rx, i, last);
        dma_order();
        bd[reg::BD_STATUS] = reg::OWN;
        dma_order();
    }

    void rx_go(struct kos_eth const* e)
    {
        r32(e->regs + reg::RECEIVE_POLL_DEMAND) = 1u;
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
        e->rx_kept = static_cast<uint8_t>(rx_untimed(e) and e->rx_waits == 0u);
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

    // Clears `mine` before the caller's last look at its ring. The events there were, which that look is ordered
    // after.
    uint32_t events_clear(struct kos_eth const* e, uint32_t mine)
    {
        r32(e->regs + reg::STATUS) = mine;
        uint32_t const events = r32(e->regs + reg::STATUS);
        dma_order();
        return events;
    }

    // A bus error stopped the controller, for good: only an open clears it.
    bool dead(struct kos_eth const* e)
    {
        return (r32(e->regs + reg::STATUS) & reg::ST_FBI) != 0u;
    }

    // What a call that found nothing answers, `other` being the event of the other direction that interrupts
    // too, or 0: it is taken off the line and told.
    int32_t nothing(struct kos_eth const* e, uint32_t events, uint32_t other)
    {
        if ((events & reg::ST_FBI) != 0u)
        {
            return -KOS_EIO;
        }
        if ((events & other & ~reg::ST_NIS) != 0u)
        {
            r32(e->regs + reg::STATUS) = other;
            raise(e);
        }
        return -KOS_EAGAIN;
    }

    // What tells of room in the transmit ring.
    uint32_t tx_events(struct kos_eth const* e)
    {
        if (e->coalesce.tx_frames != 0u)
        {
            return reg::ST_NIS | reg::ST_TI | reg::ST_TU;
        }
        return reg::ST_NIS | reg::ST_TI;
    }

    void tx_wanted_set(struct kos_eth* e, bool wanted)
    {
        uint32_t events = EVENTS;
        if (wanted)
        {
            events |= tx_events(e);
        }
        e->tx_wanted = static_cast<uint8_t>(wanted);
        r32(e->regs + reg::INTERRUPT_ENABLE) = events;
        if (not wanted)
        {
            // The summary stands on past the enable of what raised it, and comes back for an event that is still there.
            r32(e->regs + reg::STATUS) = tx_events(e);
        }
    }

    uint32_t tx_event(struct kos_eth const* e)
    {
        if (e->tx_wanted != 0u)
        {
            return tx_events(e);
        }
        return 0u;
    }

    // The bit of slot `i` whose frame interrupts once it is sent.
    uint32_t tx_telling(Side const& tx, uint32_t i)
    {
        uint32_t const frames = tx.e->coalesce.tx_frames;
        if (frames != 0u and (i + 1u) % frames != 0u and i + 1u != tx.ring->count)
        {
            return 0u;
        }
        return reg::BD.tx_ic;
    }

    // Whether the `bits` of the register at `at` come to 0 in time. The thread sleeps between two looks.
    bool cleared(uintptr_t at, uint32_t bits, int64_t bound_us, int64_t between_us)
    {
        Bound bound(bound_us);
        while ((r32(at) & bits) != 0u)
        {
            if (bound.passed())
            {
                return false;
            }
            kos_sleep_for(kos_us(between_us));
        }
        return true;
    }

    // -------------------------------------------------------------------------------------------------
    // MDIO.

    // MII_ADDRESS.CR: the divider that gives the fastest MDC at or under 2.5 MHz (15.2.8.1, p.15-80).
    uint32_t mdio_range(uint32_t clock_hz)
    {
        struct Range
        {
            uint32_t below_hz;
            uint32_t code;
        };
        constexpr Range RANGES[] = {
            {35000000u, 2u}, {60000000u, 3u}, {100000000u, 0u}, {150000000u, 1u}, {250000000u, 4u},
        };
        for (Range const& range : RANGES)
        {
            if (clock_hz < range.below_hz)
            {
                return range.code;
            }
        }
        return 5u;
    }

    int32_t mdio_access(void const* ctx, uint32_t address, uint32_t at, uint32_t write)
    {
        struct kos_eth const* const e = static_cast<struct kos_eth const*>(ctx);
        uintptr_t const busy = e->regs + reg::MII_ADDRESS;
        r32(busy) = address << reg::MII_PA_SHIFT | at << reg::MII_MR_SHIFT
                    | mdio_range(kos_periph_clock_hz(e->window)) << reg::MII_CR_SHIFT | write | reg::MII_BUSY;
        if (not cleared(busy, reg::MII_BUSY, BLOCK_BOUND_US, MDIO_ACCESS_US))
        {
            return -KOS_EIO;
        }
        return static_cast<int32_t>(r32(e->regs + reg::MII_DATA) & reg::MII_DATA_MASK);
    }

    int32_t mdio_read(void const* ctx, uint32_t address, uint32_t at)
    {
        return mdio_access(ctx, address, at, 0u);
    }

    int32_t mdio_write(void const* ctx, uint32_t address, uint32_t at, uint16_t value)
    {
        r32(static_cast<struct kos_eth const*>(ctx)->regs + reg::MII_DATA) = value;
        int32_t const rc = mdio_access(ctx, address, at, reg::MII_WRITE);
        if (rc < 0)
        {
            return rc;
        }
        return 0;
    }

    // Has a PHY inside the chip make its clock. -KOS_ENXIO for one that takes no access yet: the page that does not read
    // back tells, and nothing is written to the wrong one.
    int32_t phy_power(struct kos_eth const* e)
    {
        constexpr uint32_t PAGE = 31u;
        if (reg::PHY_POWER_PAGE == 0u)
        {
            return 0;
        }
        int32_t rc = mdio_write(e, e->phy, PAGE, reg::PHY_POWER_PAGE);
        if (rc == 0)
        {
            rc = mdio_read(e, e->phy, PAGE);
        }
        if (rc >= 0 and rc != reg::PHY_POWER_PAGE)
        {
            return -KOS_ENXIO;
        }
        if (rc >= 0)
        {
            rc = mdio_write(e, e->phy, reg::PHY_POWER, reg::PHY_POWER_ON);
        }
        if (rc == 0)
        {
            rc = mdio_write(e, e->phy, PAGE, 0u);
        }
        return rc;
    }

    int32_t phy_start(struct kos_eth const* e)
    {
        int32_t const rc = phy_power(e);
        if (rc < 0)
        {
            return rc;
        }
        return phy::start({e, mdio_read, mdio_write}, e->phy, false, e->loopback == KOS_ETH_LOOP_PHY);
    }

    // -------------------------------------------------------------------------------------------------
    // The block.

    // Stops the direction of `run` behind the frames under way. False for one that does not stop.
    bool dma_hold(struct kos_eth const* e, uint32_t run, uint32_t state, int64_t bound_us)
    {
        uintptr_t const mode = e->regs + reg::OPERATION_MODE;
        r32(mode) = r32(mode) & ~run;
        return cleared(e->regs + reg::STATUS, state, bound_us, POLL_US);
    }

    // Has the DMA leave the bus. A reset under a transfer may hang the system (CV1800B datasheet, 3.1.2.5). After a bus
    // error it is off already, and a reset under way takes no store.
    void dma_stop(struct kos_eth const* e)
    {
        if (dead(e) or (r32(e->regs + reg::BUS_MODE) & reg::BUS_SWR) != 0u)
        {
            return;
        }
        (void)dma_hold(e, reg::OP_ST, reg::ST_TS, STOP_BOUND_US);
        (void)dma_hold(e, reg::OP_SR, reg::ST_RS, STOP_BOUND_US);
    }

    // The port's address outlives a reset of the block, for an open that gives none. It does not outlive the chip's own
    // reset of it, which kos_periph_disable may be.
    struct Station
    {
        uint32_t high;
        uint32_t low;
    };

    Station reset_begin(struct kos_eth const* e)
    {
        Station const held = {r32(e->regs + reg::MAC_ADDRESS0_HIGH), r32(e->regs + reg::MAC_ADDRESS0_LOW)};
        dma_stop(e);
        r32(e->regs + reg::BUS_MODE) = reg::BUS_SWR;
        return held;
    }

    bool reset_over(struct kos_eth const* e, Station const& held)
    {
        if (not cleared(e->regs + reg::BUS_MODE, reg::BUS_SWR, BLOCK_BOUND_US, POLL_US))
        {
            return false;
        }
        r32(e->regs + reg::MAC_ADDRESS0_HIGH) = held.high;
        r32(e->regs + reg::MAC_ADDRESS0_LOW) = held.low;
        return true;
    }

    // Stops the block's DMA.
    void stop(struct kos_eth const* e)
    {
        Station const held = reset_begin(e);
        (void)reset_over(e, held);
    }

    // Through the block's reset with the PHY started. The reset does not end while the PHY gives no clock (15.6,
    // BUS_MODE.SWR), as in a reset of its own or powered down by its last user: it is started for that too, which the
    // block can do without one. 0 or a refusal.
    int32_t reset(struct kos_eth const* e)
    {
        Station const held = reset_begin(e);
        Bound bound(PHY_BOUND_US);
        while (true)
        {
            bool const over = reset_over(e, held);
            int32_t const rc = phy_start(e);
            if (over and rc != -KOS_ENXIO)
            {
                return rc;
            }
            if (bound.passed())
            {
                if (rc == -KOS_ENXIO)
                {
                    return rc;
                }
                return -KOS_EIO;
            }
        }
    }

    // A count as a ring of `depth` can keep it, one frame being the same as none.
    uint32_t at_most(uint32_t frames, uint32_t depth)
    {
        if (frames > depth)
        {
            frames = depth;
        }
        if (frames == 1u)
        {
            return 0u;
        }
        return frames;
    }

    // Takes `c` over, as near as the block comes to it, and says so in it.
    void coalesce_take(struct kos_eth* e, uint32_t clock_hz, struct kos_eth_coalesce* c)
    {
        uint64_t const step = static_cast<uint64_t>(reg::WATCHDOG_CLOCKS) * 1000000u;
        uint64_t ticks = static_cast<uint64_t>(c->rx_usecs) * clock_hz / step;
        if (ticks > reg::WATCHDOG_MAX)
        {
            ticks = reg::WATCHDOG_MAX;
        }
        if (c->rx_frames == 1u or (c->rx_usecs != 0u and ticks == 0u))
        {
            c->rx_frames = 0u;
            ticks = 0u;
        }
        c->rx_frames = at_most(c->rx_frames, e->rx.count);
        c->rx_usecs = static_cast<uint32_t>((ticks * step + clock_hz - 1u) / clock_hz);
        c->tx_frames = at_most(c->tx_frames, e->tx.count);
        r32(e->regs + reg::RECEIVE_WATCHDOG) = static_cast<uint32_t>(ticks);
        e->coalesce = *c;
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
                bd[reg::BD_STATUS] = 0u;
                bd[reg::BD_CONTROL] = 0u;
                bd[reg::BD_BUFFER] = e->device + side.buffers + i * BUFFER_BYTES;
                bd[reg::BD_BUFFER + 1u] = 0u;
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
        return static_cast<uint32_t>(mac[5]) << 8 | mac[4];
    }

    uint32_t mac_low(uint8_t const* mac)
    {
        return static_cast<uint32_t>(mac[3]) << 24 | static_cast<uint32_t>(mac[2]) << 16
               | static_cast<uint32_t>(mac[1]) << 8 | mac[0];
    }

    // `cfg`'s address, or the one the block still holds from its last user. False for neither: after a reset of the
    // chip it holds a group address.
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
        uint32_t const high = r32(e->regs + reg::MAC_ADDRESS0_HIGH);
        uint32_t const low = r32(e->regs + reg::MAC_ADDRESS0_LOW);
        for (uint32_t i = 0u; i < 4u; i++)
        {
            e->mac[i] = static_cast<uint8_t>(low >> (8u * i));
        }
        e->mac[4] = static_cast<uint8_t>(high);
        e->mac[5] = static_cast<uint8_t>(high >> 8);
        return (mac_high(e->mac) | mac_low(e->mac)) != 0u and (e->mac[0] & 1u) == 0u;
    }

    // What no link state changes. It is written once, after the reset.
    void configure(struct kos_eth* e)
    {
        uintptr_t const regs = e->regs;
        r32(regs + reg::BUS_MODE) = reg::BUS_MODE_RUN;
        // The low half last: it is what hands both over (p.15-160).
        r32(regs + reg::MAC_ADDRESS0_HIGH) = mac_high(e->mac);
        r32(regs + reg::MAC_ADDRESS0_LOW) = mac_low(e->mac);
        uint32_t filter = reg::FILTER_PM;
        if (e->promiscuous != 0u)
        {
            filter |= reg::FILTER_PR;
        }
        r32(regs + reg::MAC_FRAME_FILTER) = filter;
        // A counter that comes to half its range raises the line, and only a read of that counter lowers it.
        r32(regs + reg::MMC_RECEIVE_INTERRUPT_MASK) = ~0u;
        r32(regs + reg::MMC_TRANSMIT_INTERRUPT_MASK) = ~0u;
        r32(regs + reg::MMC_IPC_RECEIVE_INTERRUPT_MASK) = ~0u;
        r32(regs + reg::INTERRUPT_MASK) = reg::INTERRUPT_MASK_ALL;
        r32(regs + reg::RECEIVE_LIST) = e->device + receiver(e).slots;
        r32(regs + reg::TRANSMIT_LIST) = e->device + sender(e).slots;
    }

    // Has both directions of the DMA run. A received frame leaves the FIFO once it is whole: read earlier, one that
    // overflows it may corrupt others (XMC4500 errata sheet, ETH_CM.002).
    void dma_run(struct kos_eth const* e)
    {
        uint32_t op = reg::OP_RSF | reg::OP_DFF | reg::OP_TSF | reg::OP_FEF | reg::OP_ST | reg::OP_SR;
        // The next frame is read while the last one is on the wire. That takes three descriptors (15.2.3.2, p.15-33),
        // and it tells of an empty ring ahead of the last two frames, which a count relies on.
        if (e->tx.count > 2u and e->coalesce.tx_frames == 0u)
        {
            op |= reg::OP_OSF;
        }
        r32(e->regs + reg::OPERATION_MODE) = op;
    }

    // Has the slots the controller owns interrupt as e->coalesce says, its DMA being stopped.
    void slots_retell(struct kos_eth* e)
    {
        Side const rx = receiver(e);
        uint32_t const filled = static_cast<uint32_t>(rx.ring->count) - rx.ring->lent;
        e->rx_silent = 0u;
        for (uint32_t k = 0u; k < filled; k++)
        {
            uint32_t const i = rx.after(rx.ring->next, k);
            if ((rx.slot(i)[reg::BD_STATUS] & reg::OWN) != 0u)
            {
                rx.slot(i)[reg::BD_CONTROL] = rx_control(rx, i, k + 1u == filled);
            }
        }
        Side const tx = sender(e);
        for (uint32_t i = 0u; i < tx.ring->count; i++)
        {
            uint32_t volatile* const bd = tx.slot(i);
            if ((bd[reg::BD_STATUS] & reg::OWN) != 0u)
            {
                bd[reg::BD.tx_word] = (bd[reg::BD.tx_word] & ~reg::BD.tx_ic) | tx_telling(tx, i);
            }
        }
        dma_order();
    }

    // Has frames move at the speed and duplex of `state`. -KOS_EIO for a MAC that never ends its last frame.
    int32_t start(struct kos_eth* e, struct kos_eth_link_state const& state)
    {
        uintptr_t const regs = e->regs;
        uint32_t config = reg::CFG_TWOKPE;
        if (state.mbps == 100u)
        {
            config |= reg::CFG_FES;
        }
        if (state.full_duplex != 0u)
        {
            config |= reg::CFG_DM;
        }
        else
        {
            config |= reg::CFG_DO;
        }
        if (e->loopback == KOS_ETH_LOOP_MAC)
        {
            config |= reg::CFG_LM;
        }
        if (e->run.up != 0u)
        {
            uint32_t const now = r32(regs + reg::MAC_CONFIGURATION);
            r32(regs + reg::MAC_CONFIGURATION) = now & ~(reg::CFG_TE | reg::CFG_RE);
            if (not cleared(regs + reg::MAC_DEBUG, reg::DEBUG_MII_BUSY, WIRE_BOUND_US, POLL_US))
            {
                // It is left stopped: no send is taken, and the next kos_eth_link starts it, whatever link that finds.
                e->run.mbps = 0u;
                e->link = {};
                return -KOS_EIO;
            }
        }
        r32(regs + reg::MAC_CONFIGURATION) = config;
        // The MAC takes a store in over some clocks of the MII, 400 ns each at 10 Mbit/s (p.15-160).
        kos_sleep_for(kos_us(POLL_US));
        r32(regs + reg::MAC_CONFIGURATION) = config | reg::CFG_TE | reg::CFG_RE;
        if (e->run.up == 0u)
        {
            r32(regs + reg::STATUS) = ~0u;
            tx_wanted_set(e, false);
            dma_run(e);
        }
        e->run = state;
        e->link = state;
        raise(e);
        return 0;
    }

    // From a block that is on to a port that waits for its link.
    int32_t bring_up(struct kos_eth* e, struct kos_eth_config* cfg)
    {
        if (e->rx.count < RX_COUNT_MIN)
        {
            e->rx.count = RX_COUNT_MIN;
        }
        uint32_t const clock_hz = kos_periph_clock_hz(e->window);
        if (clock_hz < reg::CLOCK_MIN_HZ)
        {
            return -KOS_ENOTSUP;
        }
        int32_t rc = reset(e);
        if (rc != 0)
        {
            return rc;
        }
        if (not address_settle(e, cfg))
        {
            return -KOS_EINVAL;
        }
        coalesce_take(e, clock_hz, &cfg->coalesce);
        rc = kickos::eth::memory_get(e, sender(e).buffers + e->tx.count * BUFFER_BYTES);
        if (rc != 0)
        {
            return rc;
        }
        rings_lay_out(e);
        configure(e);
        if (e->loopback != KOS_ETH_LOOP_NONE)
        {
            return start(e, {1u, 1u, 100u});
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
    // No timer of the block counts sent frames.
    if (kickos::eth::port_named(name)->mode == board::phy_mode::rgmii or cfg->coalesce.tx_usecs != 0u)
    {
        return -KOS_ENOTSUP;
    }
    return port_open(e, regs, window, name, cfg, bring_up, stop);
}

int32_t rx_take(struct kos_eth* e, void const** frame)
{
    Side const rx = receiver(e);
    while (true)
    {
        if (rx.ring->lent == rx.ring->count)
        {
            e->rx_waits = 1u;
            return nothing(e, events_clear(e, RX_EVENTS), tx_event(e));
        }
        if (rx.ring->lent + 1u == rx.ring->count)
        {
            rx_release(rx); // it is the slot looked at, which reads as a frame until it is armed
        }
        uint32_t volatile const* const bd = rx.slot(rx.ring->next);
        if ((bd[reg::BD_STATUS] & reg::OWN) != 0u)
        {
            rx_release(rx);
            uint32_t const events = events_clear(e, RX_EVENTS);
            if ((bd[reg::BD_STATUS] & reg::OWN) != 0u)
            {
                e->rx_waits = 1u;
                return nothing(e, events, tx_event(e));
            }
        }
        e->rx_waits = 0u;
        dma_order();
        uint32_t const status = bd[reg::BD_STATUS];
        uint32_t const len = (status >> reg::RX_LENGTH_SHIFT) & reg::RX_LENGTH_MASK; // the FCS included
        void* const buffer = rx.take();
        constexpr uint32_t WHOLE = reg::RX_FS | reg::RX_LS;
        if ((status & (WHOLE | reg::ES)) == WHOLE and len > FCS_BYTES and len <= KOS_ETH_FRAME_MAX + FCS_BYTES)
        {
            *frame = buffer;
            return static_cast<int32_t>(len - FCS_BYTES);
        }
        if ((status & reg::RX_LS) != 0u)
        {
            e->rx_errors++; // once for a frame over two buffers
        }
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
        return nothing(e, events_clear(e, 0u), RX_EVENTS);
    }
    uint32_t volatile* const bd = tx.slot(tx.ring->next);
    if ((bd[reg::BD_STATUS] & reg::OWN) != 0u)
    {
        tx_wanted_set(e, true);
        uint32_t const events = events_clear(e, tx_events(e));
        if ((bd[reg::BD_STATUS] & reg::OWN) != 0u)
        {
            return nothing(e, events, RX_EVENTS);
        }
    }
    if (e->tx_wanted != 0u)
    {
        tx_wanted_set(e, false);
    }
    dma_order();
    if ((bd[reg::BD_STATUS] & reg::ES) != 0u)
    {
        e->tx_errors++;
        bd[reg::BD_STATUS] = 0u;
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
        tx.untake(device);
        return 0;
    }
    uint32_t const i = tx.vacant();
    uint32_t volatile* const bd = tx.slot(i);
    bd[reg::BD_BUFFER] = device;
    uint32_t words[] = {reg::OWN, len};
    static_assert(reg::BD_STATUS == 0u and reg::BD_CONTROL == 1u);
    words[reg::BD.tx_word] |= reg::BD.tx_ls | reg::BD.tx_fs | tx_telling(tx, i) | tx.end(i, reg::BD.tx_ter);
    bd[reg::BD_CONTROL] = words[reg::BD_CONTROL];
    dma_order();
    bd[reg::BD_STATUS] = words[reg::BD_STATUS];
    tx.ring->lent--;
    dma_order();
    r32(e->regs + reg::TRANSMIT_POLL_DEMAND) = 1u;
    return 0;
}

int32_t link(struct kos_eth* e, struct kos_eth_link_state* out)
{
    if (dead(e))
    {
        return -KOS_EIO;
    }
    if (e->loopback != KOS_ETH_LOOP_NONE)
    {
        *out = e->link;
        return 0;
    }
    struct kos_eth_link_state now = {};
    int32_t rc = phy::link({e, mdio_read, mdio_write}, e->phy, false, &now);
    if (rc == 0 and now.up != 0u
        and (e->run.up == 0u or now.mbps != e->run.mbps or now.full_duplex != e->run.full_duplex))
    {
        rc = start(e, now);
    }
    if (rc != 0)
    {
        return rc;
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
    if (c->tx_usecs != 0u)
    {
        return -KOS_ENOTSUP;
    }
    // Each direction goes on where it stopped, with the descriptors read anew. What comes in between waits in the
    // FIFO, so the receiver is the last to stop.
    if (not dma_hold(e, reg::OP_ST, reg::ST_TS, WIRE_BOUND_US)
        or not dma_hold(e, reg::OP_SR, reg::ST_RS, WIRE_BOUND_US))
    {
        if (e->run.up != 0u)
        {
            dma_run(e);
        }
        return -KOS_EIO;
    }
    coalesce_take(e, kos_periph_clock_hz(e->window), c);
    tx_wanted_set(e, e->tx_wanted != 0u);
    slots_retell(e);
    if (e->run.up != 0u)
    {
        dma_run(e);
    }
    raise(e);
    return 0;
}

int32_t close(struct kos_eth* e)
{
    r32(e->regs + reg::INTERRUPT_ENABLE) = 0u;
    stop(e);
    return port_close(e);
}

}
