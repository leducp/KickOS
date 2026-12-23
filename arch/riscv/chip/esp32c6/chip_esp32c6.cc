// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// ESP32-C6 HP node backend: CLINT timer, UART console, interrupt routing, diagnostic LED,
// APM partition gate and its violation records. Register addresses from ESP32-C6 TRM v1.2.

#if KICKOS_AMP_OWN_IMAGE
#if KICKOS_AMP_NODE_ID == 1
#define KICKOS_C6_LP_NODE 1
#endif
#endif
#ifndef KICKOS_C6_LP_NODE
#define KICKOS_C6_LP_NODE 0
#endif

#if !KICKOS_C6_LP_NODE

#if KICKOS_AMP_OWN_IMAGE && !defined(KICKOS_AMP_CONSOLE_UART)
#error "KICKOS_AMP_CONSOLES must give the ESP32-C6 HP node a UART: it drives its board's console"
#endif

#include <kickos/arch/arch.h>
#include <arch_reboot_tail.h>
#include <kickos/diag.h>
#include "clint_rv32.h"
#include "crt_tail.h"
#include "pin_guard.h"
#include <amp_partition.ld.h>
#include <kickos/arch/amp_shared.h>
#include <kickos/arch/rv_trap_ids.h>
#include <kickos/config/limits.h> // KICKOS_POLL_SPIN_MAX
#include <kickos/console_tx.h>
#include <kickos/io/mmio.h>
#include <kickos/kernel.h>
#include <kickos/sys/abi.h> // KOS_E* taxonomy (arch_pinmux_set)
#include <kickos/sys/atomic.h>

#include <stdint.h>

#include <kickos/chip_mmap.h>
#include "apm_record.h"
#include "apm_rows.h"
#include "board_pins.h"
#include "irq.h"
#include "clock_bringup.h"
#include "mtime_conv.h"
#include "regs/apm.h"
#include "regs/clint.h"
#include "regs/uart.h"
#include "esp_uart_console.h"
#include "regs/wdt.h"
#include "regs/intmtx.h"
#include "regs/intpri.h"
#include "regs/plic.h"
#include "regs/pmu.h"
#include "led_rmt.h"
#include "rmt_clock.h"
#include "regs/pcr.h"
#include "regs/timg.h"
#include "regs/gpio.h"
#include "regs/io_mux.h"
#include "regs/cache.h"
#include "flash_mmu.h"
#include "uart_routes.h"

namespace mmap = kickos::esp32c6::mmap;
namespace reg = kickos::esp32c6::reg;
namespace irq = kickos::esp32c6::irq;

namespace kickos::espuart::con
{
    constexpr uintptr_t FSM_STATUS = BASE + reg::uart::OFF_FSM_STATUS;
    constexpr uintptr_t SWFC_CONF0 = BASE + reg::uart::OFF_SWFC_CONF0;
    constexpr uintptr_t IDLE_CONF = BASE + reg::uart::OFF_IDLE_CONF;
    constexpr uintptr_t RS485_CONF = BASE + reg::uart::OFF_RS485_CONF;
    constexpr uintptr_t CLK_CONF = BASE + reg::uart::OFF_CLK_CONF;
    constexpr uintptr_t REG_UPDATE = BASE + reg::uart::OFF_REG_UPDATE;
}
namespace con = kickos::espuart::con;

extern "C"
{
    void kickos_rv32_init(void);
    extern volatile uint32_t* g_clint_msip;

    extern uint32_t _sidata, _sdata, _edata, _sbss, _ebss;
#if !KICKOS_HAVE_MPU && !KICKOS_AMP_OWN_IMAGE && defined(KICKOS_WITNESS_TXIDLE) && KICKOS_WITNESS_TXIDLE
    void kickos_c6_txidle_probe(void);
#endif
#if KICKOS_AMP_OWN_IMAGE
    extern uint8_t kickos_c6_amp_lp_stub_start[];
    extern uint8_t kickos_c6_amp_lp_stub_end[];
    extern kickos::Atomic<uint32_t, kickos::Order::RELAXED> kickos_c6_amp_rtc_hz;
#endif

    // CPU_CLK, read off PCR before the constructors run (mtime_conv.h).
    uint32_t SystemCoreClock = 0;

    extern unsigned char __kickos_esp32_flash_text_start[];
    extern unsigned char __kickos_esp32_flash_text_end[];
    extern unsigned char __kickos_esp32_flash_text_load[];
}

namespace
{
    // Each UART's bus clock and reset, its function clock, its interrupt-matrix map and its GPIO
    // matrix signals (TRM Registers 8.1-8.5 pp.320-323, 10.27-10.28 p.382, Table 7.11-1 p.257).
    struct uart_instance
    {
        uintptr_t base;
        uintptr_t conf;
        uintptr_t sclk_conf;
        uintptr_t map_reg;
        int line;
        uint32_t tx_signal;
        uint32_t rx_signal;
    };

    constexpr uart_instance UARTS[] = {
        {mmap::UART0_BASE, reg::pcr::UART0_CONF, reg::pcr::UART0_SCLK_CONF, reg::intmtx::UART0_MAP,
         irq::UART0_IRQ, 6u, 6u},
        {mmap::UART1_BASE, reg::pcr::UART1_CONF, reg::pcr::UART1_SCLK_CONF, reg::intmtx::UART1_MAP,
         irq::UART1_IRQ, 9u, 9u},
    };

    constexpr uart_instance uart_of(uintptr_t base)
    {
        for (uart_instance const& u : UARTS)
        {
            if (u.base == base)
            {
                return u;
            }
        }
        return {0u, 0u, 0u, 0u, -1, 0u, 0u};
    }

    // At run time a pointer, not a copy: a struct returned by value is a memcpy call.
    uart_instance const* uart_find(uintptr_t base)
    {
        for (uart_instance const& u : UARTS)
        {
            if (u.base == base)
            {
                return &u;
            }
        }
        return nullptr;
    }

    constexpr uart_instance CONSOLE = uart_of(KICKOS_BOARD_CONSOLE_BASE);
    static_assert(CONSOLE.base != 0u, "the board's console is not a UART of this chip");
    constexpr int CONSOLE_LINE = KICKOS_BOARD_CONSOLE_LINE_IRQ;
    static_assert(CONSOLE.line == CONSOLE_LINE, "the console's line is its UART's");
#if KICKOS_AMP_OWN_IMAGE
    static_assert(KICKOS_AMP_CONSOLE_UART * (mmap::UART1_BASE - mmap::UART0_BASE) + mmap::UART0_BASE
                      == KICKOS_BOARD_CONSOLE_BASE,
                  "KICKOS_AMP_CONSOLES gives the HP node a UART that is not its board's console");
#endif

    // UART0 on the pads and at the divisor the ROM leaves it.
    constexpr bool CONSOLE_FROM_ROM = CONSOLE.base == mmap::UART0_BASE
                                      and KICKOS_BOARD_CONSOLE_TX_SELECT == 0
                                      and KICKOS_BOARD_CONSOLE_RX_SELECT == 0;
    constexpr uint32_t CONSOLE_BAUD = 115200u;

    using kickos::esp32c6::mtime_ns_to_ticks;
    using kickos::esp32c6::mtime_ticks_to_ns;

    // MTIME's rate as MTIME_TOP_HZ >> g_mtime_shift, set before the constructors run.
    uint32_t g_mtime_shift = 0u;

    // -DKICKOS_C6_EARLY_MARK=1 emits one raw byte per boot stage (A..H) on UART0, which the ROM
    // brought up. Must touch no global: it runs before .data/.bss are live.
#ifndef KICKOS_C6_EARLY_MARK
#define KICKOS_C6_EARLY_MARK 0
#endif
#if KICKOS_C6_EARLY_MARK
    void c6_early_mark(char c)
    {
        uint32_t spin = 0;
        while (((r32(mmap::UART0_BASE + reg::uart::OFF_STATUS) >> reg::uart::TXFIFO_CNT_S)
                & reg::uart::TXFIFO_CNT_MASK)
               >= reg::uart::TXFIFO_LIMIT)
        {
            if (++spin > 200000u)
            {
                return;
            }
        }
        r32(mmap::UART0_BASE + reg::uart::OFF_FIFO) = static_cast<uint8_t>(c);
    }
#else
    inline void c6_early_mark(char) {}
#endif
    // TX-empty interrupt threshold. The condition is level but the INT_RAW bit is a latch:
    // enabling INT_ENA on an idle channel raises at once, and the source stays asserted
    // after the FIFO refills until INT_CLR is written (esp_uart_console.h).
    constexpr uint32_t CONSOLE_TXFIFO_EMPTY_THRHD = 32;

    // The window arch_console_reclaim rewrites, and the one a userspace console driver is
    // granted (c6uart). ONE constant: a reclaim reaching outside the window it reports would
    // rewrite registers whose holder was never checked.
    constexpr uintptr_t CONSOLE_WIN_BASE = con::BASE;
    constexpr size_t CONSOLE_WIN_SIZE = KICKOS_BOARD_CONSOLE_SIZE;

    // Every offset the reclaim body writes must lie inside that window.
    static_assert(reg::uart::OFF_INT_ENA < CONSOLE_WIN_SIZE
                      and reg::uart::OFF_INT_CLR < CONSOLE_WIN_SIZE
                      and reg::uart::OFF_CLKDIV < CONSOLE_WIN_SIZE
                      and reg::uart::OFF_CONF0 < CONSOLE_WIN_SIZE
                      and reg::uart::OFF_SWFC_CONF0 < CONSOLE_WIN_SIZE
                      and reg::uart::OFF_IDLE_CONF < CONSOLE_WIN_SIZE
                      and reg::uart::OFF_RS485_CONF < CONSOLE_WIN_SIZE
                      and reg::uart::OFF_CLK_CONF < CONSOLE_WIN_SIZE
                      and reg::uart::OFF_REG_UPDATE < CONSOLE_WIN_SIZE,
                  "arch_console_reclaim writes outside the window it reports");

    // The console's baud divisor, captured in Reset_Handler: its correct value depends on the PCR
    // clock source, which cannot be derived from the window. 0 = not captured, and the reclaim
    // leaves the divisor alone.
    constinit uint32_t g_console_clkdiv = 0;

    // A UART core whose synchronisation never completes must cost the panic path a bounded
    // delay, not the dump.
    using kickos::esp32c6::REG_UPDATE_SPIN_MAX;

    void uart_reg_update_wait()
    {
        for (uint32_t i = 0; i < REG_UPDATE_SPIN_MAX; i++)
        {
            if ((r32(con::REG_UPDATE) & reg::uart::REG_UPDATE_BIT) == 0)
            {
                return;
            }
        }
    }

    // A pad on f1, its GPIO function, carries the UART's signal through the GPIO matrix; any
    // other function is the pad's own UART signal, with the matrix bypassed.
    void console_pins_init()
    {
        constexpr uint32_t tx = KICKOS_BOARD_CONSOLE_TX_BIT;
        constexpr uint32_t rx = KICKOS_BOARD_CONSOLE_RX_BIT;
        r32(reg::io_mux::gpio(tx)) =
            (uint32_t{KICKOS_BOARD_CONSOLE_TX_SELECT} << reg::io_mux::MCU_SEL_S) | reg::io_mux::FUN_DRV_2;
        if constexpr (KICKOS_BOARD_CONSOLE_TX_SELECT == reg::io_mux::MCU_SEL_GPIO_FUNC)
        {
            r32(reg::gpio::func_out_sel_cfg(tx)) = CONSOLE.tx_signal;
        }
        r32(reg::io_mux::gpio(rx)) = (uint32_t{KICKOS_BOARD_CONSOLE_RX_SELECT} << reg::io_mux::MCU_SEL_S)
                                     | reg::io_mux::FUN_DRV_2 | reg::io_mux::FUN_IE;
        if constexpr (KICKOS_BOARD_CONSOLE_RX_SELECT == reg::io_mux::MCU_SEL_GPIO_FUNC)
        {
            r32(reg::gpio::func_in_sel_cfg(CONSOLE.rx_signal)) = rx | reg::gpio::SIG_IN_SEL;
        }
        else
        {
            r32(reg::gpio::func_in_sel_cfg(CONSOLE.rx_signal)) = 0u;
        }
    }

    // A UART the ROM left alone: its bus clock on and out of reset, its function clock the
    // crystal, 8N1 at the console baud, then its pads.
    void console_uart_init()
    {
        if constexpr (CONSOLE_FROM_ROM)
        {
            return;
        }
        r32(CONSOLE.conf) = reg::pcr::UART_CLK_EN | reg::pcr::UART_RST_EN;
        r32(CONSOLE.conf) = reg::pcr::UART_CLK_EN;
        r32(CONSOLE.sclk_conf) =
            reg::pcr::UART_SCLK_EN | (reg::pcr::SCLK_SEL_XTAL << reg::pcr::UART_SCLK_SEL_S);
        uint32_t const xtal_hz =
            ((r32(reg::pcr::SYSCLK_CONF) >> reg::pcr::CLK_XTAL_FREQ_S) & reg::pcr::CLK_XTAL_FREQ_MASK)
            * 1000000u;
        uint32_t const div16 = (xtal_hz << 4) / CONSOLE_BAUD;
        r32(con::CLK_CONF) = reg::uart::CLK_CONF_RUN;
        uart_reg_update_wait();
        r32(con::CLKDIV) = ((div16 >> 4) & reg::uart::CLKDIV_INT_MASK)
                           | ((div16 & reg::uart::CLKDIV_FRAG_MASK) << reg::uart::CLKDIV_FRAG_S);
        r32(con::CONF0) = reg::uart::CONF0_8N1;
        r32(con::REG_UPDATE) = reg::uart::REG_UPDATE_BIT;
        uart_reg_update_wait();
        console_pins_init();
    }

    // --- Inject doorbell. A level FROM_CPU source routed through the matrix to a CPU
    //     interrupt, which the C6 vectors as mcause = ID. ONE doorbell carries every logical
    //     inject line (arch keeps g_inject_line).

    // Enable, type, per-int priority and threshold go through the undocumented 0x2000_1000
    // window, INTPRI only for the FROM_CPU triggers. Do not "restore" this to INTPRI
    // (regs/plic.h).

    // Must be one of the C6's external IDs (1-2, 5-6, 8-31; CLINT owns 0/3/4/7) and distinct
    // from the switch.S demux (3=msip, 7=mtip).
    constexpr uint32_t DOORBELL_CPU_INT = KICKOS_RV_INJECT_DOORBELL_CPU_INT;
    constexpr uint32_t DOORBELL_PRIO = 7; // 1..15
    constexpr uint32_t DEV_PRIO = DOORBELL_PRIO;

    // --- Real-device line routing: every UART's source shares KICKOS_RV_DEV_CPU_INT (TRM 10.3.3.2),
    //     and its own map register is its line's mask, 0 disabling the source (TRM 10.3.3.3), so
    //     masking one UART's line never masks another's. A line absent from the table stays on
    //     the software doorbell.
    struct dev_route
    {
        int line;
        uintptr_t map_reg;
        uint32_t cpu_int;
        uint32_t prio; // 1..15
    };
    constexpr dev_route DEV_ROUTES[] = {
        {UARTS[0].line, UARTS[0].map_reg, KICKOS_RV_DEV_CPU_INT, DEV_PRIO},
        {UARTS[1].line, UARTS[1].map_reg, KICKOS_RV_DEV_CPU_INT, DEV_PRIO},
    };
    constexpr uint32_t DEV_ROUTE_COUNT = sizeof(DEV_ROUTES) / sizeof(DEV_ROUTES[0]);
    using kickos::esp32c6::UART_ROUTES;
    static_assert(DEV_ROUTE_COUNT == sizeof(UARTS) / sizeof(UARTS[0])
                      and sizeof(UART_ROUTES) / sizeof(UART_ROUTES[0]) == DEV_ROUTE_COUNT
                      and UART_ROUTES[0].line == UARTS[0].line and UART_ROUTES[1].line == UARTS[1].line,
                  "every UART has its route");
    static_assert(UARTS[0].line >= 0 and UARTS[0].line < 32 and UARTS[1].line >= 0
                      and UARTS[1].line < 32,
                  "a demuxed logical line must fit the software-controller line space");

    // Bit `line` for each routed line not masked. Written with interrupts saved.
    uint32_t g_dev_unmasked = 0;

    dev_route const* dev_route_of(int line)
    {
        for (uint32_t i = 0; i < DEV_ROUTE_COUNT; i++)
        {
            if (DEV_ROUTES[i].line == line)
            {
                return &DEV_ROUTES[i];
            }
        }
        return nullptr;
    }

    // Done ONCE, while the kernel still owns the block: a repeat after the grant to a
    // userspace driver would write that driver's UART_INT_ENA/UART_INT_CLR.
    bool g_console_quiesced = false;

    void console_quiesce_once()
    {
        if (g_console_quiesced)
        {
            return;
        }
        g_console_quiesced = true;
        r32(con::INT_ENA) = 0;
        r32(con::INT_CLR) = 0xFFFFFFFFu;
        uint32_t conf1 = r32(con::CONF1);
        conf1 &= ~(reg::uart::TXFIFO_EMPTY_THRHD_MASK << reg::uart::TXFIFO_EMPTY_THRHD_S);
        conf1 |= (CONSOLE_TXFIFO_EMPTY_THRHD & reg::uart::TXFIFO_EMPTY_THRHD_MASK)
                 << reg::uart::TXFIFO_EMPTY_THRHD_S;
        r32(con::CONF1) = conf1;
    }

    // --- Watchdogs (regs/wdt.h; TRM ch.14 MWDT, ch.15 RWDT/SWD): the ROM arms them and
    //     each resets the part within seconds.
    void timg_mwdt_disable(uintptr_t base)
    {
        r32(base + reg::wdt::TIMG_WDTWPROTECT) = reg::wdt::WKEY;
        r32(base + reg::wdt::TIMG_WDTCONFIG0) &= ~(reg::wdt::TIMG_WDT_EN | reg::wdt::TIMG_WDT_FLASHBOOT);
        r32(base + reg::wdt::TIMG_WDTWPROTECT) = 0;
    }

    void wdt_disable_all()
    {
        timg_mwdt_disable(mmap::TIMG0_BASE);
        timg_mwdt_disable(mmap::TIMG1_BASE);
        r32(mmap::RTC_WDT_BASE + reg::wdt::RTC_WDT_WPROTECT) = reg::wdt::WKEY;
        r32(mmap::RTC_WDT_BASE + reg::wdt::RTC_WDT_CONFIG0) &= ~(reg::wdt::RTC_WDT_EN | reg::wdt::RTC_WDT_FLASHBOOT);
        r32(mmap::RTC_WDT_BASE + reg::wdt::RTC_WDT_WPROTECT) = 0;
        r32(mmap::RTC_WDT_BASE + reg::wdt::RTC_SWD_WPROTECT) = reg::wdt::WKEY;
        r32(mmap::RTC_WDT_BASE + reg::wdt::RTC_SWD_CONFIG) |= reg::wdt::RTC_SWD_DISABLE;
        r32(mmap::RTC_WDT_BASE + reg::wdt::RTC_SWD_WPROTECT) = 0;
    }

    // Entered with MIE still 0: the controller is configured with interrupts globally
    // disabled. mie bit N gates CPU int N.
    void inject_doorbell_init()
    {
        r32(reg::intmtx::FROM_CPU_0_MAP) = DOORBELL_CPU_INT;
        r32(reg::plic::MXINT_PRI_BASE + 4u * DOORBELL_CPU_INT) = DOORBELL_PRIO;
        r32(reg::plic::MXINT_TYPE) &= ~(1u << DOORBELL_CPU_INT); // level
        r32(reg::plic::MXINT_THRESH) = 0;                       // mask nothing: prio >= 0 always holds
        r32(reg::plic::MXINT_ENABLE) |= (1u << DOORBELL_CPU_INT);
        __asm volatile("fence" ::: "memory");                    // settle before MIE is enabled
        __asm volatile("csrs mie, %0" ::"r"(1u << DOORBELL_CPU_INT) : "memory");
    }

    void cpu_int_enable(uint32_t cpu_int, uint32_t prio)
    {
        r32(reg::plic::pri(cpu_int)) = prio;
        r32(reg::plic::MXINT_TYPE) &= ~(1u << cpu_int);
        r32(reg::plic::MXINT_ENABLE) |= (1u << cpu_int);
        __asm volatile("fence" ::: "memory"); // let the APB controller writes settle (TRM section 1.6.3.2)
        __asm volatile("csrs mie, %0" ::"r"(1u << cpu_int) : "memory");
    }

    void apm_interrupts_init()
    {
        kickos::esp32c6::apm::interrupts_init(KICKOS_RV_DEV_CPU_INT, [](char const* text, size_t n) {
            return kickos::kconsole_write(text, n) != 0;
        });
        cpu_int_enable(KICKOS_RV_DEV_CPU_INT, DEV_PRIO);
    }

    kickos::esp32c6::apm::PathState g_apm_paths[kickos::esp32c6::apm::PATH_COUNT] = {};

    // Never called on a single-node build.
    void apm_stop_node_1()
    {
#if KICKOS_AMP_STOPS_NODES
        kickos::esp32c6::apm::lp_cpu_stop();
        kickos_amp_node_stopped(kickos::esp32c6::apm::LP_NODE);
#endif
    }

    // noinline: its line buffer stays off the UART dispatch's frame.
    __attribute__((noinline)) bool apm_service(uint32_t status_0, uint32_t status_1)
    {
        return kickos::esp32c6::apm::service(status_0, status_1, g_apm_paths, KICKOS_AMP_STOPS_NODES != 0,
                                             apm_stop_node_1, [](char const* text, size_t n) {
                                                 return kickos::kconsole_isr_record(text, n) != 0;
                                             });
    }
}

extern "C"
{

bool arch_console_write_sync(char const* buf, size_t n)
{
    return kickos::espuart::console::write_sync(buf, n);
}

// STATUS.TXFIFO_CNT reaching 0 leaves up to one frame still clocking out of the shifter;
// FSM_STATUS.ST_UTX_OUT idle means the transmitter is done.
void arch_console_flush_sync(void)
{
    uint32_t spin = 0;
    while (true)
    {
        uint32_t const queued = (r32(con::STATUS) >> reg::uart::TXFIFO_CNT_S)
                                & reg::uart::TXFIFO_CNT_MASK;
        uint32_t const tx_fsm = (r32(con::FSM_STATUS) >> reg::uart::ST_UTX_OUT_S)
                                & reg::uart::ST_UTX_OUT_MASK;
        if (queued == 0 and tx_fsm == reg::uart::ST_UTX_OUT_IDLE)
        {
            return;
        }
        if (++spin > KICKOS_POLL_SPIN_MAX)
        {
            return; // a wedged UART drops the tail, never hangs
        }
    }
}

uint64_t arch_clock_now(void)
{
    return mtime_ticks_to_ns(kickos::rv32::clint::read(reg::clint::MTIME), g_mtime_shift);
}

void arch_timer_arm(uint64_t deadline_ns)
{
    kickos::rv32::clint::arm(reg::clint::MTIMECMP, mtime_ns_to_ticks(deadline_ns, g_mtime_shift));
}

void arch_timer_disarm(void)
{
    kickos::rv32::clint::disarm(reg::clint::MTIMECMP);
}

// The ESP32-C6 HP core traps (illegal instruction) on `csrw mcounteren`, so the
// generic rv32 bring-up must not write it.
int arch_rv_has_mcounteren(void) { return 0; }

// The arch fallback raises SSIP, a no-op on this M/U-only core. The logical line is already in
// g_inject_line.
void arch_rv_inject_deliver(int line)
{
    (void)line;
    r32(reg::intpri::FROM_CPU_0) = 1;
}

// De-assert the level source so it does not re-fire on mret; the fence settles the APB write.
void arch_rv_ext_eoi(void)
{
    r32(reg::intpri::FROM_CPU_0) = 0;
    __asm volatile("fence" ::: "memory");
}

// The console is the UART the board names, never the native USB-Serial-JTAG, which gates output on
// the host draining CDC and re-enumerates on reset. The ring drains via the TXFIFO_EMPTY
// interrupt on KICKOS_RV_DEV_CPU_INT.
console_tx_backend const* arch_console_tx_backend(int* irq_line)
{
#if !KICKOS_HAVE_MPU && !KICKOS_AMP_OWN_IMAGE && defined(KICKOS_WITNESS_TXIDLE) && KICKOS_WITNESS_TXIDLE
    // After the banner and before the ring, so the witness's line is the boot's own.
    kickos_c6_txidle_probe();
#endif
    *irq_line = CONSOLE_LINE;
    return &kickos::espuart::console::backend;
}

// The whole console UART block c6uart is granted; the IRQ thread holds the grant, not the service
// thread whose death notes the console dead.
void arch_console_reclaim_window(uintptr_t* base, size_t* size)
{
    *base = CONSOLE_WIN_BASE;
    *size = CONSOLE_WIN_SIZE;
}

// Panic-path reclaim: force the console UART back to a polled-ready 8N1 channel after a userspace driver
// may have garbled every register in its window. Privileged, IRQs masked. MUST be idempotent
// and re-entrant: absolute stores only, no read-modify-write, since a nested-fault re-entry
// would repeat an RMW on a garbled value. Each store prevents a named silent-loss failure.
//
// The TX FIFO is NOT reset: after a panic from KERNEL_OWNED it holds bytes the TX ISR already
// removed from the ring, which kpanic_enter's flush cannot re-send; resetting would cut a hole
// in the log, keeping them costs ~11 ms of stale bytes ahead of the dump.
void arch_console_reclaim(void)
{
    // Silence first: a stale enabled source would storm the dispatcher through the whole
    // dump, and INT_ENA=0 makes every INT_ST bit read 0 whatever is latched.
    r32(con::INT_ENA) = 0;
    r32(con::INT_CLR) = 0xFFFFFFFFu;

    // TX_SCLK_EN clear stops the transmitter dead and TX_RST_CORE set holds it in reset.
    r32(con::CLK_CONF) = reg::uart::CLK_CONF_RUN;

    // The _SYNC stores below reach the UART core only on the final REG_UPDATE write, and the
    // PREVIOUS synchronisation must have completed first (TRM 27.5.2.2) or they are dropped.
    // The wait is bounded and read-only, so a re-entry repeats it harmlessly.
    uart_reg_update_wait();
    if (g_console_clkdiv != 0)
    {
        r32(con::CLKDIV) = g_console_clkdiv;
    }
    // TX_FLOW_EN alone gates every byte on a CTS this board does not wire, TXFIFO_RST held
    // asserted transmits nothing, and TXD_INV corrupts every frame.
    r32(con::CONF0) = reg::uart::CONF0_8N1;
    r32(con::SWFC_CONF0) = reg::uart::SWFC_CONF0_IDLE; // FORCE_XOFF stops the transmitter
    r32(con::RS485_CONF) = 0;                          // RS485 gates TX on a busy receiver
    r32(con::IDLE_CONF) = reg::uart::IDLE_CONF_DEFAULT; // TX_IDLE_NUM stretches to 1023 bit times
    r32(con::REG_UPDATE) = reg::uart::REG_UPDATE_BIT;
}

// The UART's own TXFIFO_EMPTY enable is toggled per burst by the block's owner.
void arch_rv_hw_unmask(int line)
{
    dev_route const* const r = dev_route_of(line);
    if (r == nullptr)
    {
        return;
    }
    if (line == CONSOLE_LINE)
    {
        console_quiesce_once(); // a ROM-enabled source would storm the moment MIE is set
    }
    g_dev_unmasked = g_dev_unmasked | (1u << static_cast<unsigned>(line));
    // Orders a driver's device store ahead of the stores that open the line: stores to two I/O
    // regions are ordered by no rule of their own (RISC-V Unprivileged ISA 20260120, A.4.2).
    __asm volatile("fence o,o" ::: "memory");
    r32(r->map_reg) = r->cpu_int;
    cpu_int_enable(r->cpu_int, r->prio);
}

// Per UART: its map register is cleared, which drops its source off the shared CPU interrupt. Its
// sub-sources stay one grouped line, sub-source masking needing UART_INT_ENA, inside the block
// granted to the driver.
void arch_rv_hw_mask(int line)
{
    dev_route const* const r = dev_route_of(line);
    if (r == nullptr)
    {
        return;
    }
    g_dev_unmasked = g_dev_unmasked & ~(1u << static_cast<unsigned>(line));
    r32(r->map_reg) = 0u;
    __asm volatile("fence" ::: "memory"); // TRM section 1.6.3.2: settle before MIE is restored
}

// Services the APM's records, then posts the line of each unmasked UART whose source the matrix
// reports asserted, once per pass.
// INT_CLR is left to the block's owner: clearing here would consume latches (overrun, framing,
// parity counts) it must see.
void kickos_rv_ext_dispatch_dev(void)
{
    namespace apm = kickos::esp32c6::apm;
    uint32_t const status_0 = r32(reg::intmtx::INT_STATUS_0);
    uint32_t const status_1 = r32(reg::intmtx::INT_STATUS_1);
    if ((status_0 & apm::STATUS_0_BITS) != 0u or (status_1 & apm::STATUS_1_BITS) != 0u)
    {
        bool const stopped = apm_service(status_0, status_1);
#if KICKOS_AMP_STOPS_NODES
        // Here, not through a self-raise of the PMU doorbell, which no capture shows the HP taking.
        if (stopped)
        {
            kickos_amp_node_service();
        }
#else
        (void)stopped;
#endif
    }
    uint32_t const lines = kickos::esp::lines_to_post(UART_ROUTES, DEV_ROUTE_COUNT, status_1,
                                                      g_dev_unmasked);
    for (kickos::esp::UartRoute const& route : UART_ROUTES)
    {
        if ((lines & (1u << static_cast<unsigned>(route.line))) != 0u)
        {
            kickos_isr_irq(route.line);
        }
    }
}

#if defined(KICKOS_BOARD_LED_ADDRESSABLE)
void arch_diag_led_init(void)
{
    kickos::esp32c6::led_rmt::init(KICKOS_BOARD_LED_BIT);
    kickos::esp32c6::led_rmt::send(0u);
}

// The board's LED2 is RGB-ordered (red is the MSB byte), not the usual GRB.
void arch_diag_led_set(int on)
{
    uint32_t rgb = 0;
    if (on)
    {
        rgb = 0xFF0000u;
    }
    kickos::esp32c6::led_rmt::send(rgb);
}
#elif defined(KICKOS_BOARD_LED_BIT)
void arch_diag_led_init(void)
{
    r32(reg::gpio::func_out_sel_cfg(KICKOS_BOARD_LED_BIT)) = reg::gpio::OUT_SEL_SIMPLE;
    r32(reg::gpio::ENABLE_W1TS) = 1u << KICKOS_BOARD_LED_BIT;
    r32(reg::io_mux::gpio(KICKOS_BOARD_LED_BIT)) = reg::io_mux::MCU_SEL_GPIO | reg::io_mux::FUN_DRV_2;
}

void arch_diag_led_set(int on)
{
    uintptr_t out = reg::gpio::OUT_W1TC;
    if ((on != 0) == (KICKOS_BOARD_LED_ACTIVE_LOW == 0))
    {
        out = reg::gpio::OUT_W1TS;
    }
    r32(out) = 1u << KICKOS_BOARD_LED_BIT;
}
#endif

// Covers BOTH stages a pad passes: the IO_MUX pad function and the GPIO matrix out-sel. The
// matrix stage must be covered or the kernel-owned refusal is bypassable by aiming a
// peripheral signal at a kernel pin. func packs both (reg::gpio::PINMUX_*).
int arch_pinmux_set(uint32_t port, uint32_t pin, uint32_t func)
{
    if (port != 0u or pin > 30u)
    {
        return -KOS_EINVAL;
    }
    if ((func & reg::gpio::PINMUX_RESERVED) != 0u)
    {
        return -KOS_EINVAL;
    }
    uint32_t const out_sel = (func >> reg::gpio::PINMUX_OUT_SEL_S) & reg::gpio::PINMUX_OUT_SEL_MASK;
    if (out_sel > reg::gpio::PINMUX_OUT_SEL_MAX)
    {
        return -KOS_EINVAL;
    }
    if (out_sel >= reg::gpio::CPU_GPIO_OUT_FIRST_IDX and out_sel <= reg::gpio::CPU_GPIO_OUT_LAST_IDX)
    {
        return -KOS_EINVAL;
    }
    if (kickos::board_pin_kernel_owned(port, pin))
    {
        return -KOS_EBUSY;
    }
    // Signal first, pad last: the pad must not be driven by whatever signal the ROM
    // left selected, even for the few cycles between the two writes.
    if ((func & reg::gpio::PINMUX_MATRIX_EN) != 0u)
    {
        r32(reg::gpio::func_out_sel_cfg(pin)) = out_sel;
    }
    r32(reg::io_mux::gpio(pin)) = func & reg::gpio::PINMUX_IO_MUX_MASK;
    return 0;
}

// Function clock feeding a peripheral block, read live from PCR (a reserved block, so a UART
// window holder cannot read it).
//
// TWO LEAVES CANNOT BE READ BACK and answer 0 rather than a guess: RC_FAST_CLK is adjustable
// (TRM 8.2.3) and its only register, PCR_FOSC_FREQ, is HRO; select 0 is no clock. A wrong
// branch clock silently garbles the wire. The crystal is readable (PCR_CLK_XTAL_FREQ, MHz).
uint32_t arch_periph_clock_hz(uintptr_t base)
{
    uart_instance const* const u = uart_find(base);
    if (u == nullptr)
    {
        return 0;
    }
    uint32_t const conf = r32(u->sclk_conf);
    if ((conf & reg::pcr::UART_SCLK_EN) == 0u)
    {
        return 0; // function clock gated
    }
    uint32_t src = 0;
    uint32_t const sel = (conf >> reg::pcr::UART_SCLK_SEL_S) & reg::pcr::UART_SCLK_SEL_MASK;
    if (sel == reg::pcr::SCLK_SEL_XTAL)
    {
        uint32_t const mhz =
            (r32(reg::pcr::SYSCLK_CONF) >> reg::pcr::CLK_XTAL_FREQ_S) & reg::pcr::CLK_XTAL_FREQ_MASK;
        src = mhz * 1000000u;
    }
    else if (sel == reg::pcr::SCLK_SEL_PLL_F80M)
    {
        src = reg::pcr::PLL_F80M_HZ;
    }
    if (src == 0u)
    {
        return 0;
    }
    // The TRM contradicts itself on which of DIV_A and DIV_B is the numerator (section 8.5.1
    // vs I2C 29.4.1 and RMT 37.3.3). With both zero the readings agree and the divisor is
    // DIV_NUM + 1; a non-zero fraction answers 0.
    uint32_t const div_a = (conf >> reg::pcr::UART_SCLK_DIV_A_S) & reg::pcr::UART_SCLK_DIV_A_MASK;
    uint32_t const div_b = (conf >> reg::pcr::UART_SCLK_DIV_B_S) & reg::pcr::UART_SCLK_DIV_B_MASK;
    if (div_a != 0u or div_b != 0u)
    {
        return 0;
    }
    uint32_t const div_num =
        (conf >> reg::pcr::UART_SCLK_DIV_NUM_S) & reg::pcr::UART_SCLK_DIV_NUM_MASK;
    return src / (div_num + 1u);
}

// KOS_SYS_PERIPH_ENABLE, keyed on the exact block base: the gates in kernel-owned PCR. A UART
// other than the console gets its bus and XTAL function clocks. Must stay in this TU: arch_init
// anchors it, and anywhere else the arch/common fallback answers first.
int arch_periph_enable(uintptr_t base)
{
    if (base == mmap::RMT_BASE)
    {
        kickos::esp32c6::rmt_clock::enable();
        return 0;
    }
    // Nothing to gate: c6blink drives it with no enable.
    if (base == mmap::GPIO_BASE)
    {
        return 0;
    }
    if (base == CONSOLE.base)
    {
        return -KOS_EBUSY;
    }
    uart_instance const* const u = uart_find(base);
    if (u == nullptr)
    {
        return -KOS_ENOTSUP;
    }
    r32(u->conf) = reg::pcr::UART_CLK_EN;
    r32(u->sclk_conf) =
        reg::pcr::UART_SCLK_EN | (reg::pcr::SCLK_SEL_XTAL << reg::pcr::UART_SCLK_SEL_S);
    return 0;
}

static void c6_refuse_n(char const* msg, size_t n)
{
    kpanic_enter();
    (void)kickos::kconsole_write(msg, n);
    arch_shutdown(1);
}

static void c6_refuse(char const* msg)
{
    size_t n = 0;
    while (msg[n] != '\0')
    {
        n++;
    }
    c6_refuse_n(msg, n);
}

struct ApmRefusal
{
    char const* why; // nullptr where the gate holds
    uintptr_t at;    // the word named, 0 for a refusal of the rows
};

// Node 1's rows stay inert until arch_amp_release_peers moves the LP CPU to their mode.
//
// noinline, the refusal left to the caller: the image's frame stays off the refusal's path, which
// the trap_redzone gate bounds on the main stack.
static __attribute__((noinline)) ApmRefusal apm_program_gate(void)
{
    namespace apm = kickos::esp32c6::apm;
    apm::Image image;
    switch (apm::image_of(kickos_gate_rows, kickos_gate_row_count, image))
    {
        case apm::Refusal::NONE:
        {
            break;
        }
        case apm::Refusal::GATE:
        {
            return {"KickOS: ESP32-C6 partition gate: a row names no APM gate\n", 0u};
        }
        case apm::Refusal::NODE:
        {
            return {"KickOS: ESP32-C6 partition gate: a row names a node with no security mode\n", 0u};
        }
        case apm::Refusal::BUDGET:
        {
            return {"KickOS: ESP32-C6 partition gate: more rows than an APM gate has regions\n", 0u};
        }
        case apm::Refusal::RANGE:
        {
            return {"KickOS: ESP32-C6 partition gate: a row's range is not an APM region\n", 0u};
        }
        case apm::Refusal::ACCESS:
        {
            return {"KickOS: ESP32-C6 partition gate: a row's access is not R, W and X\n", 0u};
        }
    }
    uintptr_t const at = apm::program(
        image, [](uintptr_t word, uint32_t value) { r32(word) = value; }, [](uintptr_t word) { return r32(word); });
    __asm volatile("fence" ::: "memory");
    if (at == kickos::esp32c6::reg::apm::LP_APM0_DATE)
    {
        return {"KickOS: ESP32-C6 partition gate: no LP_APM0 at ", kickos::esp32c6::reg::apm::LP_APM0_BASE};
    }
    if (at != 0u)
    {
        return {"KickOS: ESP32-C6 partition gate: this word does not hold what was written: ", at};
    }
    return {nullptr, 0u};
}

static __attribute__((noinline)) void apm_refuse(ApmRefusal refusal)
{
    if (refusal.at == 0u)
    {
        c6_refuse(refusal.why);
        return;
    }
    namespace d = kickos::esp32c6::detail;
    char msg[112];
    size_t at = d::put_text(msg, 0, refusal.why);
    at = d::put_hex(msg, at, static_cast<uint32_t>(refusal.at));
    at = d::put_text(msg, at, "\n");
    c6_refuse_n(msg, at);
}

static void mmu_write(uint32_t entry, uint32_t value)
{
    r32(reg::cache::MMU_ITEM_INDEX) = entry;
    r32(reg::cache::MMU_ITEM_CONTENT) = value;
}

// Every image's code span, mapped from flash. The ROM loads the image through the cache and
// hands over with it open and some of its own pages still mapped, so the cache is closed and
// drained before the table is rewritten. Runs once, before anything is read from flash.
static void flash_text_map(void)
{
    namespace c = reg::cache;
    namespace m = kickos::esp32c6::flash_mmu;
    r32(c::PCR_CACHE_CONF) |= c::PCR_CACHE_CLK_EN;
    r32(c::L1_CTRL) |= c::SHUT_IBUS | c::SHUT_DBUS;
    r32(c::L1_AUTOLOAD_CTRL) &= ~c::AUTOLOAD_ENA;
    while ((r32(c::L1_AUTOLOAD_CTRL) & c::AUTOLOAD_DONE) == 0u)
    {
    }
    while ((r32(c::L1_PRELOAD_CTRL) & c::PRELOAD_DONE) == 0u)
    {
    }
    while ((r32(c::L1_SYNC_CTRL) & c::SYNC_DONE) == 0u)
    {
    }

    uint32_t const power = r32(c::MMU_POWER_CTRL) & ~(c::MMU_PAGE_SIZE_MASK << c::MMU_PAGE_SIZE_S);
    r32(c::MMU_POWER_CTRL) = power | (c::MMU_PAGE_SIZE_64K << c::MMU_PAGE_SIZE_S);
    for (uint32_t e = 0; e < m::ENTRIES; e++)
    {
        mmu_write(e, m::INVALID);
    }
    uint32_t const start = reinterpret_cast<uint32_t>(__kickos_esp32_flash_text_start);
    uint32_t const end = reinterpret_cast<uint32_t>(__kickos_esp32_flash_text_end);
    uint32_t const load = reinterpret_cast<uint32_t>(__kickos_esp32_flash_text_load);
    if (not m::map_text(start, end, load, mmu_write))
    {
        // The link ASSERTs on the span make this unreachable.
        while (true)
        {
        }
    }

    r32(c::L1_SYNC_ADDR) = 0u;
    r32(c::L1_SYNC_SIZE) &= ~c::SYNC_SIZE_MASK;
    r32(c::L1_SYNC_CTRL) |= c::INVALIDATE_ENA;
    while ((r32(c::L1_SYNC_CTRL) & c::SYNC_DONE) == 0u)
    {
    }
    r32(c::L1_CTRL) &= ~(c::SHUT_IBUS | c::SHUT_DBUS);
    __asm volatile("fence" ::: "memory");
}

// MTIME counts CPU_CLK, so a CPU clock that is not 160 MHz >> n stops the boot.
//
// noinline: tests/static/check_image_rules.sh (c6_hp) finds its call in Reset_Handler.
static __attribute__((noinline)) void mtime_rate_init(void)
{
    uint32_t const sys = r32(reg::pcr::SYSCLK_CONF);
    uint32_t const cpu = r32(reg::pcr::CPU_FREQ_CONF);
    uint32_t const hz = kickos::esp32c6::cpu_clk_hz(
        (sys >> reg::pcr::SOC_CLK_SEL_S) & reg::pcr::SOC_CLK_SEL_MASK,
        (sys >> reg::pcr::CLK_XTAL_FREQ_S) & reg::pcr::CLK_XTAL_FREQ_MASK,
        (cpu >> reg::pcr::CPU_LS_DIV_NUM_S) & reg::pcr::CPU_LS_DIV_NUM_MASK,
        (cpu >> reg::pcr::CPU_HS_DIV_NUM_S) & reg::pcr::CPU_HS_DIV_NUM_MASK,
        (cpu & reg::pcr::CPU_HS_120M_FORCE) != 0u);
    int const shift = kickos::esp32c6::mtime_shift_of(hz);
    if (shift < 0)
    {
        char why[kickos::esp32c6::CLOCK_REFUSAL_MAX];
        c6_refuse_n(why, kickos::esp32c6::clock_refusal(why, hz, sys, cpu));
    }
    g_mtime_shift = static_cast<uint32_t>(shift);
    SystemCoreClock = hz;
}

void arch_init(void)
{
    g_clint_msip = &r32(reg::clint::MSIP);
    arch_timer_disarm();
    r32(reg::clint::MTIMECTL) = reg::clint::MTIMECTL_MTCE | reg::clint::MTIMECTL_MTIE;

    kickos_rv32_init();
    ApmRefusal const refusal = apm_program_gate();
    if (refusal.why != nullptr)
    {
        apm_refuse(refusal);
    }
    c6_early_mark('F');  // mtvec + mie + permissive bootstrap PMP installed
    inject_doorbell_init();
    apm_interrupts_init();
    c6_early_mark('G');  // inject doorbell and APM records wired

#if KICKOS_AMP_OWN_IMAGE
    // LP_TRIGGER_HP sets PMU_SW_INT. Route that level to an HP CPU vector
    // separate from the UART and software-inject vectors.
    r32(reg::pmu::HP_INT_ENA) |= reg::pmu::HP_SW_INT;
    r32(reg::intmtx::PMU_MAP) = KICKOS_RV_AMP_DOORBELL_CPU_INT;
    r32(reg::plic::MXINT_PRI_BASE + 4u * KICKOS_RV_AMP_DOORBELL_CPU_INT) = DOORBELL_PRIO;
    r32(reg::plic::MXINT_TYPE) &= ~(1u << KICKOS_RV_AMP_DOORBELL_CPU_INT);
    r32(reg::plic::MXINT_ENABLE) |= 1u << KICKOS_RV_AMP_DOORBELL_CPU_INT;
    __asm volatile("fence iorw, iorw" ::: "memory");
    __asm volatile("csrs mie, %0" : : "r"(1u << KICKOS_RV_AMP_DOORBELL_CPU_INT) : "memory");
#endif
}

// LP_AON_SYS_CFG_REG.HPSYS_SW_RESET (LP_AON +0x34, bit 31): a software reset of the HP system.
int arch_reboot(uint32_t outcome)
{
    if (outcome != KOS_SHUTDOWN_REBOOT)
    {
        return -KOS_ENOSYS;
    }
    constexpr uintptr_t LP_AON_SYS_CFG = mmap::LP_AON_BASE + 0x34u;
    constexpr uint32_t HPSYS_SW_RESET = 1u << 31;
    __asm volatile("csrci mstatus, 0x8" ::: "memory");
    r32(LP_AON_SYS_CFG) |= HPSYS_SW_RESET;
    kickos::arch::reset_settle();
    kickos::arch::reboot_failed(kickos::diag::kResetNotTaken);
}

void arch_shutdown(int status)
{
    (void)status;
    __asm volatile("csrci mstatus, 0x8" ::: "memory"); // mask interrupts (clear MIE)
    while (true)
    {
        __asm volatile("wfi");
    }
}

void Reset_Handler(void)
{
    c6_early_mark('A'); // reset entry reached (gp/sp/tp already set by _start)
    // The kernel's .data loads where it runs, so this copy is a no-op.
    uint32_t* src = &_sidata;
    uint32_t* dst = &_sdata;
    while (dst < &_edata)
    {
        *dst++ = *src++;
    }
    for (uint32_t* b = &_sbss; b < &_ebss; b++)
    {
        *b = 0;
    }
#if KICKOS_AMP_OWN_IMAGE && KICKOS_AMP_NODE_ID == 0
    arch_amp_shared_zero();
#endif
    c6_early_mark('B'); // .data copied + .bss zeroed
    wdt_disable_all(); // or the ROM-armed watchdogs reset the part in seconds
    // Ahead of every refusal, which prints on it.
    console_uart_init();
    // Before anything unprivileged exists: arch_console_reclaim has no other way back to a
    // working baud (see g_console_clkdiv).
    g_console_clkdiv = r32(con::CLKDIV);
    c6_early_mark('E'); // watchdogs disabled, console up
    flash_text_map(); // every image's template is read from flash from here on
    kickos_crt_images_data();
    c6_early_mark('C'); // every image's .data copied and the rest of its window zeroed
    kickos::esp32c6::clocktree::bring_up(arch_console_flush_sync);
    mtime_rate_init(); // a constructor may read SystemCoreClock
    kickos_crt_ctors();
    c6_early_mark('D'); // C++ static constructors (init_array) ran
    arch_init();
    c6_early_mark('H'); // arch_init returned, kmain next
    kickos::kmain(0, nullptr);
    arch_shutdown(0);
}

}

#if KICKOS_AMP_OWN_IMAGE
void arch_amp_release_peers(void)
{
    uintptr_t const stub_begin = reinterpret_cast<uintptr_t>(kickos_c6_amp_lp_stub_start);
    uintptr_t const stub_end = reinterpret_cast<uintptr_t>(kickos_c6_amp_lp_stub_end);
    // Node 1's slice begins where node 0's, this image's, ends.
    uintptr_t const image_base = KICKOS_AMP_IMAGE_END;
    uintptr_t const stub_size = stub_end - stub_begin;
    // The ROM placed both nodes' LOAD segments; node 0 copies only the reset vector to LP SRAM.
    if (r32(image_base) == 0u or stub_size == 0u or stub_size > 1024u
        or (stub_size & 3u) != 0u)
    {
        kpanic_enter();
        kickos::kputs("KickOS: ESP32-C6 AMP LP segment absent or stub invalid\n");
        arch_shutdown(1);
    }
    // The LP RTC rate depends on the ROM's clock selection and oscillator trim.
    constexpr uintptr_t rtc = 0x600B0C00u;
    auto rtc_ticks = [rtc]() -> uint64_t {
        r32(rtc + 0x10u) |= 1u << 28;
        uint32_t const lo = r32(rtc + 0x14u);
        uint32_t const hi = r32(rtc + 0x18u) & 0xFFFFu;
        return (static_cast<uint64_t>(hi) << 32) | lo;
    };
    uint64_t const start_ticks = rtc_ticks();
    uint64_t const start_ns = arch_clock_now();
    while (arch_clock_now() - start_ns < 20000000ull)
    {
    }
    uint64_t const end_ticks = rtc_ticks();
    uint64_t const elapsed_ns = arch_clock_now() - start_ns;
    uint32_t const rtc_hz = static_cast<uint32_t>(
        ((end_ticks - start_ticks) * 1000000000ull) / elapsed_ns);
    // LP_SLOW_CLK is RC_SLOW (136 kHz nominal) or a 32 kHz source: half the slowest to twice
    // the fastest.
    if (rtc_hz < 16000u or rtc_hz > 272000u)
    {
        kpanic_enter();
        kickos::kputs("KickOS: ESP32-C6 LP RTC rate invalid\n");
        arch_shutdown(1);
    }
    kickos_c6_amp_rtc_hz = rtc_hz;
    kickos::kprintf("# c6amp: LP RTC %u Hz\n", static_cast<unsigned>(rtc_hz));
    constexpr uintptr_t lp_mem = 0x50000000u;
    for (uintptr_t i = 0; i < stub_size; i += 4u)
    {
        r32(lp_mem + i) = r32(stub_begin + i);
    }
    r32(lp_mem + 0x204u) = 0;
    r32(lp_mem + 0x208u) = 0;
    r32(lp_mem + 0x20Cu) = 0;
    __asm volatile("fence iorw, iorw" ::: "memory");
    // Before the wake: node 1's rows are at its NODE_MODE, and no row grants its reset REE2.
    namespace apm = kickos::esp32c6::apm;
    r32(reg::apm::LP_TEE_M0_MODE_CTRL) = apm::NODE_MODE[apm::LP_NODE];
    if ((r32(reg::apm::LP_TEE_M0_MODE_CTRL) & reg::apm::MODE_MASK) != apm::NODE_MODE[apm::LP_NODE])
    {
        c6_refuse("KickOS: ESP32-C6 partition gate: the LP CPU's security mode does not hold\n");
    }
    r32(0x600B1048u) = (r32(0x600B1048u) & ~(1u << 31)) | (1u << 30);
    namespace pmu = reg::pmu;
    r32(pmu::LP_INT_ENA) |= pmu::LP_HP_SW_TRIGGER_INT;
    r32(pmu::LP_CPU_PWR0) |= pmu::LP_CPU_SLP_BYPASS_INTR_EN | pmu::LP_CPU_SLP_RESET_EN;
    r32(pmu::LP_CPU_PWR1) |= pmu::LP_CPU_WAKE_HP_TRIGGER;
    __asm volatile("fence iorw, iorw" ::: "memory");
    r32(pmu::HP_LP_CPU_COMM) = pmu::HP_TRIGGER_LP;
}
#endif

#endif // !KICKOS_C6_LP_NODE
