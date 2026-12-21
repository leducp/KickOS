// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The two PL011s both parts carry (RP2040 datasheet RP-008371-DS-1, 4.2 / RP2350 datasheet
// RP-008373-DS-2, 12.1). Included inside a chip's reg::uart namespace, after clocks.h, xosc.h,
// pl011_baud.h and the PL011 register layout.

#ifndef KICKOS_ARCH_ARM_CHIP_RP2XXX_REGS_UART_INC
#define KICKOS_ARCH_ARM_CHIP_RP2XXX_REGS_UART_INC

constexpr uintptr_t UART0_BASE = mmap::UART0_BASE;
constexpr uintptr_t UART1_BASE = mmap::UART1_BASE;

// FEN stays OFF: with the TX FIFO on, the transmit interrupt fires only as the FIFO descends
// through the watermark, so a one-byte prime would never re-trigger the drain.
constexpr uint32_t LCR_H_8N1 = kickos::pl011::LCR_H_WLEN_8;

// clk_peri is the XOSC until clk_sys is on the PLL, then clk_sys.
constexpr uint32_t IBRD_115200 = rp2xxx::pl011_ibrd(xosc::FREQ_HZ, 115200u);
constexpr uint32_t FBRD_115200 = rp2xxx::pl011_fbrd(xosc::FREQ_HZ, 115200u);
constexpr uint32_t IBRD_PLL = rp2xxx::pl011_ibrd(clocks::CLK_SYS_HZ, 115200u);
constexpr uint32_t FBRD_PLL = rp2xxx::pl011_fbrd(clocks::CLK_SYS_HZ, 115200u);

#endif
