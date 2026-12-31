// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// MK64FN1M0 chip backend for FRDM-K64F (K64P144M120SF5RM).

#include <kickos/arch/arch.h>
#include <kickos/arch/bounded_wait.h>
#include <kickos/arch/console_poll.h>
#include <kickos/arch/clk_anchor.h>
#include <kickos/console_tx.h>
#include <kickos/io/mmio.h>

#include <kickos/sys/abi.h>

#include <stdint.h>

#include "clock_bringup.h"
#include "pinmux.h"
#include "regs.h"
#include <kickos/chip_limits.h>
#include <kickos/chip_mmap.h>
#include "board_pins.h"
#include "uart_class.h"
#include "irq.h"
#include "regs/aips.h"
#include "regs/gpio.h"
#include "regs/mcg.h"
#include "regs/osc.h"
#include "regs/pit.h"
#include "regs/port.h"
#include "regs/sim.h"
#include "mpu_stash.h"
#include "regs/sysmpu.h"
#include "sysmpu_error.h"
#include "sysmpu_encode.h"
#include "sysmpu_rights.h"
#include "regs/uart.h"
#include "regs/wdog.h"
#include "crt_tail.h"

namespace mmap = kickos::mk64f::mmap;
namespace reg = kickos::mk64f::reg;
namespace irq = kickos::mk64f::irq;
namespace clocktree = kickos::mk64f::clocktree;

namespace kickos
{
    void kprintf(char const* fmt, ...);
}

extern "C"
{
    void kickos_armv7m_ccr_init(void);
    void kickos_armv7m_init(void);

    // FEI reset clock: MCGOUTCLK = 32.768 kHz internal ref x 640 FLL.
    uint32_t SystemCoreClock = 20971520u;
}

namespace
{
    // Bus clock = core / BUS_DIV, used by BOTH the OUTDIV2 field and the PIT rate in
    // arch_clock_now, so retuning the divider cannot silently rescale kernel time.
    constexpr uint32_t BUS_DIV = 2;
    // SIM_CLKDIV1: core /1, bus /2, FlexBus /2, flash /5 (FLASHCLK must stay <= 25 MHz). Each
    // field is divide-1, in nibbles [31:16].
    constexpr uint32_t CLKDIV1_120MHZ =
        (0u << 28) | ((BUS_DIV - 1u) << 24) | (1u << 20) | (4u << 16);


    constexpr uintptr_t pcr(uint32_t port, uint32_t pin)
    {
        return mmap::PORTA_BASE + port * mmap::PORT_STRIDE + pin * reg::port::PCR_STRIDE;
    }

    constexpr uint32_t pcr_mux(uint32_t select) { return select << reg::port::PCR_MUX_SHIFT; }

    constexpr uint32_t LED_BIT = 1u << KICKOS_BOARD_LED_BIT;

    constexpr uintptr_t led_out(bool level)
    {
        if (level)
        {
            return KICKOS_BOARD_LED_PORT_BASE + reg::gpio::PSOR_OFFSET;
        }
        return KICKOS_BOARD_LED_PORT_BASE + reg::gpio::PCOR_OFFSET;
    }
    constexpr bool LED_LIT = KICKOS_BOARD_LED_ACTIVE_LOW == 0;

    // A UART's SIM clock gate, and whether the core clock or the bus clock runs it: UART0 and
    // UART1 the core clock, the others the bus clock (RM 5.7.10).
    struct uart_row
    {
        uintptr_t base;
        uintptr_t scgc;
        uint32_t scgc_bit;
        bool core_clocked;
    };

    constexpr uart_row UARTS[] = {
        {mmap::UART0_BASE, reg::sim::SCGC4, reg::sim::SCGC4_UART0, true},
        {mmap::UART1_BASE, reg::sim::SCGC4, reg::sim::SCGC4_UART1, true},
        {mmap::UART2_BASE, reg::sim::SCGC4, reg::sim::SCGC4_UART2, false},
        {mmap::UART3_BASE, reg::sim::SCGC4, reg::sim::SCGC4_UART3, false},
        {mmap::UART4_BASE, reg::sim::SCGC1, reg::sim::SCGC1_UART4, false},
        {mmap::UART5_BASE, reg::sim::SCGC1, reg::sim::SCGC1_UART5, false},
    };

    constexpr uart_row uart_of(uintptr_t base)
    {
        for (uart_row const& row : UARTS)
        {
            if (row.base == base)
            {
                return row;
            }
        }
        return {0, 0, 0, false};
    }

    constexpr uintptr_t CONSOLE_BASE = KICKOS_BOARD_CONSOLE_BASE;
    constexpr uart_row CONSOLE_UART = uart_of(CONSOLE_BASE);
    static_assert(CONSOLE_UART.base != 0u, "the board's console is not a UART of this chip");

    namespace con
    {
        constexpr uintptr_t BDH = CONSOLE_BASE + reg::uart::BDH_OFFSET;
        constexpr uintptr_t BDL = CONSOLE_BASE + reg::uart::BDL_OFFSET;
        constexpr uintptr_t C1 = CONSOLE_BASE + reg::uart::C1_OFFSET;
        constexpr uintptr_t C2 = CONSOLE_BASE + reg::uart::C2_OFFSET;
        constexpr uintptr_t S1 = CONSOLE_BASE + reg::uart::S1_OFFSET;
        constexpr uintptr_t S2 = CONSOLE_BASE + reg::uart::S2_OFFSET;
        constexpr uintptr_t C3 = CONSOLE_BASE + reg::uart::C3_OFFSET;
        constexpr uintptr_t D = CONSOLE_BASE + reg::uart::D_OFFSET;
        constexpr uintptr_t C4 = CONSOLE_BASE + reg::uart::C4_OFFSET;
        constexpr uintptr_t C5 = CONSOLE_BASE + reg::uart::C5_OFFSET;
        constexpr uintptr_t MODEM = CONSOLE_BASE + reg::uart::MODEM_OFFSET;
        constexpr uintptr_t IR = CONSOLE_BASE + reg::uart::IR_OFFSET;
        constexpr uintptr_t PFIFO = CONSOLE_BASE + reg::uart::PFIFO_OFFSET;
        constexpr uintptr_t CFIFO = CONSOLE_BASE + reg::uart::CFIFO_OFFSET;
        constexpr uintptr_t C7816 = CONSOLE_BASE + reg::uart::C7816_OFFSET;
    }

    // The window arch_console_reclaim rewrites and the one the driver is granted: ONE constant,
    // so a reclaim cannot reach registers whose holder was never checked.
    constexpr uintptr_t CONSOLE_WIN_BASE = CONSOLE_BASE;
    constexpr size_t CONSOLE_WIN_SIZE = KICKOS_BOARD_CONSOLE_SIZE;

    static_assert(con::BDH >= CONSOLE_WIN_BASE and con::BDH < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                  and con::BDL < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                  and con::C1 < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                  and con::C2 < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                  and con::C3 < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                  and con::C4 < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                  and con::C5 < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                  and con::S2 < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                  and con::IR < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                  and con::MODEM < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                  and con::PFIFO < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                  and con::CFIFO < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                  and con::C7816 < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE,
                  "arch_console_reclaim writes outside the window it reports");

    // Chained PIT channels 0/1 as a 64-bit monotonic down-counter (RM ch.44); DWT_CYCCNT can
    // return invalid values. PIT channels and MCR share AIPS slot 55: opening it to userspace
    // also exposes the kernel clock, including MCR.MDIS which can stop it.
    void pit_clock_init()
    {
        // arch_clock_now MUST NOT run before this: the PIT is clock-gated out of reset and an
        // ungated AIPS read BusFaults.
        r32(reg::sim::SCGC6) |= reg::sim::SCGC6_PIT;
        // The gate opens some bus cycles after the SCGC6 store, and a PIT store that beats it is
        // dropped: at -Os the MCR write below is lost, MCR keeps MDIS=1, and the counter never
        // runs. Read SCGC6 back; a (void) cast performs no access on a volatile lvalue.
        uint32_t const gate = r32(reg::sim::SCGC6);
        __asm volatile("" ::"r"(gate) : "memory");
        r32(reg::pit::MCR) = 0;                      // MDIS=0 (enable), FRZ=0
        // ch1 (MSW) decrements when ch0 (LSW) rolls under; ch0 is enabled last so the 64-bit
        // counter starts coherently.
        r32(reg::pit::LDVAL0) = 0xFFFFFFFFu;
        r32(reg::pit::LDVAL1) = 0xFFFFFFFFu;
        r32(reg::pit::TCTRL1) = reg::pit::TCTRL_CHN | reg::pit::TCTRL_TEN;
        r32(reg::pit::TCTRL0) = reg::pit::TCTRL_TEN;
    }

    // Elapsed ticks (the counter runs DOWN from all-ones). The MSW is read LAST and retried until
    // stable across the LSW read, so a preemption straddling a ch0 roll-under cannot return a
    // torn value. Needs no IRQ save.
    uint64_t pit_ticks()
    {
        uint32_t hi;
        uint32_t lo;
        do
        {
            hi = r32(reg::pit::CVAL1);
            lo = r32(reg::pit::CVAL0);
        } while (r32(reg::pit::CVAL1) != hi);
        uint64_t down = (static_cast<uint64_t>(hi) << 32) | lo;
        return ~down;
    }

    // Written ONLY at a rate edge: init() in arch_init and reprice() in arch_cpu_clock_set. The
    // PIT runs off the BUS clock, so every rate handed to it is SystemCoreClock / BUS_DIV.
    kickos::arch_clk_anchor g_clk;

    void wdog_disable()
    {
        // The WDOG resets the part ~238 ms after reset, and the unlock must complete within 256
        // bus cycles of reset (RM 24.3.2). The two keys must land within 20 bus cycles of each
        // other (RM 24.3.1), hence one asm block: an -O0 build could insert a store helper
        // between them.
        volatile uint16_t* unlock = reinterpret_cast<volatile uint16_t*>(reg::wdog::UNLOCK);
        uint32_t k1 = reg::wdog::UNLOCK_KEY_1;
        uint32_t k2 = reg::wdog::UNLOCK_KEY_2;
        __asm volatile("strh %1, [%0]\n\t"
                       "strh %2, [%0]"
                       ::"r"(unlock), "r"(k1), "r"(k2) : "memory");
        // The reset value with WDOGEN cleared: a bare 0x0010 would clear a reserved bit that
        // resets to 1.
        r16(reg::wdog::STCTRLH) = reg::wdog::STCTRLH_DISABLE;
    }

    // From the live SystemCoreClock, with TE/RE clear. BDH goes before BDL, whose write latches
    // the divisor. ALWAYS inlined: reclaim stays straight-line stores.
    inline __attribute__((always_inline)) void console_set_baud(void)
    {
        uint32_t const baud = 115200u;
        uint32_t clk = SystemCoreClock;
        if constexpr (not CONSOLE_UART.core_clocked)
        {
            clk = SystemCoreClock / BUS_DIV;
        }
        uint32_t const sbr = reg::uart::baud_sbr(clk, baud);
        uint32_t const brfa = reg::uart::baud_brfa(clk, baud);
        r8(con::BDH) = static_cast<uint8_t>((sbr >> 8) & 0x1F);
        r8(con::BDL) = static_cast<uint8_t>(sbr & 0xFF);
        r8(con::C4) = static_cast<uint8_t>(brfa & 0x1F);
    }

    void console_uart_init()
    {
        r32(reg::sim::SCGC5) |= (1u << (reg::sim::SCGC5_PORT_SHIFT + KICKOS_BOARD_CONSOLE_RX_PORT))
                                | (1u << (reg::sim::SCGC5_PORT_SHIFT + KICKOS_BOARD_CONSOLE_TX_PORT));
        r32(CONSOLE_UART.scgc) |= CONSOLE_UART.scgc_bit;
        r32(pcr(KICKOS_BOARD_CONSOLE_RX_PORT, KICKOS_BOARD_CONSOLE_RX_BIT)) = pcr_mux(KICKOS_BOARD_CONSOLE_RX_SELECT);
        r32(pcr(KICKOS_BOARD_CONSOLE_TX_PORT, KICKOS_BOARD_CONSOLE_TX_BIT)) = pcr_mux(KICKOS_BOARD_CONSOLE_TX_SELECT);

        r8(con::C2) = 0; // disable TX/RX while configuring
        console_set_baud();
        r8(con::C2) = reg::uart::C2_TE | reg::uart::C2_RE; // TIE stays clear; the console ring primes it
    }

    int k64_tx_slot_free(void)
    {
        if (kickos::mk64f::driver::uart0_tx_ready(CONSOLE_BASE))
        {
            return 1;
        }
        return 0;
    }
    void k64_tx_push(uint8_t b) { r8(con::D) = b; }
    void k64_tx_irq_enable(void) { r8(con::C2) = static_cast<uint8_t>(r8(con::C2) | reg::uart::C2_TIE); }
    void k64_tx_irq_disable(void) { r8(con::C2) = static_cast<uint8_t>(r8(con::C2) & ~reg::uart::C2_TIE); }
    console_tx_backend const k64_console_backend = {
        k64_tx_slot_free, k64_tx_push, k64_tx_irq_enable, k64_tx_irq_disable,
        &kickos_console_tx_storage};

    // K64 SYSMPU (RM section 19), not the ARM core MPU. RGD0 supplies supervisor access; RGD1..10
    // hold user regions (sysmpu_rights.h); permissions are the union of matching descriptors.

    // The blocks the periph seam opens, by exact base: the SIM gate of each and its AIPS0 slot.
    // At most one entry per slot: a disable closes the whole slot, a second entry's holder too.
    //
    // No PIT entry: PACR slot 55 covers the whole 4 KB block, so clearing SP for a granted ch2
    // window would expose the chained ch0+ch1 pair arch_clock_now uses, which arch_reserved_blocks
    // protects by address.
    struct PeriphGate
    {
        uintptr_t scgc;
        uint32_t scgc_bit;
        uint32_t slot;
        uintptr_t bridge;
    };

    bool periph_gate_of(uintptr_t base, PeriphGate* g)
    {
        g->bridge = mmap::AIPS0_BASE;
        if (base == mmap::ENET_BASE)
        {
            g->scgc = reg::sim::SCGC2;
            g->scgc_bit = reg::sim::SCGC2_ENET;
            g->bridge = mmap::AIPS1_BASE;
            g->slot = reg::aips::aips1_slot_of(base);
            return g->slot != reg::aips::SLOT_NONE;
        }
        uart_row const uart = uart_of(base);
        if (uart.base != 0u)
        {
            g->scgc = uart.scgc;
            g->scgc_bit = uart.scgc_bit;
            if (reg::aips::slot_of(base) == reg::aips::SLOT_NONE)
            {
                g->bridge = mmap::AIPS1_BASE;
                g->slot = reg::aips::aips1_slot_of(base);
                return g->slot != reg::aips::SLOT_NONE;
            }
        }
        else if (base == mmap::DSPI0_BASE)
        {
            g->scgc = reg::sim::SCGC6;
            g->scgc_bit = reg::sim::SCGC6_SPI0; // RM 12.2.13
        }
        else if (base == mmap::LPTMR0_BASE)
        {
            g->scgc = reg::sim::SCGC5;
            g->scgc_bit = reg::sim::SCGC5_LPTMR0; // RM 12.2.12
        }
        else
        {
            return false;
        }
        g->slot = reg::aips::slot_of(base);
        return g->slot != reg::aips::SLOT_NONE;
    }
}

extern "C"
{

void arch_init(void)
{
    // Clock first: the baud and SysTick derive from the final SystemCoreClock.
    SystemCoreClock = clocktree::bring_up(CLKDIV1_120MHZ);
    pit_clock_init();
    g_clk.init(SystemCoreClock / BUS_DIV);
    console_uart_init();
    kickos_armv7m_init();
}

// Must stay a pure read: deriving the rate here would reprice all elapsed history.
uint64_t arch_clock_now(void)
{
    return g_clk.ns_from(pit_ticks());
}

// A staged fixed set: MAX/MID land on PEE (120 MHz), LOW on the FEI clock (~20.97 MHz). Returns
// the LANDED core Hz; a failed relock still MOVED the clock and returns the truthful ~20.97 MHz
// (never 0), so cpu_clock_set runs the coherence tail. The PIT rate moves with the core and MUST
// be re-anchored here.
uint64_t arch_cpu_clock_set(uint32_t target)
{
    uint32_t const previous = SystemCoreClock;
    // MID rounds UP to MAX: there is no distinct mid point.
    uint32_t want = 120000000u;
    if (static_cast<kos_pstate_t>(target) == KOS_PSTATE_LOW)
    {
        want = 20971520u;
    }
    if (want == previous)
    {
        return previous;
    }

    // Capture AT the edge: history is priced at the OLD rate before it moves.
    uint64_t const t0 = pit_ticks();
    uint64_t const ns0 = g_clk.ns_from(t0);

    uint32_t landed;
    if (want > previous)
    {
        // Dividers BEFORE MCGOUTCLK climbs (RM 26).
        r32(reg::sim::CLKDIV1) = CLKDIV1_120MHZ;
        if (clocktree::mcg_to_pee())
        {
            landed = clocktree::PEE_HZ;
        }
        else
        {
            landed = clocktree::FEI_HZ; // relock failed: parked on FEI
        }
    }
    else
    {
        // The wider dividers are safe at any lower core clock and stay.
        clocktree::mcg_to_fei();
        landed = clocktree::FEI_HZ;
    }

    SystemCoreClock = landed;

    // The staged MCG walk (masked, ~2 ms to FEI) is the only mispriced interval. A synchronous
    // fault handler reading arch_clock_now between the stores is not guarded (panic path only).
    g_clk.reprice(t0, ns0, landed / BUS_DIV);
    return landed;
}

// The console UART's baud must be re-derived on a clock-select, and no byte may be mid-shift at
// the old baud. Both run under the caller's IrqLock.
void arch_console_flush_sync(void)
{
    // TC, not TDRE: TDRE leaves one byte still clocking out.
    (void)kickos::arch::wait_set(r8(con::S1), reg::uart::S1_TC);
}

void arch_console_retune(void)
{
    // TIE stays clear: the ring re-primes it.
    r8(con::C2) = 0;
    console_set_baud();
    r8(con::C2) = reg::uart::C2_TE | reg::uart::C2_RE;
}

// Read from the LIVE SystemCoreClock so a retune is reflected; an unmodelled block returns 0.
// Exact block-base match.
uint32_t arch_periph_clock_hz(uintptr_t base)
{
    uart_row const uart = uart_of(base);
    if ((uart.base != 0u and uart.core_clocked) or base == mmap::ENET_BASE) // the ENET: RM 3.9.1.1
    {
        return SystemCoreClock;
    }
    if (uart.base != 0u or base == mmap::DSPI0_BASE or base == mmap::PIT_BASE)
    {
        return SystemCoreClock / BUS_DIV;
    }
    return 0;
}

// The ENET alone: no other bus master of the chip has a clock gate arch_periph_enable opens. A block's
// end off the granule is cut down to it.
void arch_dma_confine(uintptr_t device, uintptr_t base, size_t size)
{
    if (device != mmap::ENET_BASE)
    {
        return;
    }
    uintptr_t const rgd = reg::sysmpu::RGD + reg::sysmpu::RGD_ENET * reg::sysmpu::RGD_STRIDE;
    r32(rgd + reg::sysmpu::RGD_WORD0) = base;
    r32(rgd + reg::sysmpu::RGD_WORD1) = ((base + size) & ~static_cast<uintptr_t>(reg::sysmpu::GRANULE - 1u)) - 1u;
    r32(rgd + reg::sysmpu::RGD_WORD2) = SYSMPU_WORD2_ENET_RW;
    r32(rgd + reg::sysmpu::RGD_WORD3) = reg::sysmpu::RGD_WORD3_VLD;
}

// Ungates the block's SIM clock and clears its AIPS Supervisor-Protect bit. Exact-base match,
// never a range.
int arch_periph_enable(uintptr_t base)
{
    // Nothing to gate: outside both bridges, and gpioblink drives it with no enable.
    if (base == mmap::GPIOA_BASE)
    {
        return 0;
    }
    PeriphGate g;
    if (not periph_gate_of(base, &g))
    {
        return -KOS_ENOTSUP;
    }
    // Clock FIRST: a PACR-open but ungated block BusFaults on the holder's first access.
    r32(g.scgc) |= g.scgc_bit;
    r32(reg::aips::pacr_of(g.slot, g.bridge)) &= ~reg::aips::pacr_sp_bit(g.slot);
    return 0;
}

// Sets the slot's SP bit back. The clock stays: the kernel console reclaims its UART after its
// driver's death.
int arch_periph_disable(uintptr_t base)
{
    if (base == mmap::GPIOA_BASE)
    {
        return 0;
    }
    PeriphGate g;
    if (not periph_gate_of(base, &g))
    {
        return -KOS_ENOTSUP;
    }
    r32(reg::aips::pacr_of(g.slot, g.bridge)) |= reg::aips::pacr_sp_bit(g.slot);
    return 0;
}

#if KICKOS_HAVE_MPU
extern "C" uint32_t arch_mpu_encode(struct arch_mpu_region const* regions, size_t n,
                                    struct arch_mpu_encoded* out)
{
    return sysmpu_encode(regions, n, out);
}

extern "C" void arch_mpu_encode_stack(uintptr_t base, size_t size, struct arch_mpu_slot* out)
{
    sysmpu_encode_slot(base, size, ARCH_MPU_R | ARCH_MPU_W, out);
}

// The RGD words the SYSMPU holds, and whether that record may be believed. A commit programs
// only the descriptors whose words differ from it, so anything that writes or invalidates an RGD
// outside the loop below must clear the flag first.
//
// ONE record for the chip, not per core: the SYSMPU is a bus-side crossbar unit every master
// shares.
//
// Not the pending image POINTER: MpuSet re-encodes in place and the records come from static
// pools, so the same pointer can address different words later.
static struct arch_mpu_slot g_mpu_held[ARCH_MPU_ENCODED_SLOTS];
static bool g_mpu_held_valid = false;

// Programs the running thread's USER grants (RGD1..) from the stash; supervisor and DMA stay
// covered by RGD0. Runs AFTER the physical swap. cpsid brackets the reprogram: a device IRQ could
// otherwise preempt a half-written (VLD-cleared) descriptor set.
extern "C" void kickos_arch_mpu_commit(void)
{
    struct arch_mpu_encoded const* const img = g_mpu_stash.image;
    if (img == nullptr)
    {
        return;
    }
    struct arch_mpu_slot const* const stack = g_mpu_stash.stack;
    uint32_t primask;
    __asm volatile("mrs %0, primask" : "=r"(primask));
    __asm volatile("cpsid i" ::: "memory");
    // One-time: strip the core's USER access from RGD0, the whole-space background, so a U-mode
    // access needs a per-thread RGD. RGDAAC0 is the WORD2 alt view and does not clear VLD.
    static bool rgd0_ready = false;
    if (not rgd0_ready)
    {
        // M0SM resets to 0b11, "as user mode" (RM 19.3.6): clearing M0UM alone would drop the
        // kernel's own access and lock the core up. 0b00 pins supervisor r/w/x.
        constexpr uint32_t core_user_and_sm = SYSMPU_WORD2_M0UM_R | SYSMPU_WORD2_M0UM_W
                                              | SYSMPU_WORD2_M0UM_X | SYSMPU_WORD2_M0SM;
        r32(reg::sysmpu::RGDAAC0) &= ~core_user_and_sm;
        r32(reg::sysmpu::CESR) |= reg::sysmpu::CESR_VLD;
        g_mpu_held_valid = false;
        rgd0_ready = true;
    }
    // Read AFTER the bring-up above, which invalidates the record.
    bool const total = not g_mpu_held_valid;
    static_assert(ARCH_MPU_ENCODED_SLOTS < reg::sysmpu::RGD_ENET);
    // Writing WORD2 clears VLD, so WORD0/1/2 go first and WORD3=VLD last.
    for (size_t i = 0; i + 1 < reg::sysmpu::RGD_ENET; i++)
    {
        uintptr_t const rgd = reg::sysmpu::RGD + (i + 1) * reg::sysmpu::RGD_STRIDE;
        if (i >= ARCH_MPU_ENCODED_SLOTS)
        {
            // Invalidated by the total commit and never written again.
            if (not total)
            {
                continue;
            }
            r32(rgd + reg::sysmpu::RGD_WORD3) = 0u;
            continue;
        }
        // An all-zero triple spells an invalidated descriptor; a seated slot always carries a
        // WORD2.
        struct arch_mpu_slot const* want = stack;
        if (i != ARCH_MPU_STACK_SLOT)
        {
            want = &img->slot[i];
        }
        struct arch_mpu_slot* const held = &g_mpu_held[i];
        if (not total and held->word0 == want->word0 and held->word1 == want->word1
            and held->word2 == want->word2)
        {
            continue;
        }
        if (want->word2 != 0u)
        {
            r32(rgd + reg::sysmpu::RGD_WORD0) = want->word0;
            r32(rgd + reg::sysmpu::RGD_WORD1) = want->word1;
            r32(rgd + reg::sysmpu::RGD_WORD2) = want->word2;
            r32(rgd + reg::sysmpu::RGD_WORD3) = reg::sysmpu::RGD_WORD3_VLD;
        }
        else
        {
            r32(rgd + reg::sysmpu::RGD_WORD3) = 0u;
        }
        *held = *want;
    }
    g_mpu_held_valid = true;
    __asm volatile("dsb" ::: "memory");
    __asm volatile("isb" ::: "memory");
    __asm volatile("msr primask, %0" ::"r"(primask) : "memory");
}
#endif

KICKOS_ARCH_BITBAND_PRESENT()

uint32_t sysmpu_error_read(uintptr_t offset)
{
    return r32(mmap::SYSMPU_BASE + offset);
}

void sysmpu_error_write(uintptr_t offset, uint32_t value)
{
    r32(mmap::SYSMPU_BASE + offset) = value;
}

// A SYSMPU protection error reaches the core as an imprecise BUS error, so neither MMFAR nor
// BFAR holds its address. The slave ports cover flash, SRAM_L/U and FlexBus ONLY (RM 3.3.6.2):
// a peripheral-window violation latches nothing, and that absence is the diagnostic.
void arch_fault_report_extra(void)
{
    size_t port = 0;
    uint32_t ear = 0;
    uint32_t edr = 0;
    if (not sysmpu_take_error(&port, &ear, &edr))
    {
        kickos::kprintf("  SYSMPU: no protection error latched (CESR=0x%x): a bus "
                        "fault outside an MPU slave port (peripheral bridge?)\n",
                        r32(reg::sysmpu::CESR));
        return;
    }
    do
    {
        char const* rw = "R";
        if (edr & 1u)
        {
            rw = "W";
        }
        kickos::kprintf("  SYSMPU ISOLATION FAULT: port=%u addr=0x%x master=%u %s "
                        "EDR=0x%x\n", static_cast<unsigned>(port), ear, (edr >> 4) & 0xFu, rw,
                        edr);
    } while (sysmpu_take_error(&port, &ear, &edr));
}

char const* arch_fault_chip_addr(uintptr_t* addr)
{
    if (not sysmpu_core_error_addr(addr))
    {
        return nullptr;
    }
    return "SYSMPU";
}

bool arch_console_write_sync(char const* buf, size_t n)
{
    return kickos::console_poll::write<k64_tx_slot_free, k64_tx_push>(buf, n);
}

console_tx_backend const* arch_console_tx_backend(int* irq_line)
{
    *irq_line = KICKOS_BOARD_CONSOLE_LINE_RXTX;
    return &k64_console_backend;
}

// A thread of the dead driver's task may still hold this window past the task's end.
void arch_console_reclaim_window(uintptr_t* base, size_t* size)
{
    *base = CONSOLE_WIN_BASE;
    *size = CONSOLE_WIN_SIZE;
}

// Restores the console UART to polled 8N1 TX for panic output. Runs privileged with IRQs masked and must
// tolerate nested re-entry: absolute stores, never read-modify-write on registers the driver may
// have changed. Clock gates and pin mux are outside the driver's window.
void arch_console_reclaim(void)
{
    r8(con::C2) = 0;    // the config registers below require TE/RE clear
    r8(con::C5) = 0;    // DMA request enables
    r8(con::MODEM) = 0; // TXCTSE=0: else the polled writer waits forever on an absent CTS
    r8(con::C3) = 0;    // TXINV=0
    r8(con::S2) = 0;
    r8(con::IR) = 0;    // infrared modulation on the TX pin
    if constexpr (CONSOLE_BASE == mmap::UART0_BASE)
    {
        r8(con::C7816) = 0; // ISO-7816 is UART0's alone (RM 3.9.6.2)
    }
    r8(con::PFIFO) = 0;
    r8(con::CFIFO) = reg::uart::CFIFO_TXFLUSH | reg::uart::CFIFO_RXFLUSH;

    console_set_baud();

    r8(con::C1) = 0;                // 8N1
    r8(con::C2) = reg::uart::C2_TE; // TX only
}

// PDDR has no per-pin alias: a read-modify-write, safe only because this runs on the one core with
// interrupts masked.
void arch_diag_led_init(void)
{
    r32(reg::sim::SCGC5) |= (1u << (reg::sim::SCGC5_PORT_SHIFT + KICKOS_BOARD_LED_PORT));
    // The gate needs a bus transaction before the PCR store, or that store is dropped.
    uint32_t const gate = r32(reg::sim::SCGC5);
    __asm volatile("" ::"r"(gate) : "memory");
    r32(pcr(KICKOS_BOARD_LED_PORT, KICKOS_BOARD_LED_BIT)) = reg::port::PCR_MUX_GPIO;
    r32(KICKOS_BOARD_LED_PORT_BASE + reg::gpio::PDDR_OFFSET) |= LED_BIT;
    r32(led_out(not LED_LIT)) = LED_BIT;
}

void arch_diag_led_set(int on)
{
    if (on != 0)
    {
        r32(led_out(LED_LIT)) = LED_BIT;
    }
    else
    {
        r32(led_out(not LED_LIT)) = LED_BIT;
    }
}

// func is the raw PCR value. The PORT clock is gated FIRST: an unclocked PCR access faults.
int arch_pinmux_set(uint32_t id, uint32_t func)
{
    uint32_t const port = id / KICKOS_CHIP_PORT_PINS;
    uint32_t const pin = id % KICKOS_CHIP_PORT_PINS;
    int const refused = kickos::mk64f::pinmux::refusal(func);
    if (refused != 0)
    {
        return refused;
    }
    r32(reg::sim::SCGC5) |= (1u << (reg::sim::SCGC5_PORT_SHIFT + port));
    // The gate needs an intervening bus transaction before the PCR store or that store is
    // dropped.
    uint32_t const gate = r32(reg::sim::SCGC5);
    __asm volatile("" ::"r"(gate) : "memory");
    uintptr_t const pcr = mmap::PORTA_BASE + port * mmap::PORT_STRIDE + pin * reg::port::PCR_STRIDE;
    r32(pcr) = kickos::mk64f::pinmux::merged(r32(pcr), func);
    return 0;
}

void Reset_Handler(void)
{
    wdog_disable(); // first: the watchdog would reset the part mid-bring-up
    kickos_armv7m_ccr_init();
    kickos_armv7m_enable_fpu(); // before ANY later code: a hard-float ABI could emit FP anywhere

    kickos_ranges_init();
    kickos_crt_tail();
}

}
