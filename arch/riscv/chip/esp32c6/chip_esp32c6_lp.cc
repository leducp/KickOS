// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// ESP32-C6 LP node (RV32IMAC, M mode only), running from node 1's HP-SRAM slice; HP loads the
// LP SRAM reset vector and wakes it through PMU.

#include <kickos/arch/arch.h>
#include "crt_tail.h"
#include <kickos/io/mmio.h>

#if KICKOS_RV32_LP

#if defined(KICKOS_AMP_CONSOLE_UART)
#error "KICKOS_AMP_CONSOLES gives the ESP32-C6 LP node a UART, and it drives none: name it none"
#endif

#include <kickos/arch/clk_q32.h>
#include <kickos/sys/atomic.h>

#include "lp_rtc_arm.h"

#include <stdint.h>

extern "C"
{
    void kickos_rv32_init(void);
    extern uint32_t _sidata, _sdata, _edata, _sbss, _ebss;
    uint32_t SystemCoreClock = 20000000u;
    extern kickos::Atomic<uint32_t, kickos::Order::RELAXED> kickos_c6_amp_rtc_hz;
}

namespace
{
    constexpr uintptr_t RTC = 0x600B0C00u;
    // Fixed for the node's life: HP publishes the rate once, before it wakes the node.
    uint64_t g_rtc_ns_q32 = 0;
    uint64_t g_rtc_ticks_q64 = 0;

    struct Rtc
    {
        arch_irq_state_t mask() { return arch_irq_save(); }
        void unmask(arch_irq_state_t state) { arch_irq_restore(state); }
        void latch() { r32(RTC + 0x10u) |= 1u << 28; }
        uint32_t low() { return r32(RTC + 0x14u); }
        uint32_t high() { return r32(RTC + 0x18u); }
    };

    uint64_t rtc_ticks()
    {
        Rtc rtc;
        return kickos::esp32c6::lp_rtc::count(rtc);
    }
}

extern "C"
{
int arch_rv_has_mcounteren(void) { return 0; }

void arch_amp_release_peers(void) {}

void arch_init(void)
{
    r32(RTC + 0x0Cu) = 0;
    r32(RTC + 0x44u) = 1u << 31;
    r32(RTC + 0x40u) |= 1u << 31;
    uint32_t const hz = kickos_c6_amp_rtc_hz;
    g_rtc_ns_q32 = kickos::arch_clk_recip_q32(hz);
    g_rtc_ticks_q64 = kickos::esp32c6::lp_rtc::ticks_per_ns_q64(hz);
    kickos_rv32_init();
}

uint64_t arch_clock_now(void)
{
    return kickos::arch_clk_mul_q32(rtc_ticks(), g_rtc_ns_q32);
}

void arch_timer_arm(uint64_t deadline_ns)
{
    (void)kickos::esp32c6::lp_rtc::arm(
        kickos::esp32c6::lp_rtc::ticks_of(deadline_ns, g_rtc_ticks_q64),
        [](uint64_t target) {
            r32(RTC + 0x0Cu) = 0;
            r32(RTC + 0x08u) = static_cast<uint32_t>(target);
            r32(RTC + 0x0Cu) = (1u << 31) | static_cast<uint32_t>((target >> 32) & 0xFFFFu);
        },
        rtc_ticks);
}

void arch_timer_disarm(void)
{
    r32(RTC + 0x0Cu) = 0;
    r32(RTC + 0x44u) = 1u << 31;
}

// No LP UART: witnesses travel through the shared AMP diagnostic and app records, which HP reports.
bool arch_console_write_sync(char const*, size_t)
{
    return true;
}

void arch_shutdown(int)
{
    __asm volatile("csrci mstatus, 0x8" ::: "memory");
    while (true)
    {
        __asm volatile("wfi");
    }
}

void Reset_Handler(void)
{
    for (uint32_t* p = &_sdata, *s = &_sidata; p < &_edata;)
    {
        *p++ = *s++;
    }
    for (uint32_t* p = &_sbss; p < &_ebss; p++)
    {
        *p = 0;
    }
    kickos_crt_images_data();
    kickos_crt_tail();
}
}

#endif
