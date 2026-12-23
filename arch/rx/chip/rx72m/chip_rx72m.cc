// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// RX72M chip backend. Register addresses/fields are from the RX72M Group User's
// Manual: Hardware (r01uh0804ej0120, Rev.1.20).
//
// Board: RX72M CPU Card with RDC-IC (RTK0EMXDE0C00000BJ), R5F572MNDDBD, 24 MHz
// main crystal (board UM r12uz0098ej0110 Table 1-1). The console is the SCI channel and the
// pins the board file names.
//
// Clock target: ICLK 240 MHz from the 24 MHz crystal via PLL (the part's max; UM sec.9,
// datasheet fPLL 120-240, ICLK max 240). PLL VCO = 24 MHz /1 x10 = 240; ICLK = /1. Above
// 120 MHz the code flash needs one wait state, so MEMWAIT is set to 1 (and read back)
// before the PLL runs, per UM sec.9.8 case (1). Peripheral clocks stay inside their
// ceilings: PCLKA = 120 (/2, max 120), PCLKB/C/D = FCLK = BCLK = 60 (/4). PCLKB = 60 MHz
// is the SCI + CMTW clock.

#include <kickos/arch/arch.h>
#include <arch_reboot_tail.h>
#include <kickos/diag.h>
#include <kickos/arch/console_poll.h>
#include "crt_tail.h"
#include "pin_guard.h"
#include <kickos/console_tx.h>
#include <kickos/io/mmio.h>
#include <kickos/sys/abi.h>

#include <stdint.h>

#include <kickos/chip_mmap.h>
#include "board_pins.h"
#include "irq.h"
#include "routing.h"
#include "regs/cgc.h"
#include "regs/flash.h"
#include "regs/icu.h"
#include "regs/mpc.h"
#include "regs/port.h"
#include "regs/sci.h"
#include "clock_bringup.h"

namespace mmap = kickos::rx::mmap;
namespace irq = kickos::rx::irq;
namespace cgc = kickos::rx::reg::cgc;
namespace flash = kickos::rx::reg::flash;
namespace icu = kickos::rx::reg::icu;
namespace mpc = kickos::rx::reg::mpc;
namespace port = kickos::rx::reg::port;
namespace sci = kickos::rx::reg::sci;
namespace clocktree = kickos::rx::clocktree;

extern "C"
{
    void kickos_rxv3_init(void);

    // CMTW input clock (PCLKB/8). Stays at the LOCO/8 nominal when arch_init cannot derive
    // the clock tree.
    uint32_t kickos_rx_timer_hz = 30000u;

    // ICLK in Hz. Stays at the LOCO nominal when arch_init cannot derive the clock tree.
    uint32_t SystemCoreClock = 240000u;
}

namespace
{
    // A console misconfiguration must degrade, never hang the boot.
    constexpr uint32_t CONSOLE_POLL_LIMIT = 1000000u;

    constexpr uint32_t CONSOLE_BAUD = 115200u;

    // The board's console channel, its module-stop bit and the peripheral clock it runs on:
    // PCLKA for SCI7 to SCI11, PCLKB for the others (UM Table 5.1 pp.232-279).
    struct sci_channel
    {
        uintptr_t mstpcr;
        uint32_t mstp_bit;
        bool pclka;
        bool abcse; // SEMR.ABCSE is reserved on SCI12 (UM Rev.1.20 sec.42.2.15 Note 2)
    };

    struct sci_row
    {
        uintptr_t base;
        sci_channel channel;
    };

    constexpr sci_row SCI_CHANNELS[] = {
        {mmap::SCI0, {cgc::MSTPCRB, cgc::MSTPB_SCI0, false, true}},
        {mmap::SCI1, {cgc::MSTPCRB, cgc::MSTPB_SCI1, false, true}},
        {mmap::SCI2, {cgc::MSTPCRB, cgc::MSTPB_SCI2, false, true}},
        {mmap::SCI3, {cgc::MSTPCRB, cgc::MSTPB_SCI3, false, true}},
        {mmap::SCI4, {cgc::MSTPCRB, cgc::MSTPB_SCI4, false, true}},
        {mmap::SCI5, {cgc::MSTPCRB, cgc::MSTPB_SCI5, false, true}},
        {mmap::SCI6, {cgc::MSTPCRB, cgc::MSTPB_SCI6, false, true}},
        {mmap::SCI7, {cgc::MSTPCRB, cgc::MSTPB_SCI7, true, true}},
        {mmap::SCI8, {cgc::MSTPCRC, cgc::MSTPC_SCI8, true, true}},
        {mmap::SCI9, {cgc::MSTPCRC, cgc::MSTPC_SCI9, true, true}},
        {mmap::SCI10, {cgc::MSTPCRC, cgc::MSTPC_SCI10, true, true}},
        {mmap::SCI11, {cgc::MSTPCRC, cgc::MSTPC_SCI11, true, true}},
        {mmap::SCI12, {cgc::MSTPCRB, cgc::MSTPB_SCI12, false, false}},
    };

    constexpr sci_channel sci_channel_of(uintptr_t base)
    {
        for (sci_row const& row : SCI_CHANNELS)
        {
            if (row.base == base)
            {
                return row.channel;
            }
        }
        return {0, 0, false, false};
    }

    uint32_t pclk_hz(bool pclka)
    {
        if (pclka)
        {
            return clocktree::pclka_hz();
        }
        return clocktree::pclkb_hz();
    }

    constexpr uintptr_t CONSOLE_BASE = KICKOS_BOARD_CONSOLE_BASE;
    constexpr sci_channel CONSOLE_CHANNEL = sci_channel_of(CONSOLE_BASE);
    static_assert(CONSOLE_CHANNEL.mstp_bit != 0u, "the board's console is not an SCI of this chip");

    namespace con
    {
        constexpr uintptr_t SMR = CONSOLE_BASE + sci::SMR_OFFSET;
        constexpr uintptr_t BRR = CONSOLE_BASE + sci::BRR_OFFSET;
        constexpr uintptr_t SCR = CONSOLE_BASE + sci::SCR_OFFSET;
        constexpr uintptr_t TDR = CONSOLE_BASE + sci::TDR_OFFSET;
        constexpr uintptr_t SSR = CONSOLE_BASE + sci::SSR_OFFSET;
        constexpr uintptr_t SCMR = CONSOLE_BASE + sci::SCMR_OFFSET;
        constexpr uintptr_t SEMR = CONSOLE_BASE + sci::SEMR_OFFSET;
        constexpr uintptr_t SNFR = CONSOLE_BASE + sci::SNFR_OFFSET;
        constexpr uintptr_t SIMR1 = CONSOLE_BASE + sci::SIMR1_OFFSET;
        constexpr uintptr_t SIMR2 = CONSOLE_BASE + sci::SIMR2_OFFSET;
        constexpr uintptr_t SIMR3 = CONSOLE_BASE + sci::SIMR3_OFFSET;
        constexpr uintptr_t SPMR = CONSOLE_BASE + sci::SPMR_OFFSET;
    }

    // The window arch_console_reclaim reports. 16 bytes is the RX MPU minimum region
    // (arch_mpu_min_region), and it stops short of SPTR at +0x1C, whose SPB2IO/SPB2DT pair
    // drives the TXD pin low while SCR.TE is 0 (UM Table 42.30 p.2212).
    constexpr uintptr_t CONSOLE_WIN_BASE = CONSOLE_BASE;
    constexpr size_t CONSOLE_WIN_SIZE = 16u;

    static_assert(con::SCR >= CONSOLE_WIN_BASE and con::SCR < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                  and con::SMR < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                  and con::BRR < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                  and con::SCMR < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                  and con::SEMR < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                  and con::SNFR < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                  and con::SIMR1 < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                  and con::SIMR2 < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                  and con::SIMR3 < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE
                  and con::SPMR < CONSOLE_WIN_BASE + CONSOLE_WIN_SIZE,
                  "arch_console_reclaim writes outside the window it reports");

    void unlock_registers(bool on)
    {
        if (on)
        {
            r16(cgc::PRCR) = cgc::PRCR_UNLOCK;
        }
        else
        {
            r16(cgc::PRCR) = cgc::PRCR_LOCK;
        }
    }

    // A PmnPFS write lands ONLY inside this bracket (UM sec.23.2.1): B0WI must be
    // cleared before PFSWE is writable, so the unlock is two writes, not one. Without
    // it the PFS write is dropped silently.
    void mpc_pfs_unlock(bool on)
    {
        if (on)
        {
            r8(mpc::PWPR) = 0x00;
            r8(mpc::PWPR) = mpc::PWPR_PFSWE;
        }
        else
        {
            r8(mpc::PWPR) = mpc::PWPR_B0WI;
        }
    }

    // 8 KB flash ROM cache (UM sec.64.7.1). A flash self-program must re-invalidate
    // (ROMCIV=1) before re-enable.
    void rom_cache_enable()
    {
        r16(flash::ROMCIV) = flash::ROMCIV_ROMCIV;
        for (uint32_t i = 0; i < clocktree::CLOCK_POLL_LIMIT; i++)
        {
            if ((r16(flash::ROMCIV) & flash::ROMCIV_ROMCIV) == 0)
            {
                break;
            }
        }
        r16(flash::ROMCE) = flash::ROMCE_ROMCEN;
    }

    constexpr uint32_t TXD_PORT = port::port_of(KICKOS_BOARD_CONSOLE_TXD_BIT);
    constexpr uint32_t RXD_PORT = port::port_of(KICKOS_BOARD_CONSOLE_RXD_BIT);
    constexpr uint8_t TXD_MASK = port::mask_of(KICKOS_BOARD_CONSOLE_TXD_BIT);
    constexpr uint8_t RXD_MASK = port::mask_of(KICKOS_BOARD_CONSOLE_RXD_BIT);

    void console_sci_init()
    {
        // Pin mux (UM sec.23.4.1 procedure). PSEL is only writable while the pin's PMR bit
        // is 0, which it is at reset. Without the PMR step the pins stay GPIO.
        mpc_pfs_unlock(true);
        r8(mpc::pfs(TXD_PORT, KICKOS_BOARD_CONSOLE_TXD_BIT % 8u)) = KICKOS_BOARD_CONSOLE_TXD_SELECT;
        r8(mpc::pfs(RXD_PORT, KICKOS_BOARD_CONSOLE_RXD_BIT % 8u)) = KICKOS_BOARD_CONSOLE_RXD_SELECT;
        mpc_pfs_unlock(false);
        if constexpr (TXD_PORT == RXD_PORT)
        {
            r8(port::pmr(TXD_PORT)) |= TXD_MASK | RXD_MASK;
        }
        else
        {
            r8(port::pmr(TXD_PORT)) |= TXD_MASK;
            r8(port::pmr(RXD_PORT)) |= RXD_MASK;
        }

        // SMR, SCMR, SEMR and BRR are all writable only with TE and RE both 0
        // (UM sec.42.2.9/12/13/15 notes).
        r8(con::SCR) = 0;
        r8(con::SCMR) = sci::SCMR_UART;

        // The divisor comes from the LIVE clock tree, which a fallback moves to the HOCO. A
        // tree pclkb_hz() cannot describe, or no divisor within tolerance (the LOCO), leaves the
        // reset divisor alone.
        sci::BaudSetting bs;
        if (sci::baud_select(pclk_hz(CONSOLE_CHANNEL.pclka), CONSOLE_BAUD, CONSOLE_CHANNEL.abcse,
                             &bs))
        {
            r8(con::SMR) = bs.cks; // async, 8 data bits, no parity, one stop bit
            r8(con::SEMR) = bs.semr;
            r8(con::BRR) = bs.brr;
        }
        // Volatile so -Os keeps the wait. The hardware itself holds TXD high for one frame
        // after TE goes 1 (UM Fig.42.13 p.2234).
        for (volatile uint32_t d = 0; d < 10000u;)
        {
            d = d + 1;
        }
        // TIE stays off here: "a TXI interrupt request is not generated by ... setting the
        // SCR.TIE bit to 1 while the setting of the SCR.TE bit is 1" (UM sec.42.12.2(1)
        // p.2308), so the pass that arms TIE must also write the first byte or nothing ever
        // fires. The ring's idle -> busy prime does both.
        r8(con::SCR) = sci::SCR_TE;
    }

    int rx_tx_slot_free(void) { return (r8(con::SSR) & sci::SSR_TDRE) != 0; }
    void rx_tx_push(uint8_t b) { r8(con::TDR) = b; }
    void rx_tx_irq_enable(void) { r8(con::SCR) = static_cast<uint8_t>(r8(con::SCR) | sci::SCR_TIE); }
    void rx_tx_irq_disable(void) { r8(con::SCR) = static_cast<uint8_t>(r8(con::SCR) & ~sci::SCR_TIE); }
    console_tx_backend const rx_console_backend = {
        rx_tx_slot_free, rx_tx_push, rx_tx_irq_enable, rx_tx_irq_disable,
        &kickos_console_tx_storage};

    // One row per group, indexed by the group_index of the logical-line arithmetic in
    // <kickos/arch/rx_group.h>. The ORDER IS THE ABI: it fixes TEI6 = 268 and ERI6 = 269
    // (group 0 = GROUPBL0, bits 12 and 13), so inserting a row renumbers every line above.
    struct group_desc
    {
        uintptr_t status; // GRPxxx, read-only
        uintptr_t enable; // GENxxx
        int vector;       // the group's own ICU vector
    };
    constexpr group_desc GROUPS[] = {
        {icu::GRPBL0, icu::GENBL0, icu::GROUPBL0_VECTOR},
        {icu::GRPBL1, icu::GENBL1, icu::GROUPBL1_VECTOR},
        {icu::GRPBL2, icu::GENBL2, icu::GROUPBL2_VECTOR},
        {icu::GRPAL0, icu::GENAL0, icu::GROUPAL0_VECTOR},
        {icu::GRPAL1, icu::GENAL1, icu::GROUPAL1_VECTOR},
    };
    constexpr unsigned GROUP_COUNT = sizeof(GROUPS) / sizeof(GROUPS[0]);
    // The chip file's kernel-owned lines for these vectors are what keeps them unclaimable.
    static_assert(icu::GROUPBL0_VECTOR == irq::ICU_GROUPBL0
                      and icu::GROUPBL1_VECTOR == irq::ICU_GROUPBL1
                      and icu::GROUPBL2_VECTOR == irq::ICU_GROUPBL2
                      and icu::GROUPAL0_VECTOR == irq::ICU_GROUPAL0
                      and icu::GROUPAL1_VECTOR == irq::ICU_GROUPAL1
                      and icu::GROUPBE0_VECTOR == irq::ICU_GROUPBE0,
                  "a group vector is not the line the chip file gives the kernel");
    static_assert(kickos::rxv3::GROUP_LINE_STRIDE == 32,
                  "a group register holds exactly 32 sources (ISj/ENj, j = 0..31)");
}

extern "C"
{

void arch_init(void)
{
    unlock_registers(true);
    // The landed tree is read back below, not assumed here.
    clocktree::bring_up();
    r32(cgc::MSTPCRA) &= ~(cgc::MSTPA_CMTW0 | cgc::MSTPA_CMTW1);
    r32(CONSOLE_CHANNEL.mstpcr) &= ~CONSOLE_CHANNEL.mstp_bit;
    unlock_registers(false);

    rom_cache_enable(); // MEMWAIT set above; ROM cache is not PRCR-gated

    // Read back: a bring-up that degraded to the HOCO or the LOCO prices ticks and baud at the
    // rate it landed on. An undescribable tree leaves both at their reset nominals, not zero.
    uint32_t const iclk = clocktree::iclk_hz();
    if (iclk != 0u)
    {
        SystemCoreClock = iclk;
    }
    uint32_t const pclkb = clocktree::pclkb_hz();
    if (pclkb != 0u)
    {
        kickos_rx_timer_hz = pclkb / 8u; // CMTW input is PCLKB/8
    }

    console_sci_init();

    // CMWI0, vector 30. The CMTW's own CMWIE is set per arm (arch_timer_arm).
    r8(icu::IPR006) = 4; // IPL_DEVICE (< IPL_LOCK)
    r8(icu::IER03) |= icu::IER03_CMWI0;
    // CMWI1, vector 31: the clock's wrap.
    r8(icu::IPR007) = 4;
    r8(icu::IER03) |= icu::IER03_CMWI1;

    kickos_rxv3_init();
}

// A level source's IR follows the request and may not be written (UM sec.15.2.1 Note 1).
int kickos_rx_line_level(int line)
{
    if (line >= icu::IRQ0_VECTOR and line <= icu::IRQ15_VECTOR)
    {
        uint8_t const irqcr = r8(icu::IRQCR0 + static_cast<unsigned>(line - icu::IRQ0_VECTOR));
        if ((irqcr & icu::IRQCR_IRQMD_MASK) == 0u)
        {
            return 1;
        }
        return 0;
    }
    if (line == icu::USBR0_VECTOR or line == icu::DMAC74I_VECTOR)
    {
        return 1;
    }
    return 0;
}

// Arms or disarms ONE group source and, with the first or last one, the group vector.
// The vector is armed lazily: arming every group vector at init leaves a first-level ISR
// reachable with the status word zero, which on a LEVEL input is a silent storm.
// GENxxx is the only record of which sources are armed; there is no shadow count.
//
// Both orderings follow UM sec.15.7.1/15.7.2 p.545: ENj before IERm.IENj when arming,
// IERm.IENj before ENj when disarming.
void kickos_rx_group_arm(int line, int on)
{
    unsigned const slot = static_cast<unsigned>(line - kickos::rxv3::GROUP_LINE_BASE);
    unsigned const g = slot / static_cast<unsigned>(kickos::rxv3::GROUP_LINE_STRIDE);
    unsigned const bit = slot % static_cast<unsigned>(kickos::rxv3::GROUP_LINE_STRIDE);
    if (g >= GROUP_COUNT)
    {
        return; // no such group on this chip: the line can never fire, so never arm it
    }
    // Self-bracketed like the core's icu_ier_set: GENxxx packs 32 sources into one word,
    // so this RMW must be atomic against a device ISR masking a sibling source in the
    // same group, whatever the caller holds.
    arch_irq_state_t const s = arch_irq_save();
    uint32_t const en = r32(GROUPS[g].enable);
    uint32_t const mask = 1u << bit;
    if (on != 0)
    {
        r32(GROUPS[g].enable) = en | mask;
        if (en == 0u)
        {
            kickos_rx_icu_line_arm(GROUPS[g].vector, 1);
        }
    }
    else
    {
        uint32_t const next = en & ~mask;
        if (next == 0u)
        {
            kickos_rx_icu_line_arm(GROUPS[g].vector, 0);
        }
        r32(GROUPS[g].enable) = next;
    }
    arch_irq_restore(s);
}

// The device demux, in ISR context. Only the level group vectors route here; every line from
// 32 up has its own INTB slot. One group assertion can carry several ISj bits (UM sec.15.5.4
// Fig.15.17 p.542).
//
// The status word must be SNAPSHOTTED before the first post: kickos_isr_irq runs
// irq_event_isr, which masks the source at GENxxx.ENj, and clearing ENj also clears that
// source's ISj (UM sec.15.2.24(3) p.504), so re-reading GRPxxx between posts loses the
// sources not yet dispatched.
//
// For a level source the IR flag must not be written at all (UM sec.15.2.1(2) p.480): it
// goes down on its own once the driver clears the peripheral flag or the mask clears ENj.
void kickos_rx_dev_dispatch(void)
{
    for (unsigned g = 0; g < GROUP_COUNT; g++)
    {
        uint32_t const status = r32(GROUPS[g].status);
        if (status == 0u)
        {
            continue;
        }
        for (unsigned bit = 0; bit < 32u; bit++)
        {
            if ((status & (1u << bit)) == 0u)
            {
                continue;
            }
            kickos_isr_irq(kickos::rxv3::GROUP_LINE_BASE
                           + static_cast<int>(g * 32u + bit));
        }
    }
}

// An SCI's clock, PCLKA or PCLKB, READ OUT OF THE LIVE TREE on every call rather than cached
// from arch_init.
//
// The SYSTEM block this reads is kernel-reserved (arch_reserved_blocks), so the holder of
// an SCI window has no way to read the select itself. A block this chip does not model
// returns 0, which the contract makes the caller refuse on rather than guess.
//
// This definition MUST stay in this TU. arch_init lives here and the kernel references
// it, so the member is always anchored; an RX link relies on that anchor alone, so a
// dedicated TU nothing else references would let the arch/common fallback answer 0 and
// still link cleanly.
uint32_t arch_periph_clock_hz(uintptr_t base)
{
    sci_channel const sci = sci_channel_of(base);
    if (sci.mstp_bit != 0u)
    {
        return pclk_hz(sci.pclka);
    }
    // RIICa is on PCLKB too (UM sec.43 preamble, "PCLK" there being PCLKB).
    if (base == mmap::RIIC0 or base == mmap::RIIC1 or base == mmap::RIIC2)
    {
        return clocktree::pclkb_hz();
    }
    return 0;
}

// The module stop bit of a RIIC channel (UM sec.11.2.3, sec.11.2.4). False for any other base.
static bool riic_stop_bit(uintptr_t base, uintptr_t* reg, uint32_t* bit)
{
    if (base == mmap::RIIC0)
    {
        *reg = cgc::MSTPCRB;
        *bit = cgc::MSTPB_RIIC0;
        return true;
    }
    if (base == mmap::RIIC1)
    {
        *reg = cgc::MSTPCRB;
        *bit = cgc::MSTPB_RIIC1;
        return true;
    }
    if (base == mmap::RIIC2)
    {
        *reg = cgc::MSTPCRC;
        *bit = cgc::MSTPC_RIIC2;
        return true;
    }
    return false;
}

// Ungate a block for the unprivileged thread that already holds its window (arch.h). A RIIC
// channel comes out of reset in module stop: its registers read back reset values and drop
// stores until MSTPCR says otherwise (UM sec.43.16.1), and MSTPCRB/MSTPCRC sit in the
// kernel-reserved SYSTEM block behind PRCR.PRC1, out of the window holder's reach.
//
// arch_init releases the console and timer blocks, and this seam answers for neither:
// answering would let a grant holder gate a block the kernel is using.
//
// Same must-stay-in-this-TU rule as arch_periph_clock_hz above.
int arch_periph_enable(uintptr_t base)
{
    uintptr_t reg = 0;
    uint32_t bit = 0;

    if (base == CONSOLE_BASE)
    {
        return -KOS_EBUSY;
    }
    // Nothing to gate: rxdrv drives it with no enable.
    if (base == mmap::PORT)
    {
        return 0;
    }
    if (riic_stop_bit(base, &reg, &bit))
    {
    }
    else if (sci_channel_of(base).mstp_bit != 0u)
    {
        reg = sci_channel_of(base).mstpcr;
        bit = sci_channel_of(base).mstp_bit;
    }
    else
    {
        return -KOS_ENOTSUP;
    }

    if (not clocktree::module_start(reg, bit))
    {
        return -KOS_EIO;
    }
    return 0;
}

// Module stop is this chip's one gate on a block, and it stops the block as well: its registers
// keep their values and take no access (UM sec.11.4). UM sec.11.7.3 asks that the block's
// interrupt requests be disabled first, which a closing driver does and a dying one cannot.
//
// Same must-stay-in-this-TU rule as arch_periph_clock_hz above.
int arch_periph_disable(uintptr_t base)
{
    uintptr_t reg = 0;
    uint32_t bit = 0;

    if (base == CONSOLE_BASE)
    {
        return -KOS_EBUSY;
    }
    if (riic_stop_bit(base, &reg, &bit))
    {
        clocktree::module_stop(reg, bit);
        return 0;
    }
    // The SCI channels keep their clock, and the port has none.
    if (sci_channel_of(base).mstp_bit != 0u or base == mmap::PORT)
    {
        return 0;
    }
    return -KOS_ENOTSUP;
}

bool arch_console_write_sync(char const* buf, size_t n)
{
    return kickos::console_poll::write<rx_tx_slot_free, rx_tx_push>(buf, n);
}

// Block until the shift register is idle, not merely the holding register: SSR.TEND is set
// only when a character's tail-end bit goes out with TDR not reloaded, and clearing SCR.TE
// also sets it (UM sec.42.2.11 p.2171).
void arch_console_flush_sync(void)
{
    (void)clocktree::poll_flag(con::SSR, sci::SSR_TEND, CONSOLE_POLL_LIMIT);
}

console_tx_backend const* arch_console_tx_backend(int* irq_line)
{
    *irq_line = KICKOS_BOARD_CONSOLE_LINE_TXI;
    return &rx_console_backend;
}

void arch_console_reclaim_window(uintptr_t* base, size_t* size)
{
    *base = CONSOLE_WIN_BASE;
    *size = CONSOLE_WIN_SIZE;
}

// Panic-path reclaim: force the console SCI back to a polled-ready 8N1 TX channel after a driver may
// have garbled every writable register in its granted window. Must be re-entrant from a
// nested fault, so it is straight-line ABSOLUTE stores only, never a read-modify-write.
// SCR.CKE = 1x points the transfer clock at the unwired SCK pin and starves the shifter
// (UM sec.42.2.10 p.2167 Note 2); both SCR stores here put CKE back to 00b.
void arch_console_reclaim(void)
{
    // SMR, SCMR, SEMR, BRR, SNFR, SIMR1 and SPMR are writable ONLY with TE and RE both 0
    // (notes on UM sec.42.2.9/.12/.13/.15/.16/.17/.21), so nothing below lands unless this
    // store comes first.
    r8(con::SCR) = 0;

    // Ahead of SMR, because SMIF picks SMR's field layout.
    r8(con::SCMR) = sci::SCMR_UART;

    // IICM = 0 leaves simple I2C mode, in which the TXD/SSDA/SMOSI pin frames I2C data
    // rather than an async character (UM sec.42.2.17 p.2199); IICDL = 0.
    r8(con::SIMR1) = 0;
    r8(con::SIMR2) = 0; // I2C interrupt mode, clock synchronization, ACK transmission data

    // IICSDAS = 00b restores serial data output on the pin: 10b PINS IT LOW and 11b puts it
    // in high impedance (UM sec.42.2.19 p.2201).
    r8(con::SIMR3) = 0;

    // CTSE set gates every byte on a CTS input this board does not wire (UM sec.42.2.21
    // p.2204). SSE, MSS, CKPOL and CKPH = 0 leave simple SPI mode.
    r8(con::SPMR) = 0;

    // NFCS = 000b, the asynchronous-mode setting (UM sec.42.2.16 p.2198).
    r8(con::SNFR) = 0;

    // Priced off the LIVE clock tree, NOT folded to a 60 MHz constant: a bring-up can land on
    // the HOCO or the LOCO.
    sci::BaudSetting bs;
    if (not sci::baud_select(pclk_hz(CONSOLE_CHANNEL.pclka), CONSOLE_BAUD, CONSOLE_CHANNEL.abcse,
                             &bs))
    {
        // A clock tree baud_select cannot price gets the reset triple.
        bs.cks = 0;
        bs.semr = 0;
        bs.brr = sci::BRR_RESET;
    }
    r8(con::SMR) = bs.cks;   // CM 0 async, CHR 0 for 8 bits with SCMR.CHR1, PE/PM/STOP/MP 0
    r8(con::SEMR) = bs.semr; // NFEN, RXDESEL, ACS0 and BRME all 0
    r8(con::BRR) = bs.brr;

    // TX only, TIE off, and LAST.
    r8(con::SCR) = sci::SCR_TE;
}

// Covers BOTH mux stages an RX pin passes, MPC PmnPFS.PSEL and PORTm.PMR. Mediating PMR
// alone would leave the kernel-owned refusal bypassable: PSEL can re-point a pin already at
// PMR=1 (the console pins are) at a different module without PMR ever being written. func
// packs both stages (reg::mpc::PINMUX_*).
int arch_pinmux_set(uint32_t id, uint32_t func)
{
    uint32_t const p = port::port_of(id);
    uint32_t const pin = port::pin_of(id);
    if (p > port::PORT_INDEX_MAX)
    {
        return -KOS_EINVAL;
    }
    if ((func & mpc::PINMUX_RESERVED) != 0u)
    {
        return -KOS_EINVAL;
    }
    if (kickos::board_pin_kernel_owned(id))
    {
        return -KOS_EBUSY;
    }
    uintptr_t const pmr = port::pmr(p);
    uint8_t const bit = static_cast<uint8_t>(1u << pin);
    if ((func & mpc::PINMUX_PFS_EN) != 0u)
    {
        // PSEL may only change while this pin's PMR bit is 0, else the pin emits an
        // unexpected edge (UM sec.23.4.2 (1)). Clearing it first is step 1 of sec.23.4.1.
        r8(pmr) = static_cast<uint8_t>(r8(pmr) & ~bit);
        mpc_pfs_unlock(true);
        r8(mpc::pfs(p, pin)) = static_cast<uint8_t>(func & mpc::PINMUX_PFS_MASK);
        mpc_pfs_unlock(false);
    }
    if ((func & mpc::PINMUX_PMR) != 0u)
    {
        r8(pmr) = static_cast<uint8_t>(r8(pmr) | bit);
    }
    else
    {
        r8(pmr) = static_cast<uint8_t>(r8(pmr) & ~bit);
    }
    return 0;
}

int arch_reboot(uint32_t outcome)
{
    if (outcome != KOS_SHUTDOWN_REBOOT)
    {
        return -KOS_ENOSYS;
    }
    __asm volatile("mvtipl #15" ::: "memory");
    r16(cgc::PRCR) = cgc::PRCR_UNLOCK;
    r16(cgc::SWRR) = cgc::SWRR_RESET;
    kickos::arch::reset_settle();
    kickos::arch::reboot_failed(kickos::diag::kResetNotTaken);
}

void arch_shutdown(int status)
{
    (void)status;
    __asm volatile("mvtipl #15" ::: "memory");
    while (true)
    {
        __asm volatile("wait");
    }
}

void rx_reset_handler(void)
{
    kickos_ranges_init();
    kickos_crt_tail();
}

}
