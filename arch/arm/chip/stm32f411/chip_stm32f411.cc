// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// STM32F411 (STM32F411E-DISCO, Cortex-M4F) chip backend (RM0383).
//
// The HSI RC is too imprecise for a reliable 115200 console, hence the HSE crystal and PLL. A
// dead crystal degrades to the 16 MHz HSI instead of hanging, and the BRR follows whichever APB1
// clock results. Peripheral clocks run in WFI, so the TXE drain continues while the core sleeps.

#include "regs.h"
#include <kickos/chip_limits.h>
#include <kickos/chip_mmap.h>
#include "irq.h"
#include <chip_layout.h>
#include "regs/flash.h"
#include "regs/gpio.h"
#include "regs/rcc.h"
#include "regs/tim.h"
#include "regs/usart.h"
#include "board_pins.h"
#include "usart_class.h"
#include "stm32_gpio.h"
#include "stm32_usart.h"
#include "clock_bringup.h"
#include "pinmux.h"

#include <kickos/arch/arch.h>
#include <kickos/arch/bounded_wait.h>
#include <kickos/arch/console_poll.h>
#include "pin_guard.h"
#include <kickos/arch/clk_anchor.h>
#include <kickos/arch/wrap_extend.h>
#include <kickos/board_config.h>
// A board shipping no board_wiring.h fails here rather than compiling against another board's
// crystal.
#include <kickos/board_wiring.h>
#include <kickos/console_tx.h>
#include <kickos/io/mmio.h>
#include <kickos/sys/abi.h>

#include <stdint.h>

namespace mmap = kickos::stm32f411::mmap;
namespace irq = kickos::stm32f411::irq;
namespace rcc = kickos::stm32f411::reg::rcc;
namespace flash = kickos::stm32f411::reg::flash;
namespace gpio = kickos::stm32f411::reg::gpio;
namespace tim = kickos::stm32f411::reg::tim;
namespace usart = kickos::stm32f411::reg::usart;
namespace stm32 = kickos::stm32;
namespace clocktree = kickos::stm32f411::clocktree;

static_assert(irq::TIM2_IRQ == KICKOS_LAYOUT_LINE_TIM2_IRQ,
              "startup.S vectors the clock-wrap ISR at KICKOS_LAYOUT_LINE_TIM2_IRQ");

namespace kickos
{
    int kmain(int argc, char** argv);
}

extern "C"
{
    void kickos_armv7m_ccr_init(void);
    void kickos_armv7m_init(void);

    extern void (*__init_array_start[])();
    extern void (*__init_array_end[])();

    uint32_t SystemCoreClock = 16000000u; // HSI at reset
}

namespace
{
    // Main PLL from HSE -> 84 MHz. PLLM makes VCO_in exactly 1 MHz whatever the crystal, so
    // PLLN/PLLP/PLLQ are board-independent:
    //   VCO_in  = HSE / PLLM  = 1 MHz                  (1..2 MHz)
    //   VCO_out = VCO_in * PLLN = 336 MHz              (100..432 MHz)
    //   SYSCLK  = VCO_out / PLLP = 84 MHz              (<=100 MHz)
    //   PLL48   = VCO_out / PLLQ = 48 MHz              (USB/SDIO)
    constexpr uint32_t PLLM = KICKOS_HSE_HZ / 1000000u;
    constexpr uint32_t PLLCFGR_VALUE =
        (rcc::PLLQ << rcc::PLLCFGR_PLLQ_SHIFT) | rcc::PLLCFGR_PLLSRC_HSE |
        rcc::PLLCFGR_PLLP_DIV4 | (rcc::PLLN << rcc::PLLCFGR_PLLN_SHIFT) |
        (PLLM << rcc::PLLCFGR_PLLM_SHIFT);

    // The APB rates: the HSI's until the PLL locks.
    uint32_t pclk1_hz = clocktree::HSI_HZ;
    uint32_t pclk2_hz = clocktree::HSI_HZ;

    // A USART's clock enable, and the APB bus that clocks it (RM0383 sec.6.3.11, 6.3.12).
    struct usart_clock
    {
        uintptr_t enr;
        uint32_t enr_bit;
        bool apb2;
    };

    constexpr usart_clock usart_clock_of(uintptr_t base)
    {
        if (base == mmap::USART1_BASE)
        {
            return {rcc::APB2ENR, rcc::APB2ENR_USART1EN, true};
        }
        if (base == mmap::USART6_BASE)
        {
            return {rcc::APB2ENR, rcc::APB2ENR_USART6EN, true};
        }
        return {rcc::APB1ENR, rcc::APB1ENR_USART2EN, false};
    }

    constexpr bool is_usart(uintptr_t base)
    {
        return base == mmap::USART1_BASE or base == mmap::USART2_BASE or base == mmap::USART6_BASE;
    }

    uint32_t usart_pclk(uintptr_t base)
    {
        if (usart_clock_of(base).apb2)
        {
            return pclk2_hz;
        }
        return pclk1_hz;
    }

    constexpr uintptr_t CONSOLE_BASE = KICKOS_BOARD_CONSOLE_BASE;
    static_assert(is_usart(CONSOLE_BASE), "the board's console is not a USART of this chip");
    constexpr usart_clock CONSOLE_CLOCK = usart_clock_of(CONSOLE_BASE);

    namespace con
    {
        constexpr uintptr_t SR = CONSOLE_BASE + usart::SR_OFFSET;
        constexpr uintptr_t DR = CONSOLE_BASE + usart::DR_OFFSET;
        constexpr uintptr_t BRR = CONSOLE_BASE + usart::BRR_OFFSET;
        constexpr uintptr_t CR1 = CONSOLE_BASE + usart::CR1_OFFSET;
        constexpr uintptr_t CR2 = CONSOLE_BASE + usart::CR2_OFFSET;
        constexpr uintptr_t CR3 = CONSOLE_BASE + usart::CR3_OFFSET;
        constexpr uintptr_t GTPR = CONSOLE_BASE + usart::GTPR_OFFSET;
    }

    void console_pins_init()
    {
        constexpr uintptr_t tx = KICKOS_BOARD_CONSOLE_TX_PORT_BASE;
        constexpr uintptr_t rx = KICKOS_BOARD_CONSOLE_RX_PORT_BASE;
        constexpr uint32_t tx_pin = KICKOS_BOARD_CONSOLE_TX_BIT;
        constexpr uint32_t rx_pin = KICKOS_BOARD_CONSOLE_RX_BIT;
        constexpr uintptr_t tx_afr = stm32::nibble_reg(tx + gpio::AFRL, tx_pin);
        constexpr uintptr_t rx_afr = stm32::nibble_reg(rx + gpio::AFRL, rx_pin);
        constexpr uint32_t tx_af = stm32::nibble_shift(tx_pin);
        constexpr uint32_t rx_af = stm32::nibble_shift(rx_pin);
        if constexpr (tx == rx)
        {
            stm32::rmw(tx + gpio::MODER, (0x3u << (tx_pin * 2u)) | (0x3u << (rx_pin * 2u)),
                       (gpio::MODER_AF << (tx_pin * 2u)) | (gpio::MODER_AF << (rx_pin * 2u)));
        }
        else
        {
            stm32::rmw(tx + gpio::MODER, 0x3u << (tx_pin * 2u), gpio::MODER_AF << (tx_pin * 2u));
            stm32::rmw(rx + gpio::MODER, 0x3u << (rx_pin * 2u), gpio::MODER_AF << (rx_pin * 2u));
        }
        if constexpr (tx_afr == rx_afr)
        {
            stm32::rmw(tx_afr, (0xFu << tx_af) | (0xFu << rx_af),
                       (uint32_t{KICKOS_BOARD_CONSOLE_TX_SELECT} << tx_af) | (uint32_t{KICKOS_BOARD_CONSOLE_RX_SELECT} << rx_af));
        }
        else
        {
            stm32::rmw(tx_afr, 0xFu << tx_af, uint32_t{KICKOS_BOARD_CONSOLE_TX_SELECT} << tx_af);
            stm32::rmw(rx_afr, 0xFu << rx_af, uint32_t{KICKOS_BOARD_CONSOLE_RX_SELECT} << rx_af);
        }
    }

    constexpr bool LED_LIT = KICKOS_BOARD_LED_ACTIVE_LOW == 0;

    // --- TIM2: the monotonic time base ---------------------------------------------
    // Not DWT_CYCCNT: it intermittently reads aliased garbage here, which the 32->64 wrap
    // extension turns into a phantom 2^32 jump that strands every timed wait.

    struct tim2_wrap_ops
    {
        static uint32_t count() { return r32(tim::CNT); }
        static bool pending() { return (r32(tim::SR) & tim::SR_UIF) != 0; }
        static bool take()
        {
            if (not pending())
            {
                return false;
            }
            r32(tim::SR) = ~tim::SR_UIF; // rc_w0
            return true;
        }
    };
    kickos::arch_wrap_extend<tim2_wrap_ops> g_clk_wrap;

    // Sole writer is init() in arch_init; a runtime retune must call reprice() at the rate edge.
    kickos::arch_clk_anchor g_clk;

    void tim2_clock_init()
    {
        // Nothing before arch_init may read the clock: a static ctor calling arch_clock_now()
        // BusFaults on the ungated APB1 access.
        r32(rcc::APB1ENR) |= rcc::APB1ENR_TIM2EN;
        // TIM2LPEN resets to 1; clearing it would freeze the clock the instant the idle
        // thread executes WFI.
        r32(rcc::APB1LPENR) |= rcc::APB1ENR_TIM2EN;
        r32(tim::CR1) = 0;
        r32(tim::PSC) = 0;
        r32(tim::ARR) = 0xFFFFFFFFu;
        r32(tim::EGR) = tim::EGR_UG;   // latches PSC/ARR; sets UIF
        r32(tim::SR) = ~tim::SR_UIF;   // drop the UG-induced UIF before arming the IRQ
        r32(tim::DIER) = tim::DIER_UIE;
        r32(tim::CR1) = tim::CR1_CEN;
        arch_irq_unmask(irq::TIM2_IRQ);
    }

    void console_usart_init()
    {
        r32(rcc::AHB1ENR) |= (1u << KICKOS_BOARD_CONSOLE_TX_PORT) | (1u << KICKOS_BOARD_CONSOLE_RX_PORT);
        r32(CONSOLE_CLOCK.enr) |= CONSOLE_CLOCK.enr_bit;
        console_pins_init();

        r32(con::CR1) = 0;         // OVER8=0, as usart_brr assumes
        r32(con::BRR) = stm32::usart_brr(usart_pclk(CONSOLE_BASE), usart::BAUD_115200);
        r32(con::CR1) = usart::CR1_UE | usart::CR1_TE | usart::CR1_RE; // TXEIE clear; ring primes it
    }

    // TXE is level-triggered: enabling TXEIE while TXE=1 raises the IRQ at once.
    int f4_tx_slot_free(void)
    {
        if (kickos::stm32f411::driver::usart_tx_ready(CONSOLE_BASE))
        {
            return 1;
        }
        return 0;
    }
    void f4_tx_push(uint8_t b) { r32(con::DR) = b; }
    void f4_tx_irq_enable(void) { r32(con::CR1) |= usart::CR1_TXEIE; }
    void f4_tx_irq_disable(void) { r32(con::CR1) &= ~usart::CR1_TXEIE; }
    console_tx_backend const f4_console_backend = {
        f4_tx_slot_free, f4_tx_push, f4_tx_irq_enable, f4_tx_irq_disable,
        &kickos_console_tx_storage};

    // The window arch_console_reclaim rewrites: ONE constant, so a reclaim cannot reach registers
    // whose holder was never checked.
    constexpr uintptr_t CONSOLE_WIN_BASE = CONSOLE_BASE;
    constexpr size_t CONSOLE_WIN_SIZE = KICKOS_BOARD_CONSOLE_SIZE;

    static_assert(con::CR1 >= CONSOLE_WIN_BASE
                  and con::CR1 < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                  and con::CR2 < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                  and con::CR3 < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                  and con::GTPR < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                  and con::BRR < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE,
                  "arch_console_reclaim writes outside the window it reports");

}

extern "C"
{

void arch_init(void)
{
    // Clock first: the BRR derives from the final PCLK1.
    clocktree::Landed const landed = clocktree::bring_up(PLLCFGR_VALUE);
    SystemCoreClock = landed.sysclk_hz;
    pclk1_hz = landed.pclk1_hz;
    pclk2_hz = landed.pclk2_hz;
    tim2_clock_init();
    // With HPRE=/1 and PPRE1 in {/1,/2} the APB timer-clock doubler makes TIM2's clock equal
    // SystemCoreClock; PPRE1 /4 or more would break that.
    g_clk.init(SystemCoreClock);
    console_usart_init();
    kickos_armv7m_init();
}

// Must stay a pure read: deriving the rate here would reprice all elapsed history.
uint64_t arch_clock_now(void)
{
    return g_clk.ns_from(g_clk_wrap.read());
}

void kickos_tim2_clock_isr(void)
{
    g_clk_wrap.on_overflow();
}

bool arch_console_write_sync(char const* buf, size_t n)
{
    return kickos::console_poll::write<f4_tx_slot_free, f4_tx_push>(buf, n);
}

// TC, not TXE: TXE only says DR handed the byte to the shift register. kickos_terminate stops
// the core right after this, so waiting on TXE would still lose the last character.
void arch_console_flush_sync(void)
{
    (void)kickos::arch::wait_set(r32(con::SR), usart::SR_TC);
}

console_tx_backend const* arch_console_tx_backend(int* irq_line)
{
    *irq_line = KICKOS_BOARD_CONSOLE_LINE_GLOBAL;
    return &f4_console_backend;
}

// On f4uartirq the IRQ thread holds this grant, not the service thread whose death notes the
// console dead.
void arch_console_reclaim_window(uintptr_t* base, size_t* size)
{
    *base = CONSOLE_WIN_BASE;
    *size = CONSOLE_WIN_SIZE;
}

// Panic-path reclaim after a userspace driver may have garbled EVERY register in its window.
// Runs privileged with IRQs masked; MUST be idempotent and re-entrant: straight-line ABSOLUTE
// stores, NO read-modify-write, since an RMW on a garbled value is not safe to repeat from a
// nested-fault re-entry.
//
// Beyond what console_usart_init sets (BRR, CR1), it clears the registers a driver can set to cause
// SILENT LOSS. The clock gate and the pin mux sit outside the window: RCC is an
// arch_reserved_blocks entry and arch_pinmux_set refuses the console pins.
void arch_console_reclaim(void)
{
    // FIRST, and the order is load-bearing: CR2's CPOL, CPHA and LBCL must not be written while
    // the transmitter is enabled (RM0383 sec.19.6.5), and this clears TE.
    r32(con::CR1) = 0;
    // CTSE postpones every byte until an unwired CTS is asserted, the true silent-loss case here;
    // IREN modulates the TX pin; HDSEL ties TX to RX; SCEN/NACK add smartcard framing; DMAT/DMAR
    // hand the data register to a DMA request.
    r32(con::CR3) = 0;
    r32(con::CR2) = 0;
    r32(con::GTPR) = 0;

    // From the live APB clock, which is the HSI when the crystal never came up.
    r32(con::BRR) = stm32::usart_brr(usart_pclk(CONSOLE_BASE), usart::BAUD_115200);

    // TXEIE stays clear; console_tx re-arms it when the ring is used again.
    r32(con::CR1) = usart::CR1_UE | usart::CR1_TE | usart::CR1_RE;
}

// The port has no per-pin alias for MODER or OTYPER: both are read-modify-writes, safe only
// because this runs on the one core with interrupts masked.
void arch_diag_led_init(void)
{
    r32(rcc::AHB1ENR) |= (1u << KICKOS_BOARD_LED_PORT);
    // The gate needs a bus transaction before the port is read, or the read returns stale bits
    // that the write-back then stores over every other pin.
    uint32_t const gate = r32(rcc::AHB1ENR);
    __asm volatile("" ::"r"(gate) : "memory");
    stm32::rmw(KICKOS_BOARD_LED_PORT_BASE + gpio::OTYPER, 1u << KICKOS_BOARD_LED_BIT, 0u);
    stm32::rmw(KICKOS_BOARD_LED_PORT_BASE + gpio::MODER, 0x3u << (KICKOS_BOARD_LED_BIT * 2u),
               gpio::MODER_OUTPUT << (KICKOS_BOARD_LED_BIT * 2u));
}

void arch_diag_led_set(int on)
{
    constexpr uintptr_t bsrr = KICKOS_BOARD_LED_PORT_BASE + gpio::BSRR;
    bool const high = (on != 0) == LED_LIT;
    if (high)
    {
        r32(bsrr) = stm32::bsrr_word(KICKOS_BOARD_LED_BIT, true);
    }
    else
    {
        r32(bsrr) = stm32::bsrr_word(KICKOS_BOARD_LED_BIT, false);
    }
}

// Presets an output pin high; -KOS_EINVAL unless the MODER field is output.
constexpr uint32_t PINMUX_OUT_HIGH = 1u << 8;

// KOS_SYS_PINMUX_SET. func layout:
//   [1:0] MODER field written verbatim (00=in, 01=out, 10=AF, 11=analog)
//   [7:4] AF number (AFRL for pin<8, AFRH for pin>=8)
//   [8]   PINMUX_OUT_HIGH, output-only
// The port's AHB1ENR bit is gated first (an unclocked GPIO access faults). PUPDR/OSPEEDR stay at
// reset.
int arch_pinmux_set(uint32_t id, uint32_t func)
{
    uint32_t const port = id / KICKOS_CHIP_PORT_PINS;
    uint32_t const pin = id % KICKOS_CHIP_PORT_PINS;
    if (not kickos::stm32f411::pinmux::port_present(port) or pin > 15u)
    {
        return -KOS_EINVAL;
    }
    uint32_t const mode = func & 0x3u;
    bool const preset_high = (func & PINMUX_OUT_HIGH) != 0u;
    if (preset_high and mode != gpio::MODER_OUTPUT)
    {
        return -KOS_EINVAL;
    }
    if (kickos::board_pin_kernel_owned(id))
    {
        return -KOS_EBUSY;
    }
    r32(rcc::AHB1ENR) |= (1u << port);
    // The gate needs an intervening bus transaction before the BSRR store, or the store is
    // dropped and the pin takes the ODR reset level (low) when MODER switches.
    uint32_t const gate = r32(rcc::AHB1ENR);
    __asm volatile("" ::"r"(gate) : "memory");
    uintptr_t const base = mmap::GPIOA_BASE + port * mmap::GPIO_STRIDE;
    // Level BEFORE MODER: a BSRR set on a still-input pin is inert and the MODER switch
    // then drives high directly. Reversed, the pin asserts the ODR reset level (low) first.
    if (preset_high)
    {
        r32(base + gpio::BSRR) = 1u << pin; // atomic set, no ODR readback
    }
    uint32_t moder = r32(base + gpio::MODER);
    moder &= ~(0x3u << (pin * 2u));
    moder |= mode << (pin * 2u);
    r32(base + gpio::MODER) = moder;

    uint32_t const af = (func >> 4u) & 0xFu;
    uintptr_t afr = base + gpio::AFRL;
    uint32_t shift = pin * 4u;
    if (pin >= 8u)
    {
        afr = base + gpio::AFRH;
        shift = (pin - 8u) * 4u;
    }
    uint32_t v = r32(afr);
    v &= ~(0xFu << shift);
    v |= af << shift;
    r32(afr) = v;
    return 0;
}

// A USART's APB rate as arch_init landed it. 0 for every other block: a WRONG branch clock
// silently garbles the wire, so an unknown must not answer with the core clock.
uint32_t arch_periph_clock_hz(uintptr_t base)
{
    if (is_usart(base))
    {
        return usart_pclk(base);
    }
    return 0u;
}

// KOS_SYS_PERIPH_ENABLE, keyed on the EXACT block base. Clock gate only. GPIO port clocks are
// arch_pinmux_set's. The console USART is the kernel's, which arch_init clocked.
int arch_periph_enable(uintptr_t base)
{
    if (base == mmap::SPI1_BASE)
    {
        r32(rcc::APB2ENR) |= rcc::APB2ENR_SPI1EN;
        return 0;
    }
    if (base == CONSOLE_BASE)
    {
        return -KOS_EBUSY;
    }
    if (is_usart(base))
    {
        usart_clock const gate = usart_clock_of(base);
        r32(gate.enr) |= gate.enr_bit;
        return 0;
    }
    return -KOS_ENOTSUP;
}

int arch_bitband_present(void)
{
    return 1;
}

void Reset_Handler(void)
{
    kickos_armv7m_ccr_init();
    kickos_armv7m_enable_fpu(); // before any code a hard-float ABI might emit FP into

    kickos_ranges_init();
    for (void (**fn)() = __init_array_start; fn != __init_array_end; fn++)
    {
        (*fn)();
    }
    arch_init();
    kickos::kmain(0, nullptr);
    arch_shutdown(0);
}

}
