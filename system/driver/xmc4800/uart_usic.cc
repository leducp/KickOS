// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// XMC4800 USIC backend of <kickos/driver/uart.h>, for a channel kickos_xmc_usic_init has
// already given a divisor and a frame: any other leaves reset with no divisor and is refused
// -KOS_ENOTSUP. The open releases the module's clock gate and reset, and routes the pins of the
// channel's board row; the channel only transmits, so the input a row wires is routed to its pad
// and read by nothing.
//
// Register addresses / bit fields are clean-room from the XMC4700/XMC4800 Reference Manual
// (V1.3, 2016-07); no XMCLib/DAVE/CMSIS vendor source. "RM p.NN" are the manual's printed
// pages, "RM n.n.n" its printed section numbers.

#include <kickos/driver/uart.h>

#include "../front/uart_engine.h"
#include "../front/uart_pins.h"

#include <kickos/driver/held_line.h>
#include <kickos/io/mmio.h>    // r32
#include <kickos/sys.h>        // kos_periph_reg_write, kos_periph_clock_hz
#include <kickos/sys/errno.h>  // KOS_EBADF, KOS_EPERM, KOS_ENOTSUP, KOS_EBUSY

#include <regs/usic.h>

#include <stdint.h>

namespace
{
    namespace ru = kickos::xmc::reg::usic;

    // The transmit FIFO's event is the one interrupt used, so none of CCR's is enabled.
    constexpr uint32_t CCR_WORD = ru::CCR_MODE_ASC;

    // Half of the module's FIFO for each channel: the other one may be another task's.
    constexpr uint32_t TX_FIFO_LOG2 = 5u;
    constexpr uint32_t TX_FIFO = 1u << TX_FIFO_LOG2;
    static_assert(2u * TX_FIFO == ru::FIFO_ENTRIES, "a channel's FIFO reaches into the other's");
    constexpr uintptr_t CHANNEL_1 = 0x200u;
    // The interrupt comes as the level drops under this, with that many words still to go.
    constexpr uint32_t TX_LOW = 8u;

    // What kickos_xmc_usic_init programmed into SCTR (WLE/FLE = 8 bits) and PCR (no parity,
    // one stop bit).
    constexpr uint8_t FRAME_DATA_BITS = 8u;
    constexpr uint8_t FRAME_STOP_BITS = 1u;

    // fASC = fPERIPH * STEP/1024 / ((PDIV+1) * (PCTQ+1) * (DCTQ+1)) (RM eq.18.6, RM 18.3.3.2
    // p.18-60; fractional divider RM eq.18.2 p.18-27). That form holds only for DM =
    // fractional and the three divider-chain selects at 0, so both are checked: a chain this
    // does not express would report a rate four times too high.
    //
    // Truncating, so the answer is the achieved rate rounded DOWN: the 72 MHz 115200 point is
    // 115199.5 baud on the wire and reports 115199.
    int32_t achieved_baud(struct kos_uart const* u)
    {
        uint32_t const fperiph = kos_periph_clock_hz(u->window);
        if (fperiph == 0u)
        {
            return -KOS_ENOTSUP;
        }
        uint32_t const fdr = r32(u->regs + ru::off::FDR);
        if ((fdr & ru::FDR_DM_MASK) != ru::FDR_DM_FRACTIONAL)
        {
            return -KOS_ENOTSUP;
        }
        uint32_t const brg = r32(u->regs + ru::off::BRG);
        if ((brg & ru::BRG_CHAIN_EQ186_MASK) != 0u)
        {
            return -KOS_ENOTSUP;
        }
        uint64_t const step = fdr & ru::FDR_STEP_MASK;
        uint64_t const pdiv = ((brg & ru::BRG_PDIV_MASK) >> ru::BRG_PDIV_SHIFT) + 1u;
        uint64_t const pctq = ((brg & ru::BRG_PCTQ_MASK) >> ru::BRG_PCTQ_SHIFT) + 1u;
        uint64_t const dctq = ((brg & ru::BRG_DCTQ_MASK) >> ru::BRG_DCTQ_SHIFT) + 1u;
        uint64_t const rate = (static_cast<uint64_t>(fperiph) * step) / (1024u * pdiv * pctq * dctq);
        if (rate == 0u)
        {
            return -KOS_ENOTSUP; // STEP=0 stops the divider
        }
        return static_cast<int32_t>(rate);
    }

    // The first of its module's service requests the task holds, `device` being what open_window() takes.
    uint16_t line_held(char const* device)
    {
        KICKOS_CHIP_NAMESPACE::board::device const* const row = kickos::driver::front::uart_row(device);
        if (row != nullptr)
        {
            return kickos::driver::held_line(row->device);
        }
        return kickos::driver::held_line(device);
    }

    // The words in the transmit FIFO, one still on its way in included.
    uint32_t level(uintptr_t regs)
    {
        uint32_t const fifo = r32(regs + ru::off::TRBSR);
        uint32_t words = (fifo & ru::TRBSR_TBFLVL_MASK) >> ru::TRBSR_TBFLVL_SHIFT;
        if ((fifo & ru::TRBSR_TBUS) != 0u)
        {
            words++;
        }
        return words;
    }

    // As many of the `n` bytes as the transmit FIFO has room for.
    uint32_t fill(uintptr_t regs, unsigned char const* src, uint32_t n)
    {
        uint32_t const held = level(regs);
        uint32_t room = 0u;
        if (held < TX_FIFO)
        {
            room = TX_FIFO - held;
        }
        if (n > room)
        {
            n = room;
        }
        for (uint32_t i = 0u; i < n; i++)
        {
            r32(regs + ru::off::IN0) = static_cast<uint32_t>(src[i]);
        }
        return n;
    }
}

namespace kickos::uart::engine
{

int32_t open_window(struct kos_uart* u, uint32_t window, char const* device,
                    struct kos_uart_config const* cfg)
{
    struct kos_uart found;
    int32_t const bad = kickos::driver::front::uart_open_begin(u, window, cfg, &found);
    if (bad != 0)
    {
        return bad;
    }
    uintptr_t const regs = found.regs;
    if (cfg->data_bits != FRAME_DATA_BITS or cfg->parity != KOS_UART_PARITY_NONE or
        cfg->stop_bits != FRAME_STOP_BITS)
    {
        return -KOS_ENOTSUP;
    }

    if (cfg->line_index > ru::INPR_SR_LAST)
    {
        return -KOS_EINVAL;
    }

    // A module in reset answers a read with all ones and no fault.
    int32_t const on = kickos::driver::front::uart_block_on(window);
    if (on != 0)
    {
        return on;
    }

    // FDR and BRG are Write = PV (RM Table 18-20, p.18-155) and the seam's allowlist carries a
    // CCR entry only, so the kernel's setting is the one this channel has. A request rounds to
    // it where it is nearer to its rate than to the rates one STEP of the fractional divider
    // either side (RM eq.18.2), which are that rate x (STEP +- 1) / STEP.
    int32_t const running = achieved_baud(&found);
    if (running < 0)
    {
        return running;
    }
    if (cfg->baud != 0u)
    {
        uint64_t const step = r32(regs + ru::off::FDR) & ru::FDR_STEP_MASK;
        uint64_t off = static_cast<uint64_t>(cfg->baud) - static_cast<uint32_t>(running);
        if (cfg->baud < static_cast<uint32_t>(running))
        {
            off = static_cast<uint32_t>(running) - static_cast<uint64_t>(cfg->baud);
        }
        if (off * 2u * step > static_cast<uint32_t>(running))
        {
            return -KOS_ENOTSUP;
        }
    }

    int32_t const routed = kickos::driver::front::uart_pins_route(device);
    if (routed != 0)
    {
        return routed;
    }

    uint16_t line = cfg->line_index;
    if (line == 0u)
    {
        line = line_held(device);
    }
    // The start is taken only where the FIFO is still off (RM p.18-215). One that a dead driver left
    // on keeps its words, which go out first.
    uint32_t first = 0u;
    if ((regs & CHANNEL_1) != 0u)
    {
        first = TX_FIFO;
    }
    r32(regs + ru::off::TBCTR) = (first << ru::FIFO_DPTR_SHIFT) | (TX_FIFO_LOG2 << ru::FIFO_SIZE_SHIFT)
                                 | (TX_LOW << ru::FIFO_LIMIT_SHIFT)
                                 | (static_cast<uint32_t>(line) << ru::TBCTR_STBINP_SHIFT);

    // CCR is Write = PV: an unprivileged store is discarded by the bus with NO fault, so the
    // read-back is the only evidence either way.
    if (kos_periph_reg_write(window, ru::off::CCR, CCR_WORD) != 0)
    {
        return -KOS_EPERM;
    }
    if (r32(regs + ru::off::CCR) != CCR_WORD)
    {
        return -KOS_EPERM;
    }
    *u = found;
    return running;
}

int32_t read(struct kos_uart*, unsigned char*, uint32_t n)
{
    // TX-only channel: nothing here latches a received byte.
    return kickos::driver::front::read_count(0u, n != 0u);
}

int32_t write(struct kos_uart* u, unsigned char const* src, uint32_t n)
{
    uintptr_t const ctr = u->regs + ru::off::TBCTR;
    uint32_t i = fill(u->regs, src, n);
    if (i < n)
    {
        // The event is the level crossing TX_LOW, not the level being under it (RM 18.2.8.2,
        // p.18-42): one that came before this store raised nothing, so the level is read again.
        r32(ctr) = r32(ctr) | ru::TBCTR_STBIEN;
        while (i < n and level(u->regs) < TX_LOW)
        {
            i += fill(u->regs, src + i, n - i);
        }
    }
    if (i == n)
    {
        r32(ctr) = r32(ctr) & ~ru::TBCTR_STBIEN;
    }
    return static_cast<int32_t>(i);
}

bool drained(struct kos_uart* u)
{
    // THE STRONG CONTRACT ON THIS PART: drained means the last stop bit has left the pin.
    // PSR.BUSY is set from the start-of-frame bit to the end of the last stop bit (RM
    // 18.3.3.16, p.18-65; field p.18-71), and PCR.TSTEN routes transmit status into it.
    //
    // EACH STAGE IS READ, IN THE ORDER A WORD GOES THROUGH THEM: BUSY's window starts at the start
    // bit, so a word already in TBUF that has not begun shifting reads BUSY=0 while TCSR.TDV=1.
    uint32_t const fifo = r32(u->regs + ru::off::TRBSR);
    if ((fifo & ru::TRBSR_TEMPTY) == 0u or (fifo & ru::TRBSR_TBUS) != 0u)
    {
        return false;
    }
    uint32_t const tcsr = r32(u->regs + ru::off::TCSR);
    uint32_t const psr = r32(u->regs + ru::off::PSR);
    return (tcsr & ru::TCSR_TDV) == 0u and (psr & ru::PSR_BUSY) == 0u;
}

int32_t close(struct kos_uart* u)
{
    // TRUNCATES a frame still shifting (RM 18.3.3.8/18.3.3.9, p.18-63), which is why the
    // class contract puts flush before close.
    if (kos_periph_reg_write(u->window, ru::off::CCR, 0u) != 0)
    {
        return -KOS_EPERM;
    }
    if (r32(u->regs + ru::off::CCR) != 0u)
    {
        return -KOS_EPERM;
    }
    return 0;
}

}
