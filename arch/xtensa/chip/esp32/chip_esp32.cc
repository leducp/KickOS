// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// ESP32 (WROOM-32) chip backend. Register addresses are from the ESP32 TRM v5.8
// (peripheral base addresses per Table 3.3-6; UART/WDT offsets per the UART and Watchdog
// chapters).

#include <kickos/arch/arch.h>
#include <arch_reboot_tail.h>
#include <kickos/diag.h>
#include "crt_tail.h"
#include <kickos/arch/doorbell_protocol.h>
#include <kickos/arch/lx6_doorbell.h>
#include <kickos/arch/clk_q32.h>
#include <kickos/config/limits.h>
#include <kickos/console_tx.h>
#include <kickos/io/mmio.h>
#include <kickos/sys/abi.h>

#include <stdint.h>

#include <kickos/chip_cpuid.h>
#include <kickos/chip_mmap.h>
#include "board_pins.h"
#include "irq.h"
#include "routing.h"
#include "uart_routes.h"
#include "regs/uart.h"
#include "esp_uart_console.h"
#include "regs/timg.h"
#include "regs/rtc_cntl.h"
#include "regs/dport.h"
#include "regs/gpio.h"
#include "regs/system.h"
#include "regs/cache.h"
#include "flash_mmu.h"

namespace kickos
{
    void kprintf(char const* fmt, ...);
}

namespace kickos::espuart::con
{
    constexpr uintptr_t FLOW_CONF = BASE + reg::uart::OFF_FLOW_CONF;
    constexpr uintptr_t IDLE_CONF = BASE + reg::uart::OFF_IDLE_CONF;
    constexpr uintptr_t RS485_CONF = BASE + reg::uart::OFF_RS485_CONF;
    constexpr uintptr_t MEM_CONF = BASE + reg::uart::OFF_MEM_CONF;
}

namespace mmap = kickos::esp32::mmap;
namespace reg = kickos::esp32::reg;
namespace irq = kickos::esp32::irq;
namespace con = kickos::espuart::con;

extern "C"
{
    void kickos_lx6_init(void);
    // The ATOMCTL that core read back at its seat; meaningful once the core has arrived.
    uint32_t kickos_lx6_atomctl_read(uint32_t core);
#if KICKOS_NUM_CORES > 1
    void _kickos_lx6_core1_entry(void);
    void kfault_terminate(void) __attribute__((noreturn));
    void kpanic_enter(void);
#endif

    // Add a (CPU interrupt, logical line) device route and arm that CPU interrupt in
    // INTENABLE, which then serves as the line's kernel-owned mask. The
    // per-transfer gate stays at the peripheral, in the driver-owned UART INT_ENA.
    void kickos_lx6_bind_dev_int(int cpu_int, int line, int core);

    extern uint32_t _sidata, _sdata, _edata, _sbss, _ebss;
    extern unsigned char __kickos_esp32_flash_text_start[];
    extern unsigned char __kickos_esp32_flash_text_end[];
    extern unsigned char __kickos_esp32_flash_text_load[];

    // The ROM loader leaves the CPU on the 40 MHz crystal; clock_init_240mhz rewrites this.
    uint32_t SystemCoreClock = 40000000u;
}

namespace
{
    // Each UART's module gate, its interrupt-matrix source, the CPU interrupt and logical line it
    // reaches, and its GPIO matrix signals (TRM Registers 12.19-12.20 p.255, Table 8.3-1 p.176,
    // Table 6.9-1 pp.125 and 131).
    struct uart_instance
    {
        uintptr_t base;
        uint32_t perip;
        uint32_t source;
        uint32_t cpu_int;
        int line;
        uint32_t tx_signal;
        uint32_t rx_signal;
    };

    constexpr uart_instance UARTS[] = {
        {mmap::UART0_BASE, reg::dport::PERIP_UART0, irq::UART0_SRC, irq::UART0_CPU_INT, irq::UART0_IRQ, 14u, 14u},
        {mmap::UART1_BASE, reg::dport::PERIP_UART1, irq::UART1_SRC, irq::UART1_CPU_INT, irq::UART1_IRQ, 17u, 17u},
        {mmap::UART2_BASE, reg::dport::PERIP_UART2, irq::UART2_SRC, irq::UART2_CPU_INT, irq::UART2_IRQ, 198u, 198u},
    };

    using kickos::esp32::UART_ROUTES;
    constexpr uint32_t UART_COUNT = sizeof(UARTS) / sizeof(UARTS[0]);
    static_assert(sizeof(UART_ROUTES) / sizeof(UART_ROUTES[0]) == UART_COUNT
                      and UART_ROUTES[0].line == UARTS[0].line and UART_ROUTES[1].line == UARTS[1].line
                      and UART_ROUTES[2].line == UARTS[2].line
                      and UART_ROUTES[0].status_bit == 1u << UARTS[0].cpu_int
                      and UART_ROUTES[1].status_bit == 1u << UARTS[1].cpu_int
                      and UART_ROUTES[2].status_bit == 1u << UARTS[2].cpu_int,
                  "every UART has its route");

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

    // Pre-rev-3 silicon corrupts a DPORT read that races an APB read on the other core, so the
    // two module gates are read once, before the APP_CPU runs, and only written after.
    uint32_t g_perip_clk_en = 0;
    uint32_t g_perip_rst_en = 0;

    void perip_seed()
    {
        g_perip_clk_en = r32(reg::dport::PERIP_CLK_EN);
        g_perip_rst_en = r32(reg::dport::PERIP_RST_EN);
    }

    // Callers serialise on the kernel lock, or run before the second core starts.
    void perip_uart_enable(uint32_t perip)
    {
        g_perip_clk_en = g_perip_clk_en | perip | reg::dport::PERIP_UART_MEM;
        g_perip_rst_en = g_perip_rst_en & ~perip;
        r32(reg::dport::PERIP_CLK_EN) = g_perip_clk_en;
        r32(reg::dport::PERIP_RST_EN) = g_perip_rst_en;
    }

    constexpr uart_instance CONSOLE = uart_of(KICKOS_BOARD_CONSOLE_BASE);
    static_assert(CONSOLE.perip != 0u, "the board's console is not a UART of this chip");
    constexpr int CONSOLE_LINE = KICKOS_BOARD_CONSOLE_LINE_IRQ;
    static_assert(CONSOLE.line == CONSOLE_LINE, "the console's line is its UART's");

    // UART0 on the pads the ROM boots it on, at the baud it leaves: a console the kernel only
    // re-times when APB doubles.
    constexpr bool CONSOLE_FROM_ROM = CONSOLE.base == mmap::UART0_BASE
                                      and KICKOS_BOARD_CONSOLE_TX_SELECT == 0
                                      and KICKOS_BOARD_CONSOLE_RX_SELECT == 0;

    void cache_flush(uintptr_t ctrl)
    {
        r32(ctrl) &= ~reg::cache::FLUSH_ENA;
        r32(ctrl) |= reg::cache::FLUSH_ENA;
        while ((r32(ctrl) & reg::cache::FLUSH_DONE) == 0u)
        {
        }
        r32(ctrl) &= ~reg::cache::FLUSH_ENA;
    }

    void mmu_write(uint32_t entry, uint32_t value)
    {
        r32(reg::cache::MMU_TABLE + 4u * entry) = value;
    }

    // Every image's text, mapped from flash on each core that runs threads. The ROM hands over
    // with the PRO cache ON, having loaded the image through it, so it is closed before its table
    // is rewritten. Runs once, with one core up and nothing yet run from flash.
    void flash_text_map()
    {
        namespace c = reg::cache;
        namespace m = kickos::esp32::flash_mmu;
        uint32_t const modes = c::SINGLE_IRAM_ENA | c::DRAM_SPLIT | c::DRAM_HL;
        r32(c::PRO_CTRL) &= ~c::ENABLE;
        r32(c::APP_CTRL) &= ~c::ENABLE;
        cache_flush(c::PRO_CTRL);
        r32(c::PRO_CTRL) &= ~modes;
        r32(c::APP_CTRL) &= ~modes;

        for (uint32_t e = 0; e < m::APP_FIRST; e++)
        {
            mmu_write(e, m::INVALID);
        }
        // MMU_IA_CLR must be set while the APP half is written and cleared after; a pulse of it
        // alone invalidates a core's whole table. The TRM leaves the bit undescribed; the
        // sequence is from bootloader_support/src/esp32/bootloader_esp32.c.
        r32(c::APP_CTRL1) |= c::MMU_IA_CLR;
        for (uint32_t e = m::APP_FIRST; e < m::ENTRIES; e++)
        {
            mmu_write(e, m::INVALID);
        }
        r32(c::APP_CTRL1) &= ~c::MMU_IA_CLR;

        uint32_t const start = reinterpret_cast<uint32_t>(__kickos_esp32_flash_text_start);
        uint32_t const load = reinterpret_cast<uint32_t>(__kickos_esp32_flash_text_load);
        uint32_t const end = reinterpret_cast<uint32_t>(__kickos_esp32_flash_text_end);
        if (not m::map_text(KICKOS_NUM_CORES, start, end, load, mmu_write))
        {
            // The link ASSERT on the span's end makes this unreachable.
            while (true)
            {
            }
        }

        r32(c::MUX_MODE) = c::MUX_MODE_SPLIT;
        r32(c::PRO_CTRL1) = c::MASK_ALL & ~c::MASK_IRAM0;
#if KICKOS_NUM_CORES > 1
        r32(c::APP_CTRL1) = c::MASK_ALL & ~c::MASK_IRAM0;
#endif
        r32(c::SPI0_CACHE_FCTRL) |= c::SPI0_CACHE_REQ_EN;
        r32(c::PRO_CTRL) |= c::ENABLE;
    }

#if KICKOS_NUM_CORES > 1
    // Sized far over: an expiry means the mechanism failed, not that a core was slow.
    constexpr uint64_t ESP32_ARRIVAL_WAIT_NS = 1000ull * 1000ull * 1000ull;

    char const NO_ARRIVE[] = "KickOS: esp32 APP_CPU released and never arrived, core %x\n";
#endif

    // Point ONE core's matrix bank at `cpu_int` for `source` and sink it in every other
    // core's bank. The banks are independent (TRM v5.8 8.1), so a source left mapped in both
    // is taken by both. The sink write is what disconnects the core a previous route named;
    // against a map register's reset value of 16, itself one of the six sinks (the shared
    // map-register diagram, p.262), it changes nothing.
    void route_source(uint32_t source, uint32_t core, uint32_t cpu_int)
    {
        uint32_t pro = reg::dport::INTR_MAP_SINK;
        uint32_t app = reg::dport::INTR_MAP_SINK;
        if (core == 0u)
        {
            pro = cpu_int;
        }
        else
        {
            app = cpu_int;
        }
        r32(reg::dport::pro_intr_map(source)) = pro;
        r32(reg::dport::app_intr_map(source)) = app;
    }

    // The ROM leaves the RTC WDT and both TIMG MWDTs armed, each resetting the part within
    // seconds. Clearing WDT_EN alone is not enough: FLASHBOOT_MOD_EN arms an independent
    // flash-boot watchdog. The classic ESP32 has no RTC super-watchdog (RTC_CNTL_SWD_* first
    // appears on the ESP32-S2).
    void timg_wdt_disable(uintptr_t base)
    {
        r32(base + reg::timg::WDTWPROTECT_OFF) = reg::timg::WDT_WKEY;
        r32(base + reg::timg::WDTCONFIG0_OFF) &= ~(reg::timg::WDT_EN | reg::timg::WDT_FLASHBOOT_MOD_EN);
        r32(base + reg::timg::WDTWPROTECT_OFF) = 0;
    }

    void wdt_disable()
    {
        r32(reg::rtc_cntl::WDTWPROTECT) = reg::rtc_cntl::WDT_WKEY;
        r32(reg::rtc_cntl::WDTCONFIG0) &= ~(reg::rtc_cntl::WDT_EN | reg::rtc_cntl::WDT_FLASHBOOT_MOD_EN);
        r32(reg::rtc_cntl::WDTWPROTECT) = 0;

        timg_wdt_disable(mmap::TIMG0_BASE);
        timg_wdt_disable(mmap::TIMG1_BASE);
    }

    // 240 MHz = 480 MHz BBPLL / 2. The BBPLL analog registers are NOT memory-mapped: they sit
    // on the internal reg-I2C bus, whose transaction lives in ROM (ROM_REGI2C_WRITE).

    // The BBPLL has no memory-mapped lock/ready bit. The barrier is a TIMG0 RTC calibration
    // for 0 slow cycles: RDY sets on the next RTC-slow edge, so the analog writes have
    // latched across the clock-domain crossing before the CPU moves onto the PLL.
    constexpr uintptr_t TIMG0_RTCCALICFG = mmap::TIMG0_BASE + reg::timg::RTCCALICFG_OFF;

    inline uint32_t rd_ccount()
    {
        uint32_t c;
        __asm volatile("rsr.ccount %0" : "=r"(c));
        return c;
    }

    // CCOUNT ticks at the CPU clock: `mhz` must be the clock live at the call site.
    inline void delay_us(uint32_t us, uint32_t mhz)
    {
        uint32_t start = rd_ccount();
        uint32_t want = us * mhz;
        while ((rd_ccount() - start) < want)
        {
        }
    }

    // _regi2c_impl_write(block, host_id, reg_add, data), a windowed-ABI ROM routine. Its
    // address and the BBPLL writes below are ESP-IDF's, not the TRM's (regs/system.h).
    constexpr uintptr_t ROM_REGI2C_WRITE = 0x400041A4u;

    void bbpll_write(uint8_t reg_add, uint8_t data)
    {
        auto rom_regi2c_write =
            reinterpret_cast<void (*)(uint8_t, uint8_t, uint8_t, uint8_t)>(ROM_REGI2C_WRITE);
        rom_regi2c_write(reg::system::I2C_BBPLL, reg::system::I2C_BBPLL_HOSTID, reg_add, data);
    }

    // Bounded: if RDY never sets (slow clock stopped), the caller's fixed settle delay
    // still covers it.
    void wait_slow_cycle()
    {
        r32(TIMG0_RTCCALICFG) = 0;                       // CLK_SEL=RTC_SLOW, MAX=0, clear RDY/START
        r32(TIMG0_RTCCALICFG) = reg::timg::CALI_START;   // RDY sets on the next slow edge
        for (uint32_t i = 0; i < 200000u; i++)
        {
            if ((r32(TIMG0_RTCCALICFG) & reg::timg::CALI_RDY) != 0)
            {
                return;
            }
        }
    }

    void clock_init_240mhz()
    {
        r32(reg::system::ANA_CONFIG) |= reg::system::ANA_CONFIG_ALL_GATES;
        r32(reg::system::ANA_CONFIG) &= ~reg::system::ANA_CONFIG_BBPLL_GATE;

        r32(reg::rtc_cntl::OPTIONS0) &= ~reg::rtc_cntl::BIAS_I2C_FORCE_PD;
        r32(reg::rtc_cntl::OPTIONS0) &= ~(reg::rtc_cntl::BB_I2C_FORCE_PD |
                                          reg::rtc_cntl::BBPLL_FORCE_PD |
                                          reg::rtc_cntl::BBPLL_I2C_FORCE_PD);
        wait_slow_cycle(); // the power-up must latch before the reg-I2C config writes

        bbpll_write(0, 0x18);  // IR_CAL_DELAY
        bbpll_write(1, 0x20);  // IR_CAL_EXT_CAP
        bbpll_write(4, 0x9A);  // OC_ENB_FCAL
        bbpll_write(10, 0x00); // OC_ENB_VCON
        bbpll_write(12, 0x00); // BBADC_CAL_7_0

        // Raise core voltage to 1.25 V BEFORE locking the PLL: 240 MHz is unstable at
        // the XTAL-boot voltage. Still on the 40 MHz XTAL here, so 40 cyc/us.
        uint32_t dbias = r32(reg::rtc_cntl::DBIAS_REG);
        dbias &= ~(reg::rtc_cntl::DIG_DBIAS_MASK << reg::rtc_cntl::DIG_DBIAS_SHIFT);
        dbias |= reg::rtc_cntl::DIG_DBIAS_1V25 << reg::rtc_cntl::DIG_DBIAS_SHIFT;
        r32(reg::rtc_cntl::DBIAS_REG) = dbias;
        delay_us(3, 40);

        // 480 MHz from the 40 MHz crystal: div_ref=0, div7_0=28, OC_DCUR=(bw=3)<<6|(dcur=6).
        bbpll_write(11, 0xC3); // ENDIV5    (480 MHz)
        bbpll_write(9, 0x74);  // BBADC_DSMP (480 MHz)
        bbpll_write(2, 0x00);  // OC_LREF
        bbpll_write(3, 28);    // OC_DIV_7_0
        bbpll_write(5, 0xC6);  // OC_DCUR
        delay_us(160, 40);     // PLL lock settle (no lock bit on this chip; conservative)
        wait_slow_cycle();     // config latched across the domain before the source flip

        // Ahead of the flip, which doubles APB and so the baud of whatever the ROM still has queued.
        if constexpr (CONSOLE_FROM_ROM)
        {
            arch_console_flush_sync();
        }

        // The 480/2 divider must be set before the source flips onto the PLL.
        r32(reg::dport::CPU_PER_CONF) = reg::dport::CPUPERIOD_SEL_240;
        uint32_t clk = r32(reg::rtc_cntl::CLK_CONF);
        clk &= ~(reg::rtc_cntl::SOC_CLK_SEL_MASK << reg::rtc_cntl::SOC_CLK_SEL_SHIFT);
        clk |= reg::rtc_cntl::SOC_CLK_SEL_PLL << reg::rtc_cntl::SOC_CLK_SEL_SHIFT;
        r32(reg::rtc_cntl::CLK_CONF) = clk;

        // CCOUNT/CCOMPARE0 now tick at 240 MHz; arch_xtensa.cc's ns<->cycle math reads this
        // live.
        SystemCoreClock = reg::system::CPU_CLOCK_HZ;
        delay_us(30, 240);

        // APB doubled 40->80 MHz, so the ROM's UART0 divider now halves the baud.
        if constexpr (CONSOLE_FROM_ROM)
        {
            r32(con::CLKDIV) = reg::uart::clkdiv(reg::system::APB_CLOCK_HZ, reg::uart::CONSOLE_BAUD);
        }
    }

    // TIMG0 T0 is the monotonic clock, not the CCOUNT fallback (arch/xtensa/lx6): CCOUNT is
    // per core and unsynchronised, and its software-extended wrap is lost if not observed
    // within ~17.9 s at 240 MHz.
    constexpr uintptr_t TIMG0_T0CONFIG = mmap::TIMG0_BASE + reg::timg::T0CONFIG_OFF;
    constexpr uintptr_t TIMG0_T0LO = mmap::TIMG0_BASE + reg::timg::T0LO_OFF;
    constexpr uintptr_t TIMG0_T0HI = mmap::TIMG0_BASE + reg::timg::T0HI_OFF;
    constexpr uintptr_t TIMG0_T0UPDATE = mmap::TIMG0_BASE + reg::timg::T0UPDATE_OFF;
    constexpr uintptr_t TIMG0_T0LOADLO = mmap::TIMG0_BASE + reg::timg::T0LOADLO_OFF;
    constexpr uintptr_t TIMG0_T0LOADHI = mmap::TIMG0_BASE + reg::timg::T0LOADHI_OFF;
    constexpr uintptr_t TIMG0_T0LOAD = mmap::TIMG0_BASE + reg::timg::T0LOAD_OFF;

    // APB is 80 MHz on the PLL whatever the CPU divider. DIVIDER=2, not 1: the field
    // special-cases 0 and 1.
    constexpr uint32_t TIMG_HZ = reg::system::APB_CLOCK_HZ / reg::timg::DIVIDER;

    constexpr uint64_t TIMG_NS_MULT = kickos::arch_clk_recip_q32(TIMG_HZ);

    void timg_clock_init()
    {
        // After clock_init_240mhz: on the 40 MHz XTAL APB the counter ticks at half rate.
        r32(TIMG0_T0CONFIG) = reg::timg::T0_INCREASE | (reg::timg::DIVIDER << reg::timg::T0_DIVIDER_SHIFT);
        r32(TIMG0_T0LOADLO) = 0;
        r32(TIMG0_T0LOADHI) = 0;
        r32(TIMG0_T0LOAD) = 1; // any write loads the counter from {LOADHI,LOADLO} = 0
        r32(TIMG0_T0CONFIG) =
            reg::timg::T0_EN | reg::timg::T0_INCREASE | (reg::timg::DIVIDER << reg::timg::T0_DIVIDER_SHIFT);
    }

    // The live counter is read through a latch: write T0UPDATE, then read LO and HI; a read
    // without it is stale. On the classic ESP32 T0UPDATE has no ready bit, so one write
    // latches synchronously.
    //
    // The shadow is one resource for both CPUs: a peer's UPDATE can land between this core's LO
    // and HI reads, and no local interrupt mask excludes it, tearing the pair across a low-word
    // rollover. A matching pair of HI reads means LO belongs to a latch carrying that HI. HI
    // advances once per 2^32 ticks, about 107 s at 40 MHz.
    uint64_t timg_ticks()
    {
        while (true)
        {
            r32(TIMG0_T0UPDATE) = 1;
            uint32_t const hi1 = r32(TIMG0_T0HI);
            uint32_t const lo = r32(TIMG0_T0LO);
            uint32_t const hi2 = r32(TIMG0_T0HI);
            if (hi1 == hi2)
            {
                return (static_cast<uint64_t>(hi1) << 32) | lo;
            }
        }
    }

    // The window arch_console_reclaim rewrites: the console UART's 4 KiB slot (TRM Table
    // 3.3-6).
    constexpr uintptr_t CONSOLE_WIN_BASE = con::BASE;
    constexpr size_t CONSOLE_WIN_SIZE = KICKOS_BOARD_CONSOLE_SIZE;

    static_assert(reg::uart::OFF_INT_ENA < CONSOLE_WIN_SIZE
                      and reg::uart::OFF_INT_CLR < CONSOLE_WIN_SIZE
                      and reg::uart::OFF_CONF0 < CONSOLE_WIN_SIZE
                      and reg::uart::OFF_CONF1 < CONSOLE_WIN_SIZE
                      and reg::uart::OFF_CLKDIV < CONSOLE_WIN_SIZE
                      and reg::uart::OFF_FLOW_CONF < CONSOLE_WIN_SIZE
                      and reg::uart::OFF_IDLE_CONF < CONSOLE_WIN_SIZE
                      and reg::uart::OFF_RS485_CONF < CONSOLE_WIN_SIZE
                      and reg::uart::OFF_MEM_CONF < CONSOLE_WIN_SIZE,
                  "arch_console_reclaim writes outside the window it reports");

    constexpr uint32_t io_mux_word(uint32_t select)
    {
        return (select << reg::gpio::MCU_SEL_S) | reg::gpio::FUN_DRV_2;
    }

    static_assert(KICKOS_BOARD_CONSOLE_TX_BIT < 34u, "GPIO34 and above are input-only");
    static_assert(reg::gpio::IO_MUX_OFF[KICKOS_BOARD_CONSOLE_TX_BIT] != 0u
                      and reg::gpio::IO_MUX_OFF[KICKOS_BOARD_CONSOLE_RX_BIT] != 0u,
                  "a console pin has no pad");

    // A pad on f2, its GPIO function, carries the UART's signal through the GPIO matrix; any
    // other function is the pad's own UART signal, with the matrix bypassed.
    void console_pins_init()
    {
        constexpr uint32_t tx = KICKOS_BOARD_CONSOLE_TX_BIT;
        constexpr uint32_t rx = KICKOS_BOARD_CONSOLE_RX_BIT;
        r32(mmap::IO_MUX_BASE + reg::gpio::IO_MUX_OFF[tx]) = io_mux_word(KICKOS_BOARD_CONSOLE_TX_SELECT);
        if constexpr (KICKOS_BOARD_CONSOLE_TX_SELECT == reg::gpio::MCU_SEL_GPIO)
        {
            r32(reg::gpio::func_out_sel_cfg(tx)) = CONSOLE.tx_signal;
        }
        r32(mmap::IO_MUX_BASE + reg::gpio::IO_MUX_OFF[rx]) =
            io_mux_word(KICKOS_BOARD_CONSOLE_RX_SELECT) | reg::gpio::FUN_IE;
        if constexpr (KICKOS_BOARD_CONSOLE_RX_SELECT == reg::gpio::MCU_SEL_GPIO)
        {
            r32(reg::gpio::func_in_sel_cfg(CONSOLE.rx_signal)) = rx | reg::gpio::SIG_IN_SEL;
        }
        else
        {
            r32(reg::gpio::func_in_sel_cfg(CONSOLE.rx_signal)) = 0u;
        }
    }

    // A UART the ROM left alone: its module out of reset, 8N1 at the console baud off the
    // 80 MHz APB, then its pads.
    void console_uart_init()
    {
        if constexpr (CONSOLE_FROM_ROM)
        {
            return;
        }
        perip_uart_enable(CONSOLE.perip);
        r32(con::CONF0) = reg::uart::CONF0_8N1 | reg::uart::CONF0_TXFIFO_RST | reg::uart::CONF0_RXFIFO_RST;
        r32(con::CONF0) = reg::uart::CONF0_8N1;
        r32(con::CLKDIV) = reg::uart::clkdiv(reg::system::APB_CLOCK_HZ, reg::uart::CONSOLE_BAUD);
        console_pins_init();
    }

    void console_irq_setup()
    {
        // The CPU interrupt is armed below while the ring is still unarmed, so a stale
        // ROM-enabled source would storm the level-1 dispatcher.
        r32(con::INT_ENA) = 0;
        r32(con::INT_CLR) = 0xFFFFFFFFu;

        uint32_t conf1 = r32(con::CONF1);
        conf1 &= ~(reg::uart::TXFIFO_EMPTY_THRHD_MASK << reg::uart::TXFIFO_EMPTY_THRHD_S);
        conf1 |= (reg::uart::TXFIFO_EMPTY_THRHD & reg::uart::TXFIFO_EMPTY_THRHD_MASK)
                 << reg::uart::TXFIFO_EMPTY_THRHD_S;
        r32(con::CONF1) = conf1;

    }

    // Every UART's source on its own CPU interrupt and logical line, so a driver granted a UART
    // claims and waits on that UART's line. A UART left clock-gated raises nothing.
    void uart_irq_setup()
    {
        for (uart_instance const& u : UARTS)
        {
            route_source(u.source, irq::DEVICE_CORE, u.cpu_int);
            kickos_lx6_bind_dev_int(static_cast<int>(u.cpu_int), u.line,
                                    static_cast<int>(irq::DEVICE_CORE));
        }
    }
}

extern "C"
{

// ISR context. Every sub-source of a UART shares its interrupt-matrix source and its CPU
// interrupt, which INTENABLE cannot split, so any asserted sub-source posts the UART's one line.
// INT_CLR is left to the block's owner: clearing here would consume latches it must see.
void kickos_lx6_dispatch_dev(int cpu_int)
{
    uint32_t const lines = kickos::esp::lines_to_post(UART_ROUTES, UART_COUNT,
                                                      1u << static_cast<unsigned>(cpu_int), ~0u);
    for (kickos::esp::UartRoute const& route : UART_ROUTES)
    {
        if ((lines & (1u << static_cast<unsigned>(route.line))) != 0u)
        {
            kickos_isr_irq(route.line);
        }
    }
}

#if KICKOS_NUM_CORES > 1
// Called with the line masked, possibly while its source asserts. Nothing is stranded on the
// core the source leaves only because the input is Level-Triggered (TRM v5.8 Table 8.3-2): that
// core's pending bit follows the input, where an Edge-Triggered one would stay latched.
void kickos_lx6_route_dev_int(int cpu_int, int core)
{
    constexpr uint32_t EDGE_INPUTS = (1u << 10) | (1u << 22) | (1u << 28) | (1u << 30);
    static_assert(((1u << irq::UART0_CPU_INT) & EDGE_INPUTS) == 0
                      and ((1u << irq::UART1_CPU_INT) & EDGE_INPUTS) == 0
                      and ((1u << irq::UART2_CPU_INT) & EDGE_INPUTS) == 0,
                  "a routed device line needs a Level-Triggered CPU input");
    for (uart_instance const& u : UARTS)
    {
        if (static_cast<int>(u.cpu_int) == cpu_int)
        {
            route_source(u.source, static_cast<uint32_t>(core), u.cpu_int);
        }
    }
}
#endif

void arch_console_reclaim_window(uintptr_t* base, size_t* size)
{
    *base = CONSOLE_WIN_BASE;
    *size = CONSOLE_WIN_SIZE;
}

// Runs from kpanic_enter, possibly in a partial nested-fault state, after a userspace
// driver has owned the whole console UART window. Straight-line ABSOLUTE stores only: no reads
// of driver-mutable state, no loops, no baud derived from a clock the fault may have
// left wrong, and running it twice lands on the same registers.
// The pads are not restored: a task holds the console pins only where its composition names
// them.
void arch_console_reclaim(void)
{
    // Silence first. A stale enabled source would storm the level-1 handler through the
    // whole panic dump, and INT_ENA=0 makes every INT_ST bit read 0 whatever is latched.
    r32(con::INT_ENA) = 0;
    r32(con::INT_CLR) = 0xFFFFFFFFu;

    // The FIFOs' share of the UART RAM, ahead of the FIFO reset: at TX_SIZE 0 no byte leaves.
    r32(con::MEM_CONF) = reg::uart::MEM_CONF_DEFAULT;

    // Framing and clock select, plus a FIFO reset in the same absolute word so the dead
    // driver's queued bytes do not bury the dump. The two RST bits are R/W, not
    // self-clearing, so the second store is what releases them.
    r32(con::CONF0) =
        reg::uart::CONF0_8N1 | reg::uart::CONF0_TXFIFO_RST | reg::uart::CONF0_RXFIFO_RST;
    r32(con::CONF0) = reg::uart::CONF0_8N1;

    // Thresholds back to the bring-up values; also clears RX_TOUT_EN and RX_FLOW_EN,
    // the latter of which would gate TX on a CTS this board does not wire.
    r32(con::CONF1) =
        ((reg::uart::TXFIFO_EMPTY_THRHD & reg::uart::TXFIFO_EMPTY_THRHD_MASK)
         << reg::uart::TXFIFO_EMPTY_THRHD_S)
        | ((reg::uart::RXFIFO_FULL_THRHD & reg::uart::RXFIFO_FULL_THRHD_MASK)
           << reg::uart::RXFIFO_FULL_THRHD_S);

    r32(con::FLOW_CONF) = 0;                            // FORCE_XOFF stops the transmitter
    r32(con::RS485_CONF) = 0;                           // RS485 gates TX on a busy receiver
    r32(con::IDLE_CONF) = reg::uart::IDLE_CONF_DEFAULT; // TX_IDLE_NUM stretches to 1023 bit times

    // Baud off the fixed 80 MHz APB, the same constant folding clock_init_240mhz does.
    // SystemCoreClock is deliberately not consulted: it is writable state.
    r32(con::CLKDIV) = reg::uart::clkdiv(reg::system::APB_CLOCK_HZ, reg::uart::CONSOLE_BAUD);
}

}

namespace
{
    static_assert(KICKOS_BOARD_LED_BIT < 32u, "the LED's OUT and ENABLE bits are in the low GPIO bank's registers");

    constexpr uint32_t LED_BIT = 1u << KICKOS_BOARD_LED_BIT;

    constexpr uintptr_t led_out(bool level)
    {
        if (level)
        {
            return reg::gpio::OUT_W1TS;
        }
        return reg::gpio::OUT_W1TC;
    }

    constexpr bool LED_LIT = KICKOS_BOARD_LED_ACTIVE_LOW == 0;
}

extern "C"
{

void arch_diag_led_init(void)
{
    r32(reg::gpio::pin_reg(KICKOS_BOARD_LED_BIT)) = 0u;
    r32(reg::gpio::func_out_sel_cfg(KICKOS_BOARD_LED_BIT)) = reg::gpio::OUT_SEL_SIMPLE;
    r32(mmap::IO_MUX_BASE + reg::gpio::IO_MUX_OFF[KICKOS_BOARD_LED_BIT]) = reg::gpio::IO_MUX_GPIO_FUNC;
    r32(reg::gpio::ENABLE_W1TS) = LED_BIT;
    r32(led_out(not LED_LIT)) = LED_BIT;
}

void arch_diag_led_set(int on)
{
    if (on)
    {
        r32(led_out(LED_LIT)) = LED_BIT;
    }
    else
    {
        r32(led_out(not LED_LIT)) = LED_BIT;
    }
}

#define KICKOS_CHIP_PIN(id) \
    and (id) < sizeof(reg::gpio::IO_MUX_OFF) / sizeof(reg::gpio::IO_MUX_OFF[0]) and reg::gpio::IO_MUX_OFF[id] != 0u
static_assert(true KICKOS_CHIP_PINS(KICKOS_CHIP_PIN), "a pin of the chip file has no IO_MUX register");
#undef KICKOS_CHIP_PIN

// One-shot pin-function config (KOS_SYS_PINMUX_SET), the IO_MUX layer only: no GPIO-matrix
// routing. func is the raw IO_MUX_GPIOn word (MCU_SEL | drive | FUN_IE), written verbatim.
int arch_pinmux_set(uint32_t pin, uint32_t func)
{
    if ((func & ~reg::gpio::IO_MUX_FIELDS) != 0u)
    {
        return -KOS_EINVAL;
    }
    r32(mmap::IO_MUX_BASE + reg::gpio::IO_MUX_OFF[pin]) = func;
    return 0;
}

// Branch-clock oracle (arch.h): report the function clock feeding a peripheral block so a
// userspace driver derives its own divisor. RTC_CNTL and DPORT are reserved blocks, so the
// holder of a UART window cannot read the tree itself.
//
// This chip publishes no APB frequency and no crystal frequency. APB is specified only as a
// function of the CPU clock source (TRM v5.8 Table 7.2-4 p.169), and on the PLL branch it is
// 80 MHz for every CPUPERIOD_SEL, independent of the crystal. That branch is a genuine
// register-derived answer and it is the only one this returns.
//
// The XTAL and RC_FAST branches make APB equal to CPU_CLK, whose numerator is the crystal,
// and the crystal is readable from no register on this part (TRM section 7.2.2 p.167 gives
// only a 2..40 MHz range; there is no CLK_XTAL_FREQ field like the C6's). It can only be
// estimated against the untrimmed internal RC oscillator through the TIMG calibration unit,
// which is several percent out and would also collide with the bring-up's use of
// RTCCALICFG as a clock-domain barrier. APLL sits behind the analog reg-I2C bus. All three
// answer 0: a wrong branch clock silently garbles the wire.
uint32_t arch_periph_clock_hz(uintptr_t base)
{
    if (uart_find(base) == nullptr)
    {
        return 0;
    }
    uint32_t const sel = (r32(reg::rtc_cntl::CLK_CONF) >> reg::rtc_cntl::SOC_CLK_SEL_SHIFT)
                         & reg::rtc_cntl::SOC_CLK_SEL_MASK;
    if (sel != reg::rtc_cntl::SOC_CLK_SEL_PLL)
    {
        return 0;
    }
    return reg::system::APB_CLOCK_HZ;
}

// A UART other than the console, out of its module reset with its clock on. Must stay in this
// TU: arch_init anchors it, and anywhere else the arch/common fallback answers first.
int arch_periph_enable(uintptr_t base)
{
    if (base == CONSOLE.base)
    {
        return -KOS_EBUSY;
    }
    uart_instance const* const u = uart_find(base);
    if (u == nullptr)
    {
        return -KOS_ENOTSUP;
    }
    perip_uart_enable(u->perip);
    return 0;
}

#if KICKOS_NUM_CORES > 1
// PRID (Special Register 235) is loaded from pins, and the ISA states only that a processor's
// value is TYPICALLY 0..NPROCESSORS-1. This die's two are neither, and the TRM documents no
// per-core identity register: PRO_CPU reads 0x0000cdcd and APP_CPU 0x0000abab, measured on
// silicon.
//
// Refuses an unknown value: the kernel indexes per-core arrays with the answer. It parks
// instead of reporting because a secondary reaches this before its console exists.
uint32_t arch_cpu_id(void)
{
    constexpr uint32_t PRID_PRO_CPU = 0x0000cdcdu;
    constexpr uint32_t PRID_APP_CPU = 0x0000ababu;

    // Pins the assembly core index, which extracts one bit of PRID (chip_cpuid.h), against
    // these two values.
    static_assert(((PRID_PRO_CPU >> KICKOS_CHIP_CPUID_PRID_BIT) & 1u) == 0u,
                  "the assembly core index reads core 0 out of this bit of PRID");
    static_assert(((PRID_APP_CPU >> KICKOS_CHIP_CPUID_PRID_BIT) & 1u) == 1u,
                  "the assembly core index reads core 1 out of this bit of PRID");

    uint32_t prid = 0;
    __asm volatile("rsr.prid %0" : "=a"(prid));
    if (prid == PRID_PRO_CPU)
    {
        return 0u;
    }
    if (prid == PRID_APP_CPU)
    {
        return 1u;
    }
    while (true)
    {
        // waiti 15, never waiti 0: waiti writes PS.INTLEVEL from its immediate.
        __asm volatile("waiti 15");
    }
}
#endif

#if KICKOS_NUM_CORES > 1
// Release APP_CPU and WAIT FOR IT TO ARRIVE. Returns the number of cores that arrived,
// counting this one.
//
// Six writes are needed, not two: the clock gate resets closed, and the software stall is
// split across two RTC_CNTL registers whose release value the manual never states, only the
// value that stalls.
//
// Released is not arrived: every write below can succeed against a core that then executes
// nothing useful. The release ends in a bounded wait on a byte the far core writes only once
// it has seated its own vectors, coprocessor, mask and doorbell route.
uint32_t kickos_esp32_release_secondaries(void)
{
    uint32_t const entry = reinterpret_cast<uint32_t>(&_kickos_lx6_core1_entry);

    // APP_CPU's cache before APP_CPU runs: every thread it takes may fetch task text from flash.
    cache_flush(reg::cache::APP_CTRL);
    r32(reg::cache::APP_CTRL) |= reg::cache::ENABLE;

    // 1. The boot address the ROM jumps to (Register 12.8).
    r32(reg::dport::APPCPU_CTRL_D) = entry;
    // 2 and 3. The software stall, both halves (Registers 9.1 and 9.34).
    r32(reg::rtc_cntl::OPTIONS0) =
        r32(reg::rtc_cntl::OPTIONS0) & ~reg::rtc_cntl::SW_STALL_APPCPU_C0_MASK;
    r32(reg::rtc_cntl::SW_CPU_STALL) =
        r32(reg::rtc_cntl::SW_CPU_STALL) & ~reg::rtc_cntl::SW_STALL_APPCPU_C1_MASK;
    // 4. The clock gate, which resets CLOSED (Register 12.6).
    r32(reg::dport::APPCPU_CTRL_B) = r32(reg::dport::APPCPU_CTRL_B) | reg::dport::APPCPU_CLKGATE_EN;
    // 5. Runstall (Register 12.7).
    r32(reg::dport::APPCPU_CTRL_C) = r32(reg::dport::APPCPU_CTRL_C) & ~reg::dport::APPCPU_RUNSTALL;
    // 6. Reset, asserted then released (Register 12.5, which resets ASSERTED).
    r32(reg::dport::APPCPU_CTRL_A) = r32(reg::dport::APPCPU_CTRL_A) | reg::dport::APPCPU_RESETTING;
    r32(reg::dport::APPCPU_CTRL_A) = r32(reg::dport::APPCPU_CTRL_A) & ~reg::dport::APPCPU_RESETTING;

    uint32_t arrived = 1; // this core
    for (uint32_t core = 1; core < KICKOS_NUM_CORES; core++)
    {
        uint64_t const deadline = arch_clock_now() + ESP32_ARRIVAL_WAIT_NS;
        while (kickos_lx6_core_arrived(core) == 0u)
        {
            if (arch_clock_now() > deadline)
            {
                kpanic_enter();
                kickos::kprintf(NO_ARRIVE, core);
                kfault_terminate();
            }
        }
        arrived++;
    }
    return arrived;
}
#endif

void arch_init(void)
{
    wdt_disable();
    clock_init_240mhz();
    perip_seed();
    // AFTER the PLL, its divider being off APB, and ahead of kickos_lx6_init's refusal.
    console_uart_init();
    timg_clock_init();   // AFTER the PLL: its rate is off APB
    kickos_lx6_init();
    console_irq_setup();
    uart_irq_setup();
#if KICKOS_NUM_CORES > 1
    // After the console is routed, so the release can report.
    uint32_t const arrived = kickos_esp32_release_secondaries();
    kickos::kprintf("# cores: %x arrived\n", arrived);
#if KICKOS_KERNEL_CORES > 1
    kickos_doorbell_reachable();
#endif
#if defined(KICKOS_WITNESS_DOORBELL) && KICKOS_WITNESS_DOORBELL
    // After arrival: the check needs every peer's route live and its mask open.
    kickos_doorbell_boot_check();
#endif
#endif
    for (uint32_t core = 0; core < KICKOS_NUM_CORES; core++)
    {
        kickos::kprintf("# atomctl: core %x 0x%x\n", static_cast<unsigned>(core),
                        static_cast<unsigned>(kickos_lx6_atomctl_read(core)));
    }
}

uint64_t arch_clock_now(void)
{
    uint64_t ticks = timg_ticks();
    return kickos::arch_clk_mul_q32(ticks, TIMG_NS_MULT);
}

// TIMG0 T0, not CCOUNT: a cross-core trace needs one time base. The decoder derives the rate
// from the SESSION record, which carries this tick beside an arch_clock_now anchor.
uint32_t arch_trace_now(void)
{
    return static_cast<uint32_t>(timg_ticks());
}

bool arch_console_write_sync(char const* buf, size_t n)
{
    return kickos::espuart::console::write_sync(buf, n);
}

// Block until the console UART is transmission-complete. STATUS.TXFIFO_CNT reaching 0 is only
// buffer-empty and leaves up to one frame still clocking out of the shifter;
// STATUS.ST_UTX_OUT is the transmitter state machine itself, idle only at its TX_IDLE
// encoding (TRM Register 19.8).
void arch_console_flush_sync(void)
{
    uint32_t spin = 0;
    while (true)
    {
        uint32_t const status = r32(con::STATUS);
        uint32_t const queued = (status >> reg::uart::TXFIFO_CNT_S) & reg::uart::TXFIFO_CNT_MASK;
        uint32_t const tx_fsm = (status >> reg::uart::ST_UTX_OUT_S) & reg::uart::ST_UTX_OUT_MASK;
        if (queued == 0 and tx_fsm == reg::uart::ST_UTX_OUT_IDLE)
        {
            return;
        }
        if (++spin > KICKOS_POLL_SPIN_MAX)
        {
            return; // bounded, as arch.h requires: a wedged UART drops the tail, never hangs
        }
    }
}

console_tx_backend const* arch_console_tx_backend(int* irq_line)
{
    *irq_line = CONSOLE_LINE;
    return &kickos::espuart::console::backend;
}

int arch_reboot(uint32_t outcome)
{
    if (outcome != KOS_SHUTDOWN_REBOOT)
    {
        return -KOS_ENOSYS;
    }
    __asm volatile("rsil a0, 15" ::: "a0", "memory");
    r32(reg::rtc_cntl::OPTIONS0) |= reg::rtc_cntl::SW_SYS_RST;
    kickos::arch::reset_settle();
    kickos::arch::reboot_failed(kickos::diag::kResetNotTaken);
}

void arch_shutdown(int status)
{
    (void)status;
    // WAITI writes PS.INTLEVEL from its immediate: 15, not 0, or it unmasks what rsil masked.
    __asm volatile("rsil a0, 15" ::: "a0", "memory");
    while (true)
    {
        __asm volatile("waiti 15");
    }
}

void Reset_Handler(void)
{
    // The image links .data at its VMA, so LMA == VMA and this loop is a no-op.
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
    flash_text_map();
    kickos_crt_images_data();
    kickos_crt_tail();
}

}
