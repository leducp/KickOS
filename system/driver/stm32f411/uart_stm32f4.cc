// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// STM32F411 USART backend of <kickos/driver/uart.h>. Register facts are clean-room from
// RM0383 Rev 4 sec.19; no vendor HAL/CMSIS source.
//
// The instance arrives as a window place, so this one body serves any USART on the part.
//
// Clock gating belongs to the kernel: RCC (RM0383 sec.6.3.11, 6.3.12) is an
// arch_reserved_blocks entry no domain can be granted, and arch_init has already clocked the
// console channel before open() runs. Neither APB carries a bus-side supervisor-protect
// register, so a granted window is live the moment it is granted.
//
// THE PIN MUX LIVES IN GPIO, OUTSIDE THIS WINDOW: the console channel's pins are the board
// file's, and this driver's task holds them only where its composition names them.
//
// ORE (SR bit 3) is the trap on this part: a bare DR read clears RXNE but NOT ORE, and with
// RXNEIE armed a stuck ORE holds the single USART vector asserted forever. Every error latch
// needs the SR-then-DR pair (RM0383 sec.19.6.1).

#include <kickos/driver/uart.h>
#include <kickos/driver/window.h>

#include <kickos/io/mmio.h>    // r32
#include <kickos/poll_bound.h> // KICKOS_POLL_SPIN_MAX
#include <kickos/sys.h>        // kos_periph_clock_hz
#include <kickos/sys/errno.h>  // KOS_EBADF, KOS_ENOTSUP, KOS_EBUSY

#include <regs/usart.h>

#include <stdint.h>

namespace
{
    namespace ru = kickos::stm32f411::reg::usart;

    bool tx_idle(uintptr_t regs)
    {
        return (r32(regs + ru::SR_OFFSET) & ru::SR_TC) != 0u;
    }

    void txeie_set(uintptr_t regs, bool on)
    {
        uint32_t const cr1 = r32(regs + ru::CR1_OFFSET);
        if (on)
        {
            r32(regs + ru::CR1_OFFSET) = cr1 | ru::CR1_TXEIE;
            return;
        }
        r32(regs + ru::CR1_OFFSET) = cr1 & ~ru::CR1_TXEIE;
    }

    // M=0 is an 8-bit frame TOTAL: an enabled parity bit REPLACES the eighth data bit
    // (RM0383 sec.19.3.7 Table 85), so 8 data bits plus parity is the 9-bit frame (M=1). The
    // encodable set is 8N, 7E/7O and 8E/8O.
    bool encode_frame(struct kos_uart_config const* cfg, uint32_t* out_cr1, uint32_t* out_cr2)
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
        uint32_t cr1 = 0u;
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
            cr1 = cr1 | ru::CR1_M;
        }
        if (not expressible)
        {
            return false;
        }
        if (has_parity)
        {
            cr1 = cr1 | ru::CR1_PCE;
        }
        if (cfg->parity == KOS_UART_PARITY_ODD)
        {
            cr1 = cr1 | ru::CR1_PS;
        }
        *out_cr1 = cr1;
        *out_cr2 = ru::CR2_STOP_1;
        if (cfg->stop_bits == 2u)
        {
            *out_cr2 = ru::CR2_STOP_2;
        }
        return true;
    }

    // The clocks one bit takes, from BRR and CR1.OVER8 as they stand (RM0383 sec.19.3.4
    // Equation 1); 0 where they name no rate.
    uint32_t bit_clocks(uintptr_t regs)
    {
        uint32_t const brr = r32(regs + ru::BRR_OFFSET) & ru::BRR_MASK;
        if ((r32(regs + ru::CR1_OFFSET) & ru::CR1_OVER8) != 0u)
        {
            uint32_t const clocks = ru::over8_clocks(brr);
            if (clocks < ru::OVER8_CLOCKS_MIN)
            {
                return 0u;
            }
            return clocks;
        }
        if (brr < ru::BRR_MIN)
        {
            return 0u;
        }
        return brr;
    }

    // The divisor truncates, so this reports the rate the channel is really running at rather
    // than what was asked for.
    int32_t achieved_baud(struct kos_uart const* u)
    {
        uint32_t const clk = kos_periph_clock_hz(u->window);
        if (clk == 0u)
        {
            return -KOS_ENOTSUP;
        }
        uint32_t const clocks = bit_clocks(u->regs);
        if (clocks == 0u)
        {
            return -KOS_ENOTSUP; // USARTDIV below 1 is not a rate (RM0383 sec.19.3.4)
        }
        uint32_t const rate = clk / clocks;
        if (rate == 0u)
        {
            return -KOS_ENOTSUP; // the class contract admits no rate of 0
        }
        return static_cast<int32_t>(rate);
    }

    // PE latched for a byte DR does not hold yet: the flag is not to be cleared before RXNE
    // (RM0383 sec.19.6.1, PE), and no other latch is waiting on the clear.
    bool parity_early(uint32_t sr)
    {
        return (sr & (ru::SR_PE | ru::SR_RXNE | ru::SR_ORE)) == ru::SR_PE;
    }

    // Counts the receive errors `sr` shows and completes their clear sequence, the DR read.
    // True with `*byte` the byte DR held where that byte is good.
    bool rx_error_take(struct kos_uart* u, uint32_t sr, unsigned char* byte)
    {
        if ((sr & ru::SR_ORE) != 0u)
        {
            kos_counter_increment(&u->stats->rx_dropped, 1u);
        }
        if ((sr & ru::SR_FE) != 0u)
        {
            kos_counter_increment(&u->stats->rx_framing, 1u);
        }
        if ((sr & ru::SR_PE) != 0u)
        {
            kos_counter_increment(&u->stats->rx_parity, 1u);
        }
        if ((sr & ru::SR_NF) != 0u)
        {
            kos_counter_increment(&u->stats->rx_noise, 1u);
        }
        uint32_t const late = r32(u->regs + ru::DR_OFFSET);
        // AN OVERRUN LOSES THE ARRIVING BYTE, NOT THE PENDING ONE: "the RDR register content is
        // not lost" (RM0383 sec.19.3.3), so that read recovers a good byte.
        //
        // RXNE is what says whether there is a byte to recover: it reads 0 here when the last
        // valid byte was taken between the SR and the DR access, and the read is then a dummy
        // (RM0383 sec.19.3.3). PE and FE drop the byte; NF alone is noise on a byte that framed,
        // which is delivered.
        if ((sr & (ru::SR_PE | ru::SR_FE)) != 0u or (sr & ru::SR_RXNE) == 0u)
        {
            return false;
        }
        *byte = static_cast<unsigned char>(late & 0xFFu);
        kos_counter_increment(&u->stats->rx_bytes, 1u);
        return true;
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
    uint32_t frame_cr1 = 0u;
    uint32_t frame_cr2 = 0u;
    if (not encode_frame(cfg, &frame_cr1, &frame_cr2))
    {
        return -KOS_ENOTSUP;
    }

    // Settled before the first write: a rate refused leaves the channel as found.
    uint32_t brr = 0u;
    // A divisor adopted keeps the oversampling it was written for.
    uint32_t over8 = r32(regs + ru::CR1_OFFSET) & ru::CR1_OVER8;
    if (cfg->baud != 0u)
    {
        uint32_t const clk = kos_periph_clock_hz(window);
        if (clk == 0u)
        {
            return -KOS_ENOTSUP;
        }
        // The nearest count of clocks per bit. 16 samples per bit wherever the rate allows, for
        // the receiver's tolerance; 8 only above fPCLK / 16, up to fPCLK / 8 (RM0383 sec.19.3.3,
        // sec.19.3.4).
        uint64_t const nearest = (static_cast<uint64_t>(clk) + cfg->baud / 2u) / cfg->baud;
        if (nearest < ru::OVER8_CLOCKS_MIN or nearest > ru::BRR_MASK)
        {
            return -KOS_ENOTSUP;
        }
        brr = static_cast<uint32_t>(nearest);
        over8 = 0u;
        if (nearest < ru::BRR_MIN)
        {
            brr = ru::brr_over8(static_cast<uint32_t>(nearest));
            over8 = ru::CR1_OVER8;
        }
    }

    struct kos_uart found = {regs, static_cast<uint16_t>(window), cfg->stats};

    // A divisor or frame change with a byte still in the shifter corrupts it on the wire,
    // and TC is what says the shifter is idle (RM0383 sec.19.3.2).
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
        // Nothing in the channel has been written yet, so this leaves it as it was found.
        return -KOS_EBUSY;
    }
    r32(regs + ru::CR1_OFFSET) = 0u; // UE=0: channel off, every source disarmed

    // A restarted driver inherits whatever the previous instance left. Each of these breaks
    // the wire silently rather than failing, so they are written rather than assumed.
    r32(regs + ru::CR3_OFFSET) = 0u;  // CTSE/IREN/HDSEL/SCEN/NACK/DMA all off
    r32(regs + ru::GTPR_OFFSET) = 0u; // guard time + smartcard/IrDA prescaler
    r32(regs + ru::CR2_OFFSET) = frame_cr2;

    if (cfg->baud != 0u)
    {
        r32(regs + ru::BRR_OFFSET) = brr;
    }
    // baud == 0 keeps the divisor the kernel console left.

    // RXNEIE arms ORE as well as RXNE (RM0383 sec.19.6.4), which is what makes an overrun a
    // wake this driver can clear rather than a silently dead receiver.
    r32(regs + ru::CR1_OFFSET) =
        frame_cr1 | over8 | ru::CR1_UE | ru::CR1_TE | ru::CR1_RE | ru::CR1_RXNEIE;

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
        // SR is the FIRST HALF of every clear sequence on this part (RM0383 sec.19.6.1), so
        // it is re-read per iteration.
        uint32_t const sr = r32(u->regs + ru::SR_OFFSET);
        if ((sr & ru::SR_RX_ERRORS) != 0u)
        {
            if (parity_early(sr))
            {
                break;
            }
            unsigned char byte = 0;
            if (rx_error_take(u, sr, &byte))
            {
                dst[got] = byte;
                got++;
            }
            continue;
        }
        if ((sr & ru::SR_RXNE) == 0u)
        {
            break;
        }
        dst[got] = static_cast<unsigned char>(r32(u->regs + ru::DR_OFFSET) & 0xFFu);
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
        uint32_t const sr = r32(u->regs + ru::SR_OFFSET);
        if ((sr & ru::SR_PE) != 0u)
        {
            // THIS SR READ AND THE DR WRITE BELOW ARE A CLEAR SEQUENCE OF PE (RM0383
            // sec.19.6.1), and of PE alone: the byte it tags would then be read as good.
            if (parity_early(sr))
            {
                break;
            }
            unsigned char byte = 0;
            (void)rx_error_take(u, sr, &byte); // never delivered: PE is set
            continue;
        }
        if ((sr & ru::SR_TXE) == 0u)
        {
            break;
        }
        r32(u->regs + ru::DR_OFFSET) = src[i];
        i++;
    }
    // TXEIE is armed only when the device refused a byte: TXE resets SET on an idle
    // transmitter, so arming it with nothing left to send storms the vector.
    txeie_set(u->regs, i < n);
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
    // TXE alone is only DR handing off to the shift register; TC is set after the stop bit
    // with TXE already set (RM0383 sec.19.3.2).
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
        return 0;
    }
    // UE=0 takes TE, RE and every interrupt enable with it in one write.
    r32(u->regs + ru::CR1_OFFSET) = 0u;
    u->regs = 0u;
    return 0;
}

}
