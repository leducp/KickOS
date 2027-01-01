// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The XMC4800 USIC SSC engine of the SPI class (../front/spi_engine.h): the whole channel
// bring-up plus the IRQ-paced transaction engine, for a thread that ALREADY HOLDS a channel's
// register window and is notified of a service-request line of its module.
//
// THE DATA PATH IS INTERNAL LOOP-BACK (DX0 = own transmitter, input "G", RM 18.2.3.5), so
// rx == tx on-chip and SELO0 is armed but never routed to a pin. A board that wires this
// channel to a real device needs that pin-mux and a DX0 selection change.
//
// A CHIP SELECT is one of the channel's own lines, SELO0 to SELO7, which the board row names. It falls with
// the first word of a frame. With PCR.FEM set the frame stays open while the transmit buffer is empty, however
// long, until software clears PSR.MSLS (RM 18.4.3.6, p.18-95), which is how a transaction holds it.
//
// THE BOUND of a controller that stopped: a word that does not come in word_bound.
//
// FDR, BRG and CCR are Write = PV at the bus and an unprivileged store to them is silently
// discarded with NO fault (measured: user/apps/xmc4800-relax/pvprobe), so those three go
// through kos_periph_reg_write and are READ BACK; a discarded store is invisible otherwise.
//
// Register addresses / bit fields are clean-room from the XMC4700/XMC4800 Reference Manual
// (V1.3, 2016-07); no XMCLib/DAVE/CMSIS vendor source. "RM p.NN" are the manual's printed
// pages, "RM n.n.n" its printed section numbers.

#include "../front/spi_engine.h"

#include <kickos/driver/board_lookup.h>
#include <kickos/driver/held_line.h>
#include <kickos/driver/spi.h>
#include <kickos/driver/window.h> // kos_device_block_regs

#include <kickos/io/mmio.h> // r32
#include <kickos/sys.h>     // kos_periph_enable, kos_periph_reg_write, kos_periph_clock_hz, kos_event_wait
#include <kickos/sys/errno.h>

#include <board_devices.h>
#include <regs/usic.h>

#include <stdint.h>

namespace
{
    namespace board = KICKOS_CHIP_NAMESPACE::board;
    namespace ru = kickos::xmc::reg::usic;

    // PCR.SELO (RM p.18-169) has a bit for each of the channel's lines.
    constexpr uint32_t SELECT_LINES = 8u;

    // The fixed 72 MHz baud profile this channel is brought up on. A device cannot retune it:
    // BRG also pins the clock polarity and phase, so refolding it per device would change
    // every other device's frame mid-transaction.
    constexpr uint32_t FDR_WORD = ru::FDR_DM_FRACTIONAL | ru::FDR_STEP_367;
    constexpr uint32_t BRG_WORD = ru::BRG_PDIV_13 | ru::BRG_DCTQ_15 | ru::BRG_PCTQ_0;
    constexpr uint32_t CCR_WORD = ru::CCR_MODE_SSC | ru::CCR_RIEN | ru::CCR_AIEN;

    // Up to the end of the last register the engine reaches.
    constexpr uint32_t REGS_EXTENT = ru::off::TBUF0 + 4u;

    // SCTR field positions for the word size (FLE/WLE are N+1).
    constexpr unsigned SCTR_FLE_SHIFT = 16u;
    constexpr unsigned SCTR_WLE_SHIFT = 24u;

    // TCSR frame-control base (start-on-TDV + single-shot); SOF/EOF added per word.
    constexpr uint32_t TCSR_BASE = ru::TCSR_TDEN_TDV | ru::TCSR_TDSSM;

    // TCSR between two transfers: no word starts (TDEN, RM p.18-190). TDEN still set there is a word nobody waited for.
    constexpr uint32_t TCSR_REST = ru::TCSR_TDSSM;

    // FEM holds the CS across a multi-word frame (RM 18.4.5.1).
    constexpr uint32_t PCR_CS = ru::PCR_MSLSEN | ru::PCR_SELCTR_DIRECT | ru::PCR_SELINV_LOW | ru::PCR_FEM;

    // Clear both RX-complete flags (a single-word frame lands in AIF, RM 18.4.2.7).
    constexpr uint32_t PSCR_CLEAR_RX = ru::PSCR_CRIF | ru::PSCR_CAIF;

    // The one frame size this engine clocks. The class buffer is one byte per frame, so a
    // wider word would leave the top bits of every frame unsourced.
    constexpr uint8_t FRAME_WORD_BITS = 8u;

    // FDR/BRG read back exactly what was written apart from FDR.RESULT[25:16], which the
    // fractional divider drives; BRG carries no read-only field in the bits this profile
    // sets.
    constexpr uint32_t FDR_RESULT_MASK = 0x03FF0000u;

    // kos_spi_device.prog slots.
    constexpr unsigned PROG_SCTR = 0u;
    constexpr unsigned PROG_PCR = 1u;

    // One word's longest duration in shift clocks: its bits, plus the four slave-select delays
    // (leading, trailing, inter-word, next-frame) at their longest, each at most 4 x 32 periods
    // of an fCTQIN no slower than fSCLK (RM eq.18.9, PCR.CTQSEL1 and BRG.CTQSEL).
    constexpr uint64_t WORD_CLOCKS_MAX = FRAME_WORD_BITS + 4u * 4u * 32u;

    // Covers the timer's granularity and the line's latency on top of the word itself.
    constexpr uint64_t WORD_SLACK_US = 10000u;

    // How long a word at `hz` may take to raise its receive event before the line counts as
    // stalled. `hz` is the device's achieved rate, rounded down, so the bound never undershoots.
    kos_duration_t word_bound(uint32_t hz)
    {
        uint64_t const frame_us = (WORD_CLOCKS_MAX * 1000000u + hz - 1u) / hz;
        return kos_us(static_cast<int64_t>(frame_us + WORD_SLACK_US));
    }

    // Stops the shift clock and every receive source, drops a word not yet shifted, releases
    // whatever was received and puts the chip select idle. 0, or -KOS_EPERM where the seam
    // refused CCR.
    int32_t stop_channel(struct kos_spi_bus const* b)
    {
        uintptr_t const win = b->regs;
        // CCR = 0 in ONE word: MODE[3:0] = 0 leaves the SSC protocol, and the same store clears
        // RIEN/AIEN. Absolute rather than read-modify-write because the seam stores whole words.
        if (kos_periph_reg_write(b->window, ru::off::CCR, 0u) != 0)
        {
            return -KOS_EPERM;
        }
        if (r32(win + ru::off::CCR) != 0u)
        {
            return -KOS_EPERM;
        }
        r32(win + ru::off::FMR) = ru::FMR_MTDV_CLEAR;
        // The receive side is two words deep and an RBUF read releases the older: a word left
        // there would shift every later transfer's data by one.
        for (unsigned i = 0; i < 2u; i++)
        {
            uint32_t const released = r32(win + ru::off::RBUF);
            __asm volatile("" : : "r"(released) : "memory");
        }
        r32(win + ru::off::PSCR) = ru::PSCR_MSLS | PSCR_CLEAR_RX;
        r32(win + ru::off::TCSR) = TCSR_REST;
        return 0;
    }

    // Waits for the word in the shifter: 0 once it is received, -KOS_EIO past `stall`, -KOS_ETIMEDOUT past `until`
    // where that comes first, or what the wait refused. A bit may be up with no word: an event that raced an
    // expiry, or another source of it.
    int32_t wait_word(struct kos_spi_bus const* b, kos_monotonic_t stall, kos_monotonic_t until)
    {
        kos_monotonic_t wake = until;
        if (stall.ns < until.ns)
        {
            wake = stall;
        }
        while (true)
        {
            int const waited = kos_event_wait(b->event, wake, nullptr);
            if (waited == -KOS_ECANCELED)
            {
                return waited; // though the word may be there: the next system call ends the thread
            }
            if ((r32(b->regs + ru::off::PSR) & (ru::PSR_RIF | ru::PSR_AIF)) != 0u)
            {
                return 0;
            }
            if (waited != 0 and waited != -KOS_ETIMEDOUT)
            {
                return waited;
            }
            if (wake.ns <= kos_monotonic_now().ns)
            {
                if (stall.ns < until.ns)
                {
                    return -KOS_EIO;
                }
                return -KOS_ETIMEDOUT;
            }
        }
    }

    // A dropped store leaves the register at its previous value with NO fault, so the
    // read-back is the only evidence either way.
    bool priv_write_verify(struct kos_spi_bus const* b, uintptr_t offset, uint32_t value,
                           uint32_t care)
    {
        if (kos_periph_reg_write(b->window, offset, value) != 0)
        {
            return false;
        }
        return (r32(b->regs + offset) & care) == (value & care);
    }

    // The SSC shift clock the baud generator is CURRENTLY producing, read back out of FDR +
    // BRG, or a negative kos_errno. Both are readable unprivileged (RM Table 18-20, Read =
    // "U, PV"); only their write side is privileged.
    //
    // RM eq.18.8 off the fractional divider of RM eq.18.2: fSCLK = fPERIPH * STEP/1024 /
    // (2 * (PDIV+1)). PCTQ and DCTQ are NOT in it: RM 18.4.3.1 states the SSC baud generator
    // has no time-quanta counter, and those two feed the slave-select delays of eq.18.9
    // instead. The ASC path next door DOES divide by them, eq.18.6 being a time-quanta
    // formula, and the two divider readings must not be unified.
    // The form holds ONLY for DM = fractional with the three divider-chain selects at 0
    // (PPPEN among them, which is the other factor of two), so both are checked.
    int32_t achieved_hz(struct kos_spi_bus const* b)
    {
        uintptr_t const win = b->regs;
        uint32_t const fperiph = kos_periph_clock_hz(b->window);
        if (fperiph == 0u)
        {
            return -KOS_ENOTSUP; // no branch-clock oracle for this block: the rate is unknowable
        }
        uint32_t const fdr = r32(win + ru::off::FDR);
        if ((fdr & ru::FDR_DM_MASK) != ru::FDR_DM_FRACTIONAL)
        {
            return -KOS_ENOTSUP;
        }
        uint32_t const brg = r32(win + ru::off::BRG);
        if ((brg & ru::BRG_CHAIN_EQ186_MASK) != 0u)
        {
            return -KOS_ENOTSUP;
        }
        uint64_t const step = fdr & ru::FDR_STEP_MASK;
        uint64_t const pdiv = ((brg & ru::BRG_PDIV_MASK) >> ru::BRG_PDIV_SHIFT) + 1u;
        uint64_t const rate = (static_cast<uint64_t>(fperiph) * step) / (1024u * 2u * pdiv);
        if (rate == 0u)
        {
            return -KOS_ENOTSUP; // STEP=0 stops the divider: no rate to report
        }
        return static_cast<int32_t>(rate);
    }
}

namespace kickos::spi::engine
{

int32_t bus_open_window(struct kos_spi_bus* b, uint32_t window, char const* device,
                        struct kos_spi_bus_config const* cfg)
{
    if (cfg->event.bits == 0u)
    {
        return -KOS_EACCES; // the engine waits for the receive event of each word
    }
    uintptr_t const win = kos_device_block_regs(window, REGS_EXTENT);
    if (win == 0u)
    {
        return -KOS_EBADF;
    }
    // The module is held in reset after a start-up (RM 18.10).
    int32_t const enabled = kos_periph_enable(window);
    if (enabled != 0)
    {
        return enabled;
    }
    struct kos_spi_bus found = {};
    found.regs = win;
    found.window = static_cast<uint16_t>(window);
    found.event = cfg->event;
    if (device != nullptr)
    {
        found.board = kickos::driver::board_device_over(board::devices, board::device_count, device);
        if (found.board == nullptr)
        {
            return -KOS_ENOENT;
        }
    }

    // The RM fixes the ORDER: KSCFG first (with MODEN=0 the channel is inaccessible except
    // through KSCFG), then every configuration register while CCR.MODE=0, then CCR last.
    r32(win + ru::off::KSCFG) = ru::KSCFG_MODEN | ru::KSCFG_BPMODEN;
    // RM p.18-165: KSCFG must be read back before any other USIC register is touched, to
    // flush the control-block pipeline. The asm keeps that read from being elided.
    uint32_t const kscfg_sync = r32(win + ru::off::KSCFG);
    __asm volatile("" : : "r"(kscfg_sync) : "memory");

    // A driver that died inside a transfer left its protocol running and its last word in RBUF.
    int32_t const stopped = stop_channel(&found);
    if (stopped != 0)
    {
        return stopped;
    }

    if (not priv_write_verify(&found, ru::off::FDR, FDR_WORD, ~FDR_RESULT_MASK))
    {
        return -KOS_EPERM;
    }
    if (not priv_write_verify(&found, ru::off::BRG, BRG_WORD, 0xFFFFFFFFu))
    {
        return -KOS_EPERM;
    }

    // Seed only: kos_spi_transfer rewrites SCTR/PCR from the named device's profile, and a
    // transfer needs a device handle, so nothing ever clocks on these values.
    r32(win + ru::off::SCTR) = ru::SCTR_TRM_ACTIVE | (7u << SCTR_WLE_SHIFT) | ru::SCTR_SDIR_MSB
                             | (7u << SCTR_FLE_SHIFT);
    r32(win + ru::off::PCR) = ru::PCR_MSLSEN;

    // Internal loop-back: DX0 receives the channel's own transmitter (input "G"). Input-stage
    // config must be done while CCR.MODE=0 (RM p.18-57).
    r32(win + ru::off::DX0CR) = ru::DX0CR_INSW | ru::DX0CR_DSEL_G;

    // Receive / alternative-receive interrupts to the first of the module's service requests the task holds.
    uint32_t const line = kickos::driver::held_line(device);
    r32(win + ru::off::INPR) = (line << ru::INPR_RINP_SHIFT) | (line << ru::INPR_AINP_SHIFT);

    if (not priv_write_verify(&found, ru::off::CCR, CCR_WORD, 0xFFFFFFFFu))
    {
        return -KOS_EPERM;
    }
    *b = found;
    return 0;
}

int32_t device_open(struct kos_spi_device* d, struct kos_spi_bus* b, struct kos_spi_device_config const* cfg)
{
    if (cfg->rsv != 0u)
    {
        return -KOS_EINVAL;
    }
    if ((cfg->mode & ~static_cast<uint8_t>(KOS_BUS_MODE_CPOL | KOS_BUS_MODE_CPHA
                                          | KOS_BUS_MODE_LSB_FIRST)) != 0u)
    {
        return -KOS_EINVAL;
    }

    // REFUSED FOR THIS CHANNEL'S PROFILE, NOT FOR THE SEAM: FDR/BRG are reachable through
    // kos_periph_reg_write, but BRG also carries SCLKCFG (the clock polarity and phase) and
    // one live divider serves every device on the channel, so a per-device retune would
    // silently reframe the others.
    if (cfg->hz != 0u)
    {
        return -KOS_ENOTSUP;
    }
    if ((cfg->mode & (KOS_BUS_MODE_CPOL | KOS_BUS_MODE_CPHA)) != 0u)
    {
        return -KOS_ENOTSUP; // BRG.SCLKCFG is pinned to SPI mode 0 by kos_spi_bus_open
    }

    uint8_t bits = cfg->word_bits;
    if (bits == 0u)
    {
        bits = FRAME_WORD_BITS;
    }
    if (bits != FRAME_WORD_BITS)
    {
        return -KOS_ENOTSUP;
    }

    uint32_t pcr = ru::PCR_MSLSEN;
    if (cfg->cs != KOS_SPI_CS_NONE)
    {
        auto const row = static_cast<board::device const*>(b->board);
        if (row == nullptr or cfg->cs >= row->chip_select_count)
        {
            return -KOS_ENOTSUP; // a line the board file does not name on this channel
        }
        uint32_t const line = row->chip_selects[cfg->cs].select;
        if (row->chip_selects[cfg->cs].pin != board::PIN_NONE or line >= SELECT_LINES)
        {
            return -KOS_ENOTSUP; // no GPIO belongs to this channel's grant
        }
        pcr = PCR_CS | (ru::PCR_SELO0 << line);
    }

    uint32_t sctr = ru::SCTR_TRM_ACTIVE
                  | ((static_cast<uint32_t>(bits - 1u) & 0xFu) << SCTR_WLE_SHIFT);
    if (cfg->cs != KOS_SPI_CS_NONE)
    {
        // FLE=63: the frame is NOT terminated by a bit count, the software TCSR.SOF/EOF
        // markers govern the frame end (RM 18.4.3.6), so MSLS brackets every word the
        // transfer feeds.
        sctr |= ru::SCTR_FLE_63;
    }
    else
    {
        sctr |= (static_cast<uint32_t>(bits - 1u) & 0x3Fu) << SCTR_FLE_SHIFT; // one word per frame
    }
    if ((cfg->mode & KOS_BUS_MODE_LSB_FIRST) == 0u)
    {
        sctr |= ru::SCTR_SDIR_MSB;
    }

    int32_t const rate = achieved_hz(b);
    if (rate < 0)
    {
        return rate;
    }

    d->bus = b;
    d->hz = static_cast<uint32_t>(rate);
    d->prog[PROG_SCTR] = sctr;
    d->prog[PROG_PCR] = pcr;
    d->cs = cfg->cs;
    d->mode = cfg->mode;
    d->word_bits = bits;
    d->rsv = 0u;
    return rate;
}

int32_t select(struct kos_spi_device* d)
{
    struct kos_spi_bus const* const b = d->bus;
    uintptr_t const win = b->regs;

    // A thread that ended in a transfer left a word in hand, or a frame open, which would send the next words to
    // its own chip select (PCR is shadowed, RM 18.4.2.1).
    if ((r32(win + ru::off::TCSR) & ru::TCSR_TDEN_TDV) != 0u or (r32(win + ru::off::PSR) & ru::PSR_MSLS) != 0u)
    {
        int32_t const stopped = stop_channel(b);
        if (stopped != 0)
        {
            return stopped;
        }
    }

    // A stalled transfer left the channel stopped.
    if (r32(win + ru::off::CCR) != CCR_WORD)
    {
        if (not priv_write_verify(b, ru::off::CCR, CCR_WORD, 0xFFFFFFFFu))
        {
            return -KOS_EPERM;
        }
    }

    r32(win + ru::off::SCTR) = d->prog[PROG_SCTR];
    r32(win + ru::off::PCR) = d->prog[PROG_PCR];
    return 0;
}

int32_t clock(struct kos_spi_device* d, unsigned char const* tx, unsigned char* rx, uint32_t len,
              kos_monotonic_t until, bool last)
{
    struct kos_spi_bus const* const b = d->bus;
    uintptr_t const win = b->regs;
    bool const framed = d->cs != KOS_SPI_CS_NONE;
    kos_duration_t const bound = word_bound(d->hz);

    for (uint32_t i = 0; i < len; i++)
    {
        // Frame markers must be set BEFORE the TBUF write; they are sampled when TDV goes
        // valid. MSLS set is the frame an earlier transfer of the transaction left open.
        uint32_t tcsr_val = TCSR_BASE;
        if (framed)
        {
            if (i == 0u and (r32(win + ru::off::PSR) & ru::PSR_MSLS) == 0u)
            {
                tcsr_val |= ru::TCSR_SOF;
            }
            if (last and i == (len - 1u))
            {
                tcsr_val |= ru::TCSR_EOF;
            }
        }
        kos_monotonic_t const now = kos_monotonic_now();
        int32_t failed = -KOS_ETIMEDOUT;
        if (now.ns < until.ns)
        {
            r32(win + ru::off::TCSR) = tcsr_val;
            r32(win + ru::off::TBUF0) = byte_out(tx, i); // TDV=1 -> clock one frame
            failed = wait_word(b, kos_after(now, bound), until);
        }
        if (failed == -KOS_ECANCELED)
        {
            return failed; // the next select stops the channel, which takes a system call
        }
        if (failed != 0)
        {
            int32_t const stopped = stop_channel(b);
            if (stopped != 0)
            {
                return stopped;
            }
            return failed;
        }
        byte_in(rx, i, r32(win + ru::off::RBUF)); // read releases RBUF

        // Left set, they would tell the next word's wait that its word is there.
        r32(win + ru::off::PSCR) = PSCR_CLEAR_RX;
    }

    r32(win + ru::off::TCSR) = TCSR_REST;
    return 0;
}

void release(struct kos_spi_device* d)
{
    // With no chip select too: MSLS stays set through the trailing delay of the last word (RM 18.4.3.2), and the
    // next transfer would take that frame for one of its own.
    r32(d->bus->regs + ru::off::PSCR) = ru::PSCR_MSLS;
}

int32_t bus_close(struct kos_spi_bus* b)
{
    return stop_channel(b);
}

}
