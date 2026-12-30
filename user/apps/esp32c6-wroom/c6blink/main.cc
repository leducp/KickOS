// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// ESP32-C6 GPIO10 blink: per-task peripheral isolation on RISC-V PMP. A U-mode access to an HP
// peripheral passes PMP first, then the bus-side APM (TRM 16.1), and only PMP traps: an APM denial
// reads 0 or drops the write and raises a separate interrupt (TRM 16.5). The task's entry opens
// GPIO10 through the GPIO class, probes kos_periph_enable as the window's holder, drives and reads
// back the pad through the 64-byte pin bank its composition grants, is refused as a pad's signal
// the CPU's dedicated-GPIO outputs and UART1's, which it does not hold, and has a std::thread, passed
// nothing, drive the pad through the same bank. Then the poker, a task holding no window (poke.cc),
// probes the same call and writes GPIO10's matrix out-sel, the escalation surface kos_pinmux_set
// owns, in the same block but outside the window: PMP kills it.

#include "c6blink.h"

#include <kickos/apps/peer_run.h>
#include <kickos/chip_limits.h>
#include <kickos/driver/gpio.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/libc/fmt.h>

#include <stdint.h>
#include <stdlib.h>

#include <thread>

// Without enforcement the ungranted write lands and prints an isolation-failure line.
#if !KICKOS_HAVE_MPU
#error "c6blink requires enforcement: build the board's base variant, not its flat one"
#endif

using namespace c6blink;

namespace
{
    // arch_pinmux_set `func` word, as arch/common/esp_pinmux.h states it: [15:7] the IO_MUX_GPIOn_REG
    // word (Reg 7.20), [23] arm the matrix output signal in [31:24], [1] arm the input signal in
    // [22:16].
    constexpr uint32_t IO_MUX_MCU_SEL_GPIO = 1u << 12;
    constexpr uint32_t IO_MUX_FUN_DRV_2 = 2u << 10;
    constexpr uint32_t IO_MUX_FUN_IE = 1u << 9; // pad input path, for the GPIO_IN readback
    constexpr uint32_t PINMUX_MATRIX_EN = 1u << 23;
    constexpr uint32_t PINMUX_OUT_SEL_S = 24;
    // cpu_gpio_out0 and _out7 (TRM Table 7.11-1, p.258), driven by any U-mode thread through the
    // CPU's dedicated-GPIO CSRs.
    constexpr uint32_t OUT_SEL_CPU_GPIO_FIRST = 28u;
    constexpr uint32_t OUT_SEL_CPU_GPIO_LAST = 35u;
    constexpr uint32_t OUT_SEL_U1TXD = 9u;
    constexpr uint32_t PINMUX_IN_ROUTE = 1u << 1;
    constexpr uint32_t PINMUX_IN_SEL_S = 16;
    constexpr uint32_t IN_SEL_U1RXD = 9u;

    // GPIO10 is a non-strapping header pin (strapping 8/9/15, USB-JTAG 12/13, console 16/17).
    constexpr int BLINK_PIN = 10;
    constexpr uint32_t WINDOW_BYTES = 0x40u;
    // GPIO_FUNCn_OUT_SEL_CFG (Reg 7.13), past the pin bank in the same block.
    constexpr uintptr_t OUT_SEL_OFFSET = 0x554u + 4u * BLINK_PIN;

    constexpr int DRIVER_BLINKS = 10;
    constexpr uint64_t HALF_PERIOD_NS = 250000000ull;
    constexpr int64_t SETTLE_NS = 1000000;

    // Static: a thread's stack is its own. Bit 1 is the pad read after the set, bit 0 after the
    // clear.
    struct kos_gpio g_led;
    int g_sibling_pad = -1;

    void sibling_drive()
    {
        kos_gpio_set(&g_led, g_led.mask);
        kos_sleep_for(kos_ns(SETTLE_NS));
        int const hi = static_cast<int>(kos_gpio_read(&g_led) >> BLINK_PIN);
        kos_gpio_clear(&g_led, g_led.mask);
        kos_sleep_for(kos_ns(SETTLE_NS));
        int const lo = static_cast<int>(kos_gpio_read(&g_led) >> BLINK_PIN);
        g_sibling_pad = (hi << 1) | lo;
    }
}

int main(int, char**)
{
    kos_window_t const window = kos_grant_mmio("/raw/gpio");
    uintptr_t const win = reinterpret_cast<uintptr_t>(kos_window_addr(window));
    if (win == 0u or kos_window_size(window) < WINDOW_BYTES)
    {
        kos::print("[c6blink] ERROR: no /raw/gpio window\n");
        exit(1);
    }

    struct kos_gpio_mode mode = {};
    mode.direction = KOS_GPIO_OUTPUT;
    int const opened = kos_gpio_open(&g_led, "/dev/gpio0", &mode);
    if (opened != 0)
    {
        char m[64];
        ksnprintf(m, sizeof(m), "[c6blink] ERROR: gpio open rc %d\n", opened);
        kos::print(m);
        exit(1);
    }

    // The holder passes possession and reaches arch_periph_enable: nothing to gate on GPIO.
    verdict("periph_enable holder", kos_periph_enable(kos_window_index(window)), 0);

    kos::print("[c6blink] blinking GPIO10 via the 64 B pin bank\n");

    // GPIO_IN is the pad, not the latch: on a bare header pin the only proof the pin moved.
    bool ok = true;
    for (int i = 0; i < DRIVER_BLINKS; i++)
    {
        kos_gpio_set(&g_led, g_led.mask);
        kos_sleep_for(kos_ns(HALF_PERIOD_NS));
        int const hi = static_cast<int>(kos_gpio_read(&g_led) >> BLINK_PIN);
        kos_gpio_clear(&g_led, g_led.mask);
        kos_sleep_for(kos_ns(HALF_PERIOD_NS));
        int const lo = static_cast<int>(kos_gpio_read(&g_led) >> BLINK_PIN);

        char s[64];
        ksnprintf(s, sizeof(s), "[c6blink] blink %d pad=1/%d pad=0/%d\n", i + 1, hi, lo);
        kos::print(s);
        if (hi != 1 or lo != 0)
        {
            ok = false;
        }
    }
    if (ok)
    {
        kos::print("[c6blink] PASS (pad tracked the drive on every cycle)\n");
    }
    else
    {
        kos::print("[c6blink] FAIL (pad did not track the drive)\n");
    }

    for (uint32_t const sel : {OUT_SEL_CPU_GPIO_FIRST, OUT_SEL_CPU_GPIO_LAST, OUT_SEL_U1TXD})
    {
        int want = -KOS_EINVAL;
        if (sel == OUT_SEL_U1TXD)
        {
            want = -KOS_EACCES;
        }
        char what[40];
        ksnprintf(what, sizeof(what), "pinmux out-sel %lu", static_cast<unsigned long>(sel));
        verdict(what,
                kos_pinmux_set(KICKOS_PIN_GPIO10,
                               IO_MUX_MCU_SEL_GPIO | IO_MUX_FUN_DRV_2 | PINMUX_MATRIX_EN | (sel << PINMUX_OUT_SEL_S)),
                want);
    }

    // An input signal is its device's too: UART1's RXD would hear this pad.
    verdict("pinmux in-sel 9",
            kos_pinmux_set(KICKOS_PIN_GPIO10, IO_MUX_MCU_SEL_GPIO | IO_MUX_FUN_IE | PINMUX_IN_ROUTE |
                                                  (IN_SEL_U1RXD << PINMUX_IN_SEL_S) | PINMUX_MATRIX_EN |
                                                  (OUT_SEL_SIMPLE << PINMUX_OUT_SEL_S)),
            -KOS_EACCES);

    // The pad on the matrix with no signal named would take the one an earlier holder left.
    verdict("pinmux no out-sel", kos_pinmux_set(KICKOS_PIN_GPIO10, IO_MUX_MCU_SEL_GPIO | IO_MUX_FUN_DRV_2),
            -KOS_EINVAL);

    std::thread sibling(sibling_drive);
    sibling.join();
    verdict("std::thread drives the pad", g_sibling_pad, 2);

    char out_sel[24];
    ksnprintf(out_sel, sizeof(out_sel), "%lx", static_cast<unsigned long>(win + OUT_SEL_OFFSET));
    char place[12];
    ksnprintf(place, sizeof(place), "%x", static_cast<unsigned>(kos_window_index(window)));
    char const* const argv[] = {"c6poke", out_sel, place, nullptr};
    kos_task_params params = {};
    params.argv = argv;
    kos_task_t poker = KOS_TASK_NONE;
    int const created = kickos::apps::create_peer("c6blink_poke", params, &poker);
    if (created != 0)
    {
        char m[48];
        ksnprintf(m, sizeof(m), "[c6blink] ERROR: poker create rc %d\n", created);
        kos::print(m);
        exit(1);
    }
    int status = 0;
    while (kickos::apps::wait_dead(poker, &status, std::chrono::seconds{1}) == -KOS_ETIMEDOUT)
    {
    }
    if (status != KOS_EXIT_FAULT)
    {
        exit(1);
    }
    return 0;
}
