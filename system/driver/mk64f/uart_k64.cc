// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// K64F UART backend of <kickos/driver/uart.h>. Register facts: K64 Sub-Family Reference
// Manual (K64P144M120SF5RM, Rev. 5).
//
// BYTE-mapped: a 32-bit access at offset 4 spans S1/S2/C3/D and reading D pops the RX FIFO,
// so every access here is an 8-bit load/store.
//
// TDRE (S1 bit 7) resets SET and re-asserts while the TWFIFO.TXWATER condition holds
// (RM 52.3.5), so arming TIE on an idle channel raises immediately.
//
// OR/NF/FE/PF raise IRQ 32 while TDRE/TC/RDRF raise IRQ 31 (RM 3.2.2.3 Table 3-5). FE
// inhibits reception and OR blocks RDRF until cleared (RM 52.3.5), so kos_uart_read clears
// them out of S1. OR can be left set with RDRF clear (it lands between the S1 read and the D
// read that clears RDRF), which raises nothing on IRQ 31: open arms C3.ORIE, so a consumer
// must wait on IRQ 32 as well.

#include <kickos/driver/uart.h>
#include <kickos/driver/window.h>

#include <kickos/io/mmio.h>    // r8
#include <kickos/poll_bound.h> // KICKOS_POLL_SPIN_MAX
#include <kickos/sys.h>        // kos_periph_enable/disable, kos_periph_clock_hz
#include <kickos/sys/errno.h>  // KOS_EBADF, KOS_EPERM, KOS_ENOTSUP, KOS_EBUSY

#include <regs/uart.h>
#include <uart_class.h> // uart0_tx_ready

#include <stdint.h>

namespace
{
    namespace ru = kickos::mk64f::reg::uart;

    constexpr uint64_t DIV32_MIN = 32u;
    constexpr uint64_t DIV32_MAX = 8191u * 32u + 31u;

    bool tx_idle(uintptr_t regs)
    {
        uint8_t const s1 = r8(regs + ru::S1_OFFSET);
        return (s1 & (ru::S1_TDRE | ru::S1_TC)) == (ru::S1_TDRE | ru::S1_TC);
    }

    void tie_set(uintptr_t regs, bool on)
    {
        uint8_t const c2 = r8(regs + ru::C2_OFFSET);
        if (on)
        {
            r8(regs + ru::C2_OFFSET) = static_cast<uint8_t>(c2 | ru::C2_TIE);
            return;
        }
        r8(regs + ru::C2_OFFSET) = static_cast<uint8_t>(c2 & ~ru::C2_TIE);
    }

    // C1.M=0 is an 8-bit frame TOTAL: an enabled parity bit REPLACES the eighth data bit
    // (RM 52.4.4.1 Table 52-11, RM 52.3.8 note), so 8 data bits plus parity is the 9-bit
    // frame C1.M=1. The encodable set is 8N, 7E/7O and 8E/8O.
    bool encode_frame(struct kos_uart_config const* cfg, uint8_t* out_c1, uint8_t* out_sbns)
    {
        if (cfg->stop_bits != 1u and cfg->stop_bits != 2u)
        {
            return false;
        }
        if (cfg->parity != KOS_UART_PARITY_NONE and cfg->parity != KOS_UART_PARITY_EVEN
            and cfg->parity != KOS_UART_PARITY_ODD)
        {
            return false;
        }
        bool const has_parity = (cfg->parity != KOS_UART_PARITY_NONE);
        uint8_t c1 = 0u;
        bool expressible = false;
        if (cfg->data_bits == 8u and not has_parity)
        {
            expressible = true;
        }
        if (cfg->data_bits == 7u and has_parity)
        {
            expressible = true;
        }
        if (cfg->data_bits == 8u and has_parity)
        {
            expressible = true;
            c1 = static_cast<uint8_t>(c1 | ru::C1_M);
        }
        if (not expressible)
        {
            return false;
        }
        if (has_parity)
        {
            c1 = static_cast<uint8_t>(c1 | ru::C1_PE);
        }
        if (cfg->parity == KOS_UART_PARITY_ODD)
        {
            c1 = static_cast<uint8_t>(c1 | ru::C1_PT);
        }
        *out_c1 = c1;
        *out_sbns = 0u;
        if (cfg->stop_bits == 2u)
        {
            *out_sbns = ru::BDH_SBNS;
        }
        return true;
    }

    // baud = clk / (16 x (SBR + BRFA/32)) (RM 52.4.3), rearranged to clk*2 / (SBR*32 + BRFA)
    // to stay in 32-bit arithmetic. UART0/1 are CORE-clocked while UART2..5 are bus-clocked
    // (RM 5.7.10), so the rate must come from the per-block clock oracle.
    int32_t achieved_baud(struct kos_uart const* u)
    {
        uint32_t const clk = kos_periph_clock_hz(u->window);
        if (clk == 0u)
        {
            return -KOS_ENOTSUP;
        }
        uint32_t const sbr = (static_cast<uint32_t>(r8(u->regs + ru::BDH_OFFSET) & ru::BDH_SBR_MASK)
                              << 8)
                             | r8(u->regs + ru::BDL_OFFSET);
        uint32_t const brfa = r8(u->regs + ru::C4_OFFSET) & ru::C4_BRFA_MASK;
        uint32_t const div32 = sbr * 32u + brfa;
        if (div32 == 0u)
        {
            return -KOS_ENOTSUP; // SBR 0 disables the generator (RM 52.3.1)
        }
        uint32_t const rate = (clk * 2u) / div32;
        if (rate == 0u)
        {
            return -KOS_ENOTSUP; // the class contract admits no rate of 0
        }
        return static_cast<int32_t>(rate);
    }
}

extern "C"
{

int32_t kos_uart_open_window(struct kos_uart* u, uint32_t window, char const*,
                             struct kos_uart_config const* cfg)
{
    u->regs = 0u;
    int32_t const bad_cfg = kos_uart_cfg_check(cfg);
    if (bad_cfg != 0)
    {
        return bad_cfg;
    }
    uintptr_t const regs = kos_device_window_regs(window);
    if (regs == 0u)
    {
        return -KOS_EBADF;
    }
    uint8_t c1 = 0u;
    uint8_t sbns = 0u;
    if (not encode_frame(cfg, &c1, &sbns))
    {
        return -KOS_ENOTSUP;
    }
    // Settled before the enable: every refusal after it must shut the slot again.
    uint32_t sbr = 0u;
    uint32_t brfa = 0u;
    if (cfg->baud != 0u)
    {
        uint32_t const clk = kos_periph_clock_hz(window);
        if (clk == 0u)
        {
            return -KOS_ENOTSUP;
        }
        // The nearest divisor in 32nds, SBR * 32 + BRFA: SBR is 13 bits, and 0 disables the
        // generator (RM 52.3.1).
        uint64_t const div32 = (static_cast<uint64_t>(clk) * 2u + cfg->baud / 2u) / cfg->baud;
        if (div32 < DIV32_MIN or div32 > DIV32_MAX)
        {
            return -KOS_ENOTSUP;
        }
        sbr = static_cast<uint32_t>(div32 >> 5);
        brfa = static_cast<uint32_t>(div32 & ru::C4_BRFA_MASK);
    }

    // Every register access below is supervisor-only and faults until this returns: the AIPS
    // slot resets with Supervisor-Protect set (RM 3.3.8.4, PACRN reset 0x4444_4444; RM 20.2.3
    // for the SP field).
    int32_t const enabled = kos_periph_enable(window);
    if (enabled != 0)
    {
        return enabled;
    }

    struct kos_uart found = {regs, static_cast<uint16_t>(window), cfg->stats};

    // PFIFO is writable only while TE and RE are clear (RM 52.3.16), and a byte still in the
    // shifter would be truncated on the wire.
    bool drained = false;
    for (uint32_t i = 0; i < KICKOS_POLL_SPIN_MAX; i++)
    {
        if (tx_idle(regs))
        {
            drained = true;
            break;
        }
    }
    if (not drained)
    {
        // Nothing was written yet, so the channel is as found. The refusal stands whatever
        // the disable says.
        (void)kos_periph_disable(window);
        return -KOS_EBUSY;
    }
    r8(regs + ru::C2_OFFSET) = 0u;

    // A restarted driver inherits what the previous instance left; each of these breaks the
    // wire silently rather than failing.
    r8(regs + ru::PFIFO_OFFSET) = 0u; // FIFOs off, buffers depth 1 (RM 52.3.16)
    // RM 52.3.16 requires a flush immediately after any PFIFO change; it also re-aligns a
    // receive buffer left misaligned by a previous instance (RM 52.3.5 note).
    r8(regs + ru::CFIFO_OFFSET) =
        static_cast<uint8_t>(ru::CFIFO_TXFLUSH | ru::CFIFO_RXFLUSH);
    r8(regs + ru::MODEM_OFFSET) = 0u; // TXCTSE: an absent CTS stalls every byte
    // TXINV clear: an inverted TX corrupts every frame.
    r8(regs + ru::C3_OFFSET) = ru::C3_ORIE;
    r8(regs + ru::S2_OFFSET) = 0u;    // LBKDE: prevents RDRF from ever setting
    r8(regs + ru::C5_OFFSET) = 0u;    // TDMAS/RDMAS: a DMA request in place of ours
    r8(regs + ru::IR_OFFSET) = 0u;    // IREN: infrared modulation on the TX pin
    r8(regs + ru::C7816_OFFSET) = 0u; // ISO-7816 framing

    if (cfg->baud == 0u)
    {
        // A BDH write is buffered and takes effect only when BDL is written (RM 52.3.1), so
        // the pair must be rewritten together even though only SBNS changes.
        uint8_t const bdh = r8(regs + ru::BDH_OFFSET);
        uint8_t const bdl = r8(regs + ru::BDL_OFFSET);
        r8(regs + ru::BDH_OFFSET) = static_cast<uint8_t>((bdh & ru::BDH_SBR_MASK) | sbns);
        r8(regs + ru::BDL_OFFSET) = bdl;
    }
    else
    {
        r8(regs + ru::BDH_OFFSET) =
            static_cast<uint8_t>(((sbr >> 8) & ru::BDH_SBR_MASK) | sbns);
        r8(regs + ru::BDL_OFFSET) = static_cast<uint8_t>(sbr & 0xFFu);
        r8(regs + ru::C4_OFFSET) = static_cast<uint8_t>(brfa & ru::C4_BRFA_MASK);
    }

    r8(regs + ru::C1_OFFSET) = c1;
    r8(regs + ru::C2_OFFSET) = static_cast<uint8_t>(ru::C2_TE | ru::C2_RE | ru::C2_RIE);

    // The divisor registers truncate, so the achieved rate is read back, not the request.
    int32_t const rate = achieved_baud(&found);
    if (rate < 0)
    {
        (void)kos_uart_close(&found); // a refused open must not leave the channel enabled
        return rate;
    }
    *u = found;
    kos_uart_stats_measure(u->stats, KOS_UART_STAT_RX_BYTES | KOS_UART_STAT_RX_DROPPED
                                         | KOS_UART_STAT_RX_FRAMING | KOS_UART_STAT_RX_PARITY
                                         | KOS_UART_STAT_RX_NOISE);
    return rate;
}

uint32_t kos_uart_read(struct kos_uart* u, unsigned char* dst, uint32_t n)
{
    uint32_t got = 0;
    for (uint32_t i = 0; i < n; i++)
    {
        // S1 is the FIRST HALF of every clear sequence on this part (RM 52.3.5, "read the
        // status register followed by a read or write to D"), so it is re-read per iteration.
        uint8_t const s1 = r8(u->regs + ru::S1_OFFSET);
        if ((s1 & (ru::S1_RDRF | ru::S1_RX_ERRORS)) == 0u)
        {
            break;
        }
        if ((s1 & ru::S1_OR) != 0u)
        {
            kos_counter_increment(&u->stats->rx_dropped, 1u);
        }
        if ((s1 & ru::S1_FE) != 0u)
        {
            kos_counter_increment(&u->stats->rx_framing, 1u);
        }
        if ((s1 & ru::S1_PF) != 0u)
        {
            kos_counter_increment(&u->stats->rx_parity, 1u);
        }
        if ((s1 & ru::S1_NF) != 0u)
        {
            kos_counter_increment(&u->stats->rx_noise, 1u);
        }
        // Into a named copy even when the byte is dropped: discarding a volatile lvalue does
        // not perform the access, and the ACCESS is the second half of the clear sequence.
        unsigned char const b = r8(u->regs + ru::D_OFFSET);
        if ((s1 & ru::S1_RDRF) == 0u)
        {
            // OR with the buffer empty: the read above "causes the FIFO pointers to become
            // misaligned. A receive FIFO flush reinitializes the pointers" (RM 52.3.5 note).
            // Without the flush the first overrun corrupts reception permanently.
            r8(u->regs + ru::CFIFO_OFFSET) = ru::CFIFO_RXFLUSH;
            continue;
        }
        if ((s1 & ru::S1_BYTE_ERRORS) != 0u)
        {
            continue;
        }
        dst[got] = b;
        got++;
        kos_counter_increment(&u->stats->rx_bytes, 1u);
    }
    return got;
}

uint32_t kos_uart_write(struct kos_uart* u, unsigned char const* src, uint32_t n)
{
    uint32_t i = 0;
    while (i < n)
    {
        if (not kickos::mk64f::driver::uart0_tx_ready(u->regs))
        {
            break;
        }
        r8(u->regs + ru::D_OFFSET) = src[i];
        i++;
    }
    // TIE is armed only when the device refused a byte: arming it on an idle channel storms,
    // TDRE resetting SET.
    tie_set(u->regs, i < n);
    return i;
}

int32_t kos_uart_flush(struct kos_uart* u)
{
    for (uint32_t i = 0; i < KICKOS_POLL_SPIN_MAX; i++)
    {
        if (kos_uart_drained(u) == 0)
        {
            return 0;
        }
    }
    return -KOS_EBUSY;
}

int32_t kos_uart_drained(struct kos_uart* u)
{
    // THE STRONG CONTRACT ON THIS PART: drained means the last stop bit has left the pin.
    // TDRE alone is only the data register handing off to the shifter; TC is set when the
    // transmitter is idle with nothing pending (RM 52.3.5).
    if (tx_idle(u->regs))
    {
        return 0;
    }
    return -KOS_EBUSY;
}

int32_t kos_uart_close(struct kos_uart* u)
{
    if (u->regs == 0u)
    {
        return 0; // never opened, or already closed
    }
    // TRUNCATES a frame still shifting. C2 is writable at any time (RM 52.3.4).
    r8(u->regs + ru::C2_OFFSET) = 0u;
    r8(u->regs + ru::C3_OFFSET) = 0u;
    // Last: the stores above need the slot open.
    int32_t const rc = kos_periph_disable(u->window);
    if (rc != 0)
    {
        return rc;
    }
    u->regs = 0u;
    return 0;
}

}
