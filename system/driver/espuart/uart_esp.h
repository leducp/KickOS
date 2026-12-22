// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The <kickos/driver/uart.h> bodies the ESP32 (Xtensa LX6) and the ESP32-C6 (RV32) UART
// backends share: everything below kos_uart_open_window. The two parts are on DIFFERENT ISAs and
// link no archive in common, so uart_esp.cc enters each DRIVER's own archive, named by that
// driver's CMakeLists, and reads the configured chip's own <regs/uart.h>.
//
// A chip joins the family by aliasing its register namespace into kickos::espuart (its
// regs/uart.h) and by spelling what this unit and uart_esp.cc name: reg::uart's OFF_FIFO,
// OFF_INT_ST, OFF_INT_ENA, OFF_INT_CLR, OFF_STATUS, TXFIFO_CNT_S / _MASK, RXFIFO_CNT_S / _MASK,
// TXFIFO_LIMIT, OFF_TX_FSM with ST_UTX_OUT_S / _MASK / _IDLE, the RXFIFO_FULL / TXFIFO_EMPTY /
// PARITY_ERR / FRM_ERR / RXFIFO_OVF interrupt bits, the CONF0 framing fields PARITY, PARITY_EN,
// BIT_NUM_S / _MASK and STOP_BIT_NUM_S / _MASK, and CLKDIV_INT_MASK with CLKDIV_FRAG_S / _MASK.
//
// WHAT IS NOT SHARED, and must not become so: kos_uart_open_window. Both parts program the
// divisor and the frame, and the encodings below are the same on both, but the C6 holds them
// in _SYNC registers a write reaches only across UART_REG_UPDATE, selects its clock in PCR,
// and keeps its transmitter state in another register; the LX6 writes them directly and
// selects its clock in CONF0.

#ifndef KICKOS_SYSTEM_DRIVER_ESPUART_UART_ESP_H
#define KICKOS_SYSTEM_DRIVER_ESPUART_UART_ESP_H

#include <kickos/driver/uart.h>

#include <regs/uart.h>

#include <stdint.h>

namespace kickos::espuart
{
    // TX-empty is armed on demand by kos_uart_write; an open arms the RX sources alone.
    constexpr uint32_t RX_INT_MASK = reg::uart::RXFIFO_FULL_INT | reg::uart::RXFIFO_OVF_INT
                                     | reg::uart::FRM_ERR_INT | reg::uart::PARITY_ERR_INT;

    constexpr uint32_t CONF0_FRAME_MASK =
        reg::uart::CONF0_PARITY | reg::uart::CONF0_PARITY_EN
        | (reg::uart::CONF0_BIT_NUM_MASK << reg::uart::CONF0_BIT_NUM_S)
        | (reg::uart::CONF0_STOP_BIT_NUM_MASK << reg::uart::CONF0_STOP_BIT_NUM_S);

    // The CONF0 framing fields of `cfg`, or false for a frame the controller has not (ESP32 TRM
    // v5.8 section 19.3.5 and Register 19.9; ESP32-C6 TRM v1.2 Register 27.9). Parity is an
    // EXTRA bit, so BIT_NUM counts data bits alone, and the parity unit is even or odd: there
    // is no stick parity. STOP_BIT_NUM is 1 for one bit and 3 for two; 0 is invalid.
    inline bool encode_frame(struct kos_uart_config const* cfg, uint32_t* out_conf0)
    {
        if (cfg->data_bits < 5u or cfg->data_bits > 8u)
        {
            return false;
        }
        if (cfg->stop_bits != 1u and cfg->stop_bits != 2u)
        {
            return false;
        }
        uint32_t conf0 = static_cast<uint32_t>(cfg->data_bits - 5u) << reg::uart::CONF0_BIT_NUM_S;
        if (cfg->stop_bits == 1u)
        {
            conf0 |= 1u << reg::uart::CONF0_STOP_BIT_NUM_S;
        }
        else
        {
            conf0 |= 3u << reg::uart::CONF0_STOP_BIT_NUM_S;
        }
        if (cfg->parity == KOS_UART_PARITY_EVEN)
        {
            conf0 |= reg::uart::CONF0_PARITY_EN;
        }
        else if (cfg->parity == KOS_UART_PARITY_ODD)
        {
            conf0 |= reg::uart::CONF0_PARITY_EN | reg::uart::CONF0_PARITY;
        }
        else if (cfg->parity != KOS_UART_PARITY_NONE)
        {
            return false;
        }
        *out_conf0 = conf0;
        return true;
    }

    // The divisor in 16ths, the integer field above a 4-bit fraction: baud = clk x 16 / clkdiv16
    // (ESP32-C6 TRM v1.2 section 27.4.3.1). ESP32 TRM v5.8 Register 19.6 has the same two fields
    // and states no weight for the fraction. The integer is not 0.
    constexpr uint32_t CLKDIV16_MIN = 1u << 4;
    constexpr uint32_t CLKDIV16_MAX =
        (reg::uart::CLKDIV_INT_MASK << 4) | reg::uart::CLKDIV_FRAG_MASK;

    // The divisor nearest `baud`, not 0, off `clk`; 0 where it rounds outside the field.
    constexpr uint32_t clkdiv16_nearest(uint32_t clk, uint32_t baud)
    {
        uint64_t const nearest = ((static_cast<uint64_t>(clk) << 4) + baud / 2u) / baud;
        if (nearest < CLKDIV16_MIN or nearest > CLKDIV16_MAX)
        {
            return 0u;
        }
        return static_cast<uint32_t>(nearest);
    }

    constexpr uint32_t clkdiv16_word(uint32_t clkdiv16)
    {
        return ((clkdiv16 >> 4) & reg::uart::CLKDIV_INT_MASK)
               | ((clkdiv16 & reg::uart::CLKDIV_FRAG_MASK) << reg::uart::CLKDIV_FRAG_S);
    }

    constexpr uint32_t clkdiv16_of(uint32_t word)
    {
        return ((word & reg::uart::CLKDIV_INT_MASK) << 4)
               | ((word >> reg::uart::CLKDIV_FRAG_S) & reg::uart::CLKDIV_FRAG_MASK);
    }

    // Reads out what the RX FIFO holds, for an open that moved the rate or the frame under it.
    // By reads: on the ESP32, UART1's FIFO reset bits disturb UART2 and UART2 has none (ESP32
    // TRM v5.8 section 19.3.3).
    void rx_discard(uintptr_t regs);
}

#endif
