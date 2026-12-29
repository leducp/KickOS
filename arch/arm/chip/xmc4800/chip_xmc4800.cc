// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Infineon XMC4800 (XMC4800 Relax Kit, Cortex-M4F) chip backend (XMC4700/XMC4800 RM V1.3).
//
// The SCU runs from the 12 MHz crystal PLL: the uncalibrated fOFI (~24 MHz) is too inaccurate for
// a stable UART baud.

#include "regs.h"
#include <kickos/chip_limits.h>
#include <kickos/chip_mmap.h>
#include "board_devices.h"
#include "board_pins.h"
#include "chip_tables.h"
#include "pinmux.h"
#include "regs/ccu4.h"
#include "regs/flash.h"
#include "regs/port.h"
#include "regs/scu.h"
#include "regs/usic.h"
#include "clock_bringup.h"
#include "usic.h"
#include "crt_tail.h"

#include <kickos/arch/arch.h>
#include <kickos/arch/bounded_wait.h>
#include <kickos/arch/clk_anchor.h>
#include <kickos/console_tx.h>
#include <kickos/io/mmio.h>

#include <kickos/sys/abi.h>

#include <stdint.h>

namespace mmap = kickos::xmc::mmap;
namespace scu = kickos::xmc::reg::scu;
namespace ccu4 = kickos::xmc::reg::ccu4;
namespace flash = kickos::xmc::reg::flash;
namespace rp = kickos::xmc::reg::port;
namespace clocktree = kickos::xmc::clocktree;

extern "C"
{
    void kickos_armv7m_ccr_init(void);
    void kickos_armv7m_init(void);
    void kickos_xmc_usic_init(void);
    bool kickos_xmc_usic_write(char const* buf, size_t n);

    uint32_t SystemCoreClock = 144000000u; // fCPU after the bring-up (drives SysTick)
}

namespace
{
    // --- CCU40: the monotonic time base (RM ch.23) ------------------------------
    // Not DWT_CYCCNT: its reads are unreliable on this silicon (observed returning DWT_CTRL's
    // value), and a 32->64 wrap extension turns one bad read into a phantom 2^32 jump that
    // strands every timed wait. CCU40's four 16-bit slices are chained into ONE free-running
    // 64-bit HARDWARE counter on fCCU, so no read can manufacture a wrap.
    //
    // CLKSET.CCUCEN alone is not enough: CCU40 also comes out of SCU reset CLOCK-GATED (CGATCLR0)
    // and held in PERIPHERAL RESET (PRCLR0), and needs the prescaler run bit (GIDLC.SPRB).
    // SLEEPCR.CCUCR keeps fCCU running in SLEEP: the idle path is a plain WFI and the CCU clock
    // gates off in SLEEP by default, which would freeze this counter on every tickless idle. A
    // DEEPSLEEP user must set DSLEEPCR too.

    inline volatile uint32_t& cc4(unsigned slice, uintptr_t reg)
    {
        return r32(ccu4::slice(slice, reg));
    }

    void ccu4_clock_init()
    {
        // arch_clock_now MUST NOT run before this: a TIMER read of the gated CCU40 BusFaults.
        r32(scu::CLKSET) = scu::CLKSET_CCUCEN;
        r32(scu::CCUCLKCR) &= ~scu::CCUCLKCR_CCUDIV;    // fCCU = fSYS
        r32(scu::CGATCLR0) = scu::CCU40_GATE_BIT;
        r32(scu::PRCLR0) = scu::CCU40_RESET_BIT;
        r32(scu::SLEEPCR) |= scu::SLEEPCR_CCUCR;

        // Without SPRB the slice clock never runs and every TIMER stays 0.
        r32(ccu4::GIDLC) = ccu4::GIDLC_SPRB | ccu4::GIDLC_CLEAR_ALL;

        for (unsigned s = 0; s < 4; s++)
        {
            cc4(s, ccu4::slice_off::TC) = 0;
            cc4(s, ccu4::slice_off::PSC) = 0;                  // the linked slices ignore PSC
            cc4(s, ccu4::slice_off::PRS) = ccu4::PERIOD_MAX;   // 0xFFFF carries into the next slice
        }
        // CC41..CC43 count the overflow of the slice below; CC40 (the 16 LSBs) must keep TCE=0
        // (RM 23.2.9).
        cc4(0, ccu4::slice_off::CMC) = 0;
        cc4(1, ccu4::slice_off::CMC) = ccu4::CMC_TCE;
        cc4(2, ccu4::slice_off::CMC) = ccu4::CMC_TCE;
        cc4(3, ccu4::slice_off::CMC) = ccu4::CMC_TCE;

        r32(ccu4::GCSS) = ccu4::GCSS_SHADOW_ALL; // transfer PRS -> PR for every slice

        for (unsigned s = 0; s < 4; s++)
        {
            cc4(s, ccu4::slice_off::TCSET) = ccu4::TCSET_TRBS;
        }
    }

    // Coherent 64-bit read of CC40..CC43. The top three slices are read, then the low one, and
    // retried while any upper slice changed across the low read: a carry crossing ANY boundary
    // flips one of the re-verified words, so the snapshot cannot straddle a wrap. Needs no IRQ
    // save.
    uint64_t ccu4_ticks()
    {
        uint32_t s3;
        uint32_t s2;
        uint32_t s1;
        uint32_t lo;
        do
        {
            s3 = cc4(3, ccu4::slice_off::TIMER) & 0xFFFFu;
            s2 = cc4(2, ccu4::slice_off::TIMER) & 0xFFFFu;
            s1 = cc4(1, ccu4::slice_off::TIMER) & 0xFFFFu;
            lo = cc4(0, ccu4::slice_off::TIMER) & 0xFFFFu;
        } while ((cc4(1, ccu4::slice_off::TIMER) & 0xFFFFu) != s1
                 or (cc4(2, ccu4::slice_off::TIMER) & 0xFFFFu) != s2
                 or (cc4(3, ccu4::slice_off::TIMER) & 0xFFFFu) != s3);
        return (static_cast<uint64_t>(s3) << 48)
               | (static_cast<uint64_t>(s2) << 32)
               | (static_cast<uint64_t>(s1) << 16)
               | lo;
    }

    // Written ONLY at a rate edge: init() in arch_init and reprice() in arch_cpu_clock_set. The
    // rate is fCCU = fSYS = SystemCoreClock.
    kickos::arch_clk_anchor g_clk;

    // Privileged-write allowlist for KOS_SYS_PERIPH_REG_WRITE, keyed on the EXACT register
    // address, never on a block or a range.
    //
    // FDR, BRG and CCR are Write = PV with no U (RM Table 18-20): an unprivileged store inside a
    // granted channel window is discarded with no fault (measured, pvprobe).
    //
    // The board's console channel carries a CCR entry ONLY (the console driver's TBIEN): the kernel
    // owns that channel's baud (usic_uart.cc), which cpu_clock_set's retune veto assumes. An
    // absent entry is a refusal.
    struct PrivWriteReg
    {
        uintptr_t base;
        uintptr_t offset;
        uint32_t mask; // the only bits this entry may set; see the grants below
    };

    namespace ru = kickos::xmc::reg::usic;

    // Per-entry value masks. The store is one whole 32-bit word, so without a mask an entry hands
    // back every bit of a register the bus withholds entirely. A value with a bit outside its
    // entry's mask is REFUSED (-KOS_EINVAL): the seam never masks and never read-modify-writes.
    //
    // CCR: MODE[3:0], RIEN and AIEN (the receive interrupt enables the SSC engine arms last). WITHHELD:
    // HPCEN, PM, RSIEN, DLIEN, TSIEN, TBIEN, BRGIEN and the read-only bits.
    constexpr uint32_t CCR_GRANT = ru::CCR_MODE_MASK | ru::CCR_RIEN | ru::CCR_AIEN;
    // The console channel's holder additionally needs TBIEN. BRGIEN stays WITHHELD: the baud
    // generator clocks it, so it free-runs with the driver doing nothing.
    constexpr uint32_t CCR_CONSOLE_GRANT = CCR_GRANT | ru::CCR_TBIEN;
    // FDR: STEP and DM are the whole divider setting. WITHHELD: RESULT (driven by the divider),
    // the read-only bits, and [31:30], which must be written 0.
    constexpr uint32_t FDR_GRANT = ru::FDR_STEP_MASK | ru::FDR_DM_MASK;
    // BRG: every writable field, so this mask is near-meaningless as an isolation bound.
    constexpr uint32_t BRG_GRANT = ~ru::BRG_RESERVED_MASK;

    // A field-mask edit in regs/usic.h cannot silently widen what the seam hands an unprivileged
    // caller.
    static_assert(CCR_GRANT == 0x0000C00Fu, "CCR grant is MODE[3:0]|RIEN|AIEN");
    static_assert(CCR_CONSOLE_GRANT == 0x0000E00Fu, "console CCR grant is MODE[3:0]|TBIEN|RIEN|AIEN");
    static_assert(FDR_GRANT == 0x0000C3FFu, "FDR grant is STEP[9:0]|DM[15:14]");
    static_assert(BRG_GRANT == 0xF3FF7FDBu, "BRG grant is every writable BRG field");

    // The grant of one privileged register of the chip file's, 0 for none.
    constexpr uint32_t priv_grant(uintptr_t base, uintptr_t offset)
    {
        if (base == KICKOS_BOARD_CONSOLE_BASE)
        {
            if (offset == ru::off::CCR)
            {
                return CCR_CONSOLE_GRANT;
            }
            return 0;
        }
        if (offset == ru::off::FDR)
        {
            return FDR_GRANT;
        }
        if (offset == ru::off::BRG)
        {
            return BRG_GRANT;
        }
        if (offset == ru::off::CCR)
        {
            return CCR_GRANT;
        }
        return 0;
    }

    constexpr size_t PRIV_REGISTER_COUNT =
        sizeof(kickos::chip::priv_registers) / sizeof(kickos::chip::priv_registers[0]);

    struct PrivWriteTable
    {
        PrivWriteReg rows[PRIV_REGISTER_COUNT];
        size_t count;
    };

    constexpr PrivWriteTable priv_write_table()
    {
        PrivWriteTable table{};
        for (uintptr_t const(&reg)[2] : kickos::chip::priv_registers)
        {
            uint32_t const mask = priv_grant(reg[0], reg[1]);
            if (mask != 0u)
            {
                table.rows[table.count] = {reg[0], reg[1], mask};
                table.count = table.count + 1u;
            }
        }
        return table;
    }

    constexpr PrivWriteTable PRIV_WRITE_REGS = priv_write_table();

    constexpr bool every_priv_register_granted()
    {
        for (uintptr_t const(&reg)[2] : kickos::chip::priv_registers)
        {
            if (reg[0] != KICKOS_BOARD_CONSOLE_BASE and priv_grant(reg[0], reg[1]) == 0u)
            {
                return false;
            }
        }
        return true;
    }

    constexpr bool every_priv_register_in_a_module()
    {
        for (uintptr_t const(&reg)[2] : kickos::chip::priv_registers)
        {
            if (kickos::xmc::usic::module_of(reg[0]).bit == 0u)
            {
                return false;
            }
        }
        return true;
    }

    // A privileged register the chip file adds needs its grant here.
    static_assert(every_priv_register_granted(), "a privileged register of the chip file has no grant");
    static_assert(PRIV_WRITE_REGS.count == PRIV_REGISTER_COUNT - 2u,
                  "the console channel keeps its CCR alone");
    static_assert(every_priv_register_in_a_module(),
                  "arch_periph_reg_write reads the gate of a USIC module alone");

    // --- ETH0: what the board file wires it to ----------------------------------

    constexpr bool same_name(char const* a, char const* b)
    {
        while (*a != '\0' and *a == *b)
        {
            a++;
            b++;
        }
        return *a == *b;
    }

    struct Eth0Wiring
    {
        bool wired;
        uint32_t con; // ETH0_CON
    };

    constexpr Eth0Wiring eth0_wiring()
    {
        namespace board = kickos::xmc::board;
        for (uint32_t i = 0; i < board::device_count; i++)
        {
            board::device const& row = board::devices[i];
            if (not same_name(row.device, "/raw/eth0"))
            {
                continue;
            }
            Eth0Wiring wiring = {true, 0u};
            for (uint32_t k = 0; k < row.pin_count; k++)
            {
                if (row.pins[k].input_select != board::INPUT_SELECT_NONE)
                {
                    wiring.con |= row.pins[k].input_select;
                }
            }
            for (uint32_t k = 0; k < board::eth_port_count; k++)
            {
                board::eth_port const& port = board::eth_ports[k];
                if (same_name(port.name, row.name) and port.mode == board::phy_mode::rmii)
                {
                    wiring.con |= scu::ETH0_CON_INFSEL_RMII;
                }
            }
            return wiring;
        }
        return {false, 0u};
    }

    constexpr Eth0Wiring ETH0_WIRING = eth0_wiring();

    // From a block in reset, as arch_periph_disable leaves it: ETH0_CON takes a store there alone (RM 15.2.7.1). One
    // that is out already keeps what it holds.
    int eth0_enable()
    {
        if (not ETH0_WIRING.wired)
        {
            return -KOS_ENOTSUP;
        }
        bool const in_reset = (r32(scu::PRSTAT2) & scu::ETH0_GATE_BIT) != 0u;
        if (in_reset)
        {
            r32(scu::ETH0_CON) = ETH0_WIRING.con;
        }
        r32(scu::CLKSET) = scu::CLKSET_ETH0CEN;
        r32(scu::SLEEPCR) |= scu::SLEEPCR_ETH0CR;
        r32(scu::CGATCLR2) = scu::ETH0_GATE_BIT;
        if (in_reset)
        {
            r32(scu::PRCLR2) = scu::ETH0_GATE_BIT;
        }
        return 0;
    }

    constexpr uint32_t led_omr(bool level)
    {
        if (level)
        {
            return 1u << KICKOS_BOARD_LED_BIT;
        }
        return 1u << (KICKOS_BOARD_LED_BIT + rp::OMR_RESET_SHIFT);
    }

    constexpr bool LED_LIT = KICKOS_BOARD_LED_ACTIVE_LOW == 0;
}

extern "C"
{

void arch_init(void)
{
    // The clock FIRST: the baud follows the live fPERIPH and SysTick derives from fCPU.
    SystemCoreClock = clocktree::bring_up();
    ccu4_clock_init();
    g_clk.init(SystemCoreClock);
    kickos_xmc_usic_init();
    kickos_armv7m_init();
}

// Must stay a pure read: deriving the rate here would reprice all elapsed history.
uint64_t arch_clock_now(void)
{
    return g_clk.ns_from(ccu4_ticks());
}

// Retunes fSYS among the locked-PLL points via the K2DIV staircase, folds the re-anchor into the
// rate edge and returns the LANDED Hz. fCCU and fPERIPH both follow SystemCoreClock, so the
// CCU40 clock AND the USIC baud move.
uint64_t arch_cpu_clock_set(uint32_t target)
{
    uint32_t const previous = SystemCoreClock;
    uint32_t want_hz;
    uint32_t want_k2;
    uint32_t want_ws;
    switch (static_cast<kos_pstate_t>(target))
    {
    case KOS_PSTATE_MAX:
    {
        want_hz = 144000000u; want_k2 = 2u; want_ws = 4u; // fPERIPH 72 MHz
        break;
    }
    case KOS_PSTATE_MID:
    {
        want_hz = 96000000u; want_k2 = 3u; want_ws = 3u;  // fPERIPH 48 MHz
        break;
    }
    default: // KOS_PSTATE_LOW
    {
        want_hz = 48000000u; want_k2 = 6u; want_ws = 2u;  // fPERIPH 24 MHz
        break;
    }
    }
    if (want_hz == previous)
    {
        return previous;
    }
    // Only BETWEEN the known locked-PLL points: a boot that fell back to fOFI is left untouched,
    // a K2DIV staircase off a bypassed PLL being invalid.
    uint32_t cur_k2;
    if (previous == 144000000u) { cur_k2 = 2u; }
    else if (previous == 96000000u) { cur_k2 = 3u; }
    else if (previous == 48000000u) { cur_k2 = 6u; }
    else { return previous; }

    // Capture AT the edge: history is priced at the OLD rate before it moves.
    uint64_t const t0 = ccu4_ticks();
    uint64_t const ns0 = g_clk.ns_from(t0);

    if (want_hz > previous)
    {
        // Wait-states BEFORE the frequency climbs; every intermediate point is <= want_hz, so
        // want_ws covers them all.
        clocktree::set_flash_ws(want_ws);
        clocktree::pll_k2div_staircase(cur_k2, want_k2);
    }
    else
    {
        // Frequency first, then relax the wait-states: the old ones are safe across the descent.
        clocktree::pll_k2div_staircase(cur_k2, want_k2);
        clocktree::set_flash_ws(want_ws);
    }

    SystemCoreClock = want_hz;

    // Ticks in the brief masked staircase are the only ones mispriced.
    g_clk.reprice(t0, ns0, want_hz);
    return want_hz;
}

// A USIC channel's fPERIPH, and ETH0's fSYS; any other block returns 0.
uint32_t arch_periph_clock_hz(uintptr_t base)
{
    if (kickos::xmc::usic::module_of(base).bit != 0u)
    {
        return clocktree::fperiph_hz(SystemCoreClock);
    }
    if (base == mmap::ETH0_BASE)
    {
        return SystemCoreClock;
    }
    return 0;
}

// Releases the module gate and reset of ETH0 or of a USIC channel the caller holds, the console's refused.
// A sibling of the console shares its module, already released at boot, and the release repeats
// harmlessly.
int arch_periph_enable(uintptr_t base)
{
    if (base == KICKOS_BOARD_CONSOLE_BASE)
    {
        return -KOS_EBUSY;
    }
    // Nothing to gate: gpioblink drives them with no enable.
    if (base == mmap::PORT0_BASE or base == mmap::PORT14_BASE or base == mmap::PORT15_BASE)
    {
        return 0;
    }
    if (base == mmap::ETH0_BASE)
    {
        return eth0_enable();
    }
    kickos::xmc::usic::Module const m = kickos::xmc::usic::module_of(base);
    if (m.bit == 0u)
    {
        return -KOS_ENOTSUP;
    }
    kickos::xmc::usic::module_clock_enable(m.cgatclr, m.prclr, m.bit);
    return 0;
}

// Puts ETH0 back in reset, which stops its DMA. Its own software reset is not enough: a received frame it was sent to
// write where it reaches no memory leaves its interrupt line up, which that reset does not lower (measured). A USIC
// module stays as it is, its other channel being another task's.
int arch_periph_disable(uintptr_t base)
{
    if (base == mmap::ETH0_BASE)
    {
        r32(scu::PRSET2) = scu::ETH0_GATE_BIT;
    }
    return 0;
}

// The syscall layer has checked the caller holds the block at `base`; this decides whether that
// exact register is on the allowlist AND the value stays inside the entry's mask, so a holder of
// one channel window can never name the sibling channel's registers. USIC1 and USIC2 stay in reset
// until arch_periph_enable (RM 18.10).
int arch_periph_reg_write(uintptr_t base, uintptr_t offset, uint32_t value)
{
    for (size_t i = 0; i < PRIV_WRITE_REGS.count; i++)
    {
        PrivWriteReg const& e = PRIV_WRITE_REGS.rows[i];
        if (e.base == base and e.offset == offset)
        {
            if ((value & ~e.mask) != 0)
            {
                return -KOS_EPERM;
            }
            if (not kickos::xmc::usic::module_running(kickos::xmc::usic::module_of(base)))
            {
                return -KOS_EIO;
            }
            r32(base + offset) = value;
            return 0;
        }
    }
    return -KOS_EPERM;
}

bool arch_console_write_sync(char const* buf, size_t n)
{
    return kickos_xmc_usic_write(buf, n);
}

// The port has no per-pin alias for HWSEL or IOCR: both are read-modify-writes, safe only because
// this runs on the one core with interrupts masked.
void arch_diag_led_init(void)
{
    uintptr_t const hwsel = KICKOS_BOARD_LED_PORT_BASE + rp::off::HWSEL;
    r32(hwsel) = r32(hwsel) & ~(0x3u << (KICKOS_BOARD_LED_BIT * 2u));
    uintptr_t const iocr = KICKOS_BOARD_LED_PORT_BASE + rp::iocr_off(KICKOS_BOARD_LED_BIT);
    uint32_t const shift = rp::pc_shift(KICKOS_BOARD_LED_BIT);
    uint32_t v = r32(iocr);
    v &= ~(rp::PC_FIELD_MASK << shift);
    v |= rp::PC_OUTPUT_PP_GP << shift;
    r32(iocr) = v;
}

void arch_diag_led_set(int on)
{
    uintptr_t const omr = KICKOS_BOARD_LED_PORT_BASE + rp::off::OMR;
    if (on)
    {
        r32(omr) = led_omr(LED_LIT);
    }
    else
    {
        r32(omr) = led_omr(not LED_LIT);
    }
}

// KOS_SYS_PINMUX_SET, func encoded as pinmux.h states.
int arch_pinmux_set(uint32_t id, uint32_t func)
{
    uint32_t const port = id / KICKOS_CHIP_PORT_PINS;
    int const refused = kickos::xmc::pinmux::refusal(port, func);
    if (refused != 0)
    {
        return refused;
    }
    kickos::xmc::pinmux::write<r32>(port, id % KICKOS_CHIP_PORT_PINS, func);
    return 0;
}

KICKOS_ARCH_BITBAND_PRESENT()

void Reset_Handler(void)
{
    kickos_armv7m_ccr_init();
    kickos_armv7m_enable_fpu();
    r32(kickos::arm::SCB_VTOR) = mmap::FLASH_CACHED_BASE;

    kickos_ranges_init();
    kickos_crt_tail();
}

}
