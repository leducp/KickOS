// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Bring-up and console transport shared by the RP2040 and the RP2350 (datasheets RP-008371-DS-1
// and RP-008373-DS-2); a section number written "a / b" cites the RP2040 first.

#include <kickos/arch/arch.h>
#include <kickos/arch/bounded_wait.h>
#include <kickos/arch/console_poll.h>
#include <kickos/chip_limits.h>
#include <kickos/console_tx.h>
#include <kickos/sys/abi.h>

#include <stdint.h>

#include "board_pins.h"
#include "bringup_values.h"
#include "clock_bringup.h"
#include "family_map.h"
#include "pin_guard.h"
#include "regs/clocks.h"
#include "regs/io_bank0.h"
#include "regs/pads.h"
#include "regs/pll.h"
#include "regs/resets.h"
#include "regs/sio.h"
#include "regs/timer.h"
#include "regs/uart.h"
#include "regs/xosc.h"
#include "rp2xxx.h"

// clk_sys in Hz, which SysTick reads live.
extern "C" uint32_t SystemCoreClock;

namespace reg = kickos::rp2xxx::reg;
namespace pl011 = kickos::pl011;

namespace
{
    namespace con
    {
        constexpr uintptr_t BASE = KICKOS_BOARD_CONSOLE_BASE;
        constexpr uintptr_t DR = BASE + pl011::DR;
        constexpr uintptr_t FR = BASE + pl011::FR;
        constexpr uintptr_t IBRD = BASE + pl011::IBRD;
        constexpr uintptr_t FBRD = BASE + pl011::FBRD;
        constexpr uintptr_t LCR_H = BASE + pl011::LCR_H;
        constexpr uintptr_t CR = BASE + pl011::CR;
        constexpr uintptr_t IFLS = BASE + pl011::IFLS;
        constexpr uintptr_t IMSC = BASE + pl011::IMSC;
        constexpr uintptr_t DMACR = BASE + pl011::DMACR;
    }
}

#if KICKOS_RP2XXX_CONSOLE
namespace
{
    // Relies on the FIFO being off (LCR_H_8N1). Unmasking TXIM on an idle transmitter may raise
    // nothing, so the ring writes the first byte itself. That its completion raises TXIM is an
    // analogy with other parts: no PL011 manual says it (console_tx.cc). IMSC goes through the
    // SET/CLR aliases, never a read-modify-write.
    int tx_slot_free(void)
    {
        return (r32(con::FR) & pl011::FR_TXFF) == 0;
    }
    void tx_push(uint8_t b)
    {
        r32(con::DR) = b;
    }
    void tx_irq_enable(void)
    {
        r32(con::IMSC + kickos::rp2xxx::ATOMIC_SET) = pl011::INT_TX;
    }
    void tx_irq_disable(void)
    {
        r32(con::IMSC + kickos::rp2xxx::ATOMIC_CLR) = pl011::INT_TX;
    }
}

console_tx_backend const kickos::rp2xxx::console_backend = {
    tx_slot_free, tx_push, tx_irq_enable, tx_irq_disable, &kickos_console_tx_storage};
#endif

namespace kickos::rp2xxx
{
    bool wait_mask(uintptr_t addr, uint32_t mask)
    {
        return kickos::arch::wait_set(r32(addr), mask);
    }

    void unreset(uint32_t mask)
    {
        r32(reg::resets::RESET + ATOMIC_CLR) = mask;
        wait_mask(reg::resets::RESET_DONE, mask);
    }

    void clocks_init()
    {
        SystemCoreClock = clocktree::bring_up();
    }

    // Refused below CLK_SYS_MIN_FOR_USB_HZ: full-speed USB cannot run off the ROSC, and a slow
    // clk_sys breaks the clk_sys > 1.1 x clk_usb workaround for RP2040-E16 / RP2350-E12. Silent,
    // the console not being up yet: the driver finds the block still in reset.
    void usb_clock_init()
    {
        if (SystemCoreClock < reg::clocks::CLK_SYS_MIN_FOR_USB_HZ)
        {
            return;
        }
        r32(reg::resets::RESET + ATOMIC_SET) = reg::resets::PLL_USB;
        r32(reg::resets::RESET + ATOMIC_CLR) = reg::resets::PLL_USB;
        wait_mask(reg::resets::RESET_DONE, reg::resets::PLL_USB);

        r32(reg::pll_usb::CS) = reg::pll::CS_REFDIV_1;
        r32(reg::pll_usb::FBDIV_INT) = reg::pll_usb::FBDIV_100;
        r32(reg::pll_usb::PWR + ATOMIC_CLR) = reg::pll::PWR_PD | reg::pll::PWR_VCOPD;
        if (not wait_mask(reg::pll_usb::CS, reg::pll::CS_LOCK))
        {
            return;
        }
        r32(reg::pll_usb::PRIM) = reg::pll_usb::PRIM_POSTDIV;
        r32(reg::pll_usb::PWR + ATOMIC_CLR) = reg::pll::PWR_POSTDIVPD;

        // clk_usb has no glitchless mux, so its source changes only with the generator stopped
        // (datasheet 2.15.3.2 / 8.1.3.2).
        r32(reg::clocks::CLK_USB_CTRL) = reg::clocks::CLK_USB_AUXSRC_PLL_USB;
        part::clk_usb_stop_wait();
        r32(reg::clocks::CLK_USB_CTRL) =
            reg::clocks::CLK_USB_AUXSRC_PLL_USB | reg::clocks::CLK_USB_ENABLE;

        // RESET_DONE asserts only once clk_usb runs, and the DPRAM is unreachable until then.
        unreset(reg::resets::USBCTRL);
    }

    // One store clears the pad's release bits and output disable, ahead of its input enable. The
    // SIO output is settled first, so the pin never drives what an earlier holder left there.
    void pin_function(uint32_t pin, uint32_t func)
    {
        uintptr_t oe = reg::sio::gpio_oe_clr(pin);
        if ((func & PIN_SIO_OUT) != 0u)
        {
            oe = reg::sio::gpio_oe_set(pin);
        }
        r32(oe) = 1u << (pin % 32u);
        r32(reg::io_bank0::gpio_ctrl(pin)) = func & PIN_FUNCSEL_MASK;
        uint32_t const clr = pad_clear(func, part::PAD_RELEASE, reg::pads::OD);
        if (clr != 0u)
        {
            r32(reg::pads::gpio(pin) + ATOMIC_CLR) = clr;
        }
        if ((func & PIN_INPUT) != 0u)
        {
            r32(reg::pads::gpio(pin) + ATOMIC_SET) = reg::pads::IE;
        }
    }
}

namespace
{
    // The window arch_console_reclaim rewrites: the console UART's whole APB slot, which is
    // the register block plus the XOR/SET/CLR aliases at +0x1000/+0x2000/+0x3000. The aliases
    // must be inside it: a holder granted only an alias writes the very same registers.
    constexpr uintptr_t CONSOLE_WIN_BASE = con::BASE;
    constexpr size_t CONSOLE_WIN_SIZE = KICKOS_BOARD_CONSOLE_SIZE;

    static_assert(con::IBRD >= CONSOLE_WIN_BASE
                      and con::IBRD < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                      and con::FBRD < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                      and con::LCR_H < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                      and con::CR < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                      and con::IFLS < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                      and con::IMSC < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                      and con::DMACR < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE,
                  "arch_console_reclaim writes outside the window it reports");

    // IBRD, FBRD, then LCR_H: the three are one internal register that latches only on the LCR_H
    // write (DS 4.2.3.2 / 12.1.3.2). 8N1, FEN off.
    void uart_frame_set()
    {
        if (kickos::rp2xxx::clocktree::console_clk_on_pll())
        {
            r32(con::IBRD) = reg::uart::IBRD_PLL;
            r32(con::FBRD) = reg::uart::FBRD_PLL;
        }
        else
        {
            r32(con::IBRD) = reg::uart::IBRD_115200;
            r32(con::FBRD) = reg::uart::FBRD_115200;
        }
        r32(con::LCR_H) = reg::uart::LCR_H_8N1;
    }

    static_assert((KICKOS_BOARD_CONSOLE_TX_SELECT & ~kickos::rp2xxx::PIN_FUNCSEL_MASK) == 0u
                      and (KICKOS_BOARD_CONSOLE_RX_SELECT & ~kickos::rp2xxx::PIN_FUNCSEL_MASK) == 0u,
                  "a console pin's function is wider than the funcsel field");
}

namespace kickos::rp2xxx
{
    // After clocks_init, whose clock tree picks the divisors.
    void console_uart_init()
    {
        pin_function(KICKOS_BOARD_CONSOLE_TX_BIT, KICKOS_BOARD_CONSOLE_TX_SELECT | PIN_DRIVE);
        pin_function(KICKOS_BOARD_CONSOLE_RX_BIT, KICKOS_BOARD_CONSOLE_RX_SELECT | PIN_INPUT);
        uart_frame_set();
        r32(con::IMSC) = 0; // the ring arms TXIM
        r32(con::CR) = pl011::CR_RUN;
    }
}

extern "C"
{

bool arch_console_write_sync(char const* buf, size_t n)
{
    if (n == 0)
    {
        return true;
    }
#if KICKOS_RP2XXX_CONSOLE
    return kickos::console_poll::write<tx_slot_free, tx_push>(buf, n);
#else
    (void)buf;
    return false;
#endif
}

void arch_console_reclaim_window(uintptr_t* base, size_t* size)
{
#if KICKOS_RP2XXX_CONSOLE
    *base = CONSOLE_WIN_BASE;
    *size = CONSOLE_WIN_SIZE;
#else
    *base = 0;
    *size = 0;
#endif
}

// Panic-path reclaim after a userspace driver may have garbled every writable register in the
// window. Runs privileged with IRQs masked; MUST be idempotent and re-entrant: straight-line
// ABSOLUTE stores, no read-modify-write.
// Bytes a dead driver left in the TX FIFO may still shift out ahead of the dump: with FEN clear
// they stay behind a 1-byte holding register (DS 4.2.3.2.5 / 12.1.3.2.5), whatever DDI 0183G
// 3.3.8 says. The pin mux and pads are outside the window (arch_pinmux_set refuses the console
// pins); RESETS and CLOCKS are reserved blocks.
void arch_console_reclaim(void)
{
#if KICKOS_RP2XXX_CONSOLE
    // Silence first: a stale TXIM storms the console IRQ through the dump. Absolute store, not
    // the CLR alias rp_tx_irq_disable uses, which would leave every other source as found.
    r32(con::IMSC) = 0;

    // Stop the UART before the LCR writes below: every LCR write must precede enabling the
    // UART (DS 4.2.7 / 12.1.7).
    r32(con::CR) = 0;

    // Also clears BRK, which pins UARTTXD low and sends nothing.
    uart_frame_set();

    r32(con::DMACR) = 0; // a DMA channel still armed on TXDMAE interleaves its own bytes
    r32(con::IFLS) = pl011::IFLS_RESET; // inert while FEN is off; not worth depending on that

    // LAST, and absolute: CTSEN gates every byte on a CTS this board does not wire, LBE feeds
    // UARTTXD back into UARTRXD, SIREN turns the pin into IrDA pulses.
    r32(con::CR) = pl011::CR_RUN;
#endif
}

// Both UARTs take clk_peri as UARTCLK (DS 4.2 / 12.1).
uint32_t arch_periph_clock_hz(uintptr_t base)
{
    if (base != reg::uart::UART0_BASE and base != reg::uart::UART1_BASE)
    {
        return 0u;
    }
    return kickos::rp2xxx::clocktree::clk_peri_hz();
}

// Blocks until the console UART is transmission-complete: FR.TXFF clear only means the holding
// register took the byte, FR.BUSY waits for the last stop bit (DS 4.2.8 / 12.1.8).
void arch_console_flush_sync(void)
{
#if KICKOS_RP2XXX_CONSOLE
    (void)kickos::arch::wait_clear(r32(con::FR), pl011::FR_BUSY);
#endif
}

// Monotonic clock from the 64-bit system timer. The non-latching RAW halves are read hi/lo/hi to
// tolerate a rollover between the reads, which stays correct on a second core (the latching
// TIMELR/TIMEHR pair is single-core only).
uint64_t arch_clock_now(void)
{
    uint32_t hi = r32(reg::timer::TIMERAWH);
    uint32_t lo;
    while (true)
    {
        lo = r32(reg::timer::TIMERAWL);
        uint32_t hi2 = r32(reg::timer::TIMERAWH);
        if (hi2 == hi)
        {
            break;
        }
        hi = hi2;
    }
    return ((static_cast<uint64_t>(hi) << 32) | lo) * 1000ull;
}

// One-shot pin-function config (KOS_SYS_PINMUX_SET), `func` packed as bringup_values.h states.
// A peripheral input needs PIN_INPUT: the RP2350's input enable resets 0.
int arch_pinmux_set(uint32_t pin, uint32_t func)
{
    if (pin >= KICKOS_CHIP_PIN_COUNT)
    {
        return -KOS_EINVAL;
    }
    if (kickos::board_pin_kernel_owned(pin))
    {
        return -KOS_EBUSY;
    }
    kickos::rp2xxx::pin_function(pin, func);
    return 0;
}

// Telemetry trace clock: the low 32 bits of the free-running 1 MHz system timer (us, wraps
// ~71 min). Same source as arch_clock_now (a single RAW-low read), so the SESSION-anchor rate
// is exactly 1000 ns/tick.
uint32_t arch_trace_now(void)
{
    return r32(reg::timer::TIMERAWL);
}

}
