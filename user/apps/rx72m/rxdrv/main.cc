// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// RX72M (RXv3) LED6 blink: per-task peripheral isolation on the RX MPU, which is CPU-side and
// checks every user-mode access to the whole address space, the SFR aperture included (UM
// r01uh0804ej0120 sec.17.1, Table 17.1). The task's entry opens P80 through the GPIO class,
// probes kos_periph_enable as the window's holder, drives and reads back LED6 through the port
// window its composition grants, and has a std::thread, passed nothing, drive it through the same
// window. Then the poker, a task holding no window (poke.cc), probes the same call and writes the
// console pin's function select in the MPC, which nothing grants: the fault kills it.
//
// LED6 is P80, active-low (board UM r12uz0098ej0110 Table 5-9).

#include "rxdrv.h"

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
#error "rxdrv requires enforcement: build the board's base variant, not its flat one"
#endif

using namespace rxdrv;

namespace
{
    constexpr uint32_t WINDOW_BYTES = 0x50u;

    // arch_pinmux_set `func` word, mirrored from arch/rx/chip/rx72m/regs/mpc.h: [6:0] the PmnPFS
    // byte but its ASEL bit, [8] the PORTm.PMR bit value, [9] arm the PFS write.
    constexpr uint32_t PINMUX_PMR = 1u << 8;
    constexpr uint32_t PINMUX_PFS_EN = 1u << 9;
    constexpr uint32_t PFS_ASEL = 0x80u;     // the ADC's or the DAC's pin

    constexpr int DRIVER_BLINKS = 10;
    constexpr uint64_t HALF_PERIOD_NS = 250000000ull;
    constexpr int64_t SETTLE_NS = 1000000;

    // Static: a thread's stack is its own. Bit 1 is the pad read after the set, bit 0 after the
    // clear.
    struct kos_gpio g_led6;
    int g_sibling_pad = -1;

    void sibling_drive()
    {
        kos_gpio_set(&g_led6, g_led6.mask);
        kos_sleep_for(kos_ns(SETTLE_NS));
        int const hi = static_cast<int>(kos_gpio_read(&g_led6));
        kos_gpio_clear(&g_led6, g_led6.mask);
        kos_sleep_for(kos_ns(SETTLE_NS));
        int const lo = static_cast<int>(kos_gpio_read(&g_led6));
        kos_gpio_set(&g_led6, g_led6.mask);
        g_sibling_pad = (hi << 1) | lo;
    }
}

int main(int, char**)
{
    kos_window_t const window = kos_grant_mmio("/raw/port");
    uintptr_t const win = reinterpret_cast<uintptr_t>(kos_window_addr(window));
    if (win == 0u or kos_window_size(window) < WINDOW_BYTES)
    {
        kos::print("[rxdrv] ERROR: no /raw/port window\n");
        exit(1);
    }

    // It starts high, the LED off.
    struct kos_gpio_mode mode = {};
    mode.direction = KOS_GPIO_OUTPUT;
    mode.level = 1;
    int const opened = kos_gpio_open(&g_led6, "/dev/gpio0", &mode);
    char m[64];
    ksnprintf(m, sizeof(m), "[rxdrv] gpio P80 open rc %d\n", opened);
    kos::print(m);
    if (opened != 0)
    {
        exit(1);
    }
    // If this refusal ever broke, this very write would dark the console, so a run stopping here
    // is itself the failure.
    int const owned = kos_pinmux_set(KICKOS_PIN_PB1, PINMUX_PFS_EN | PFS_PSEL_HIZ);
    if (owned == -KOS_EACCES)
    {
        kos::print("[rxdrv] pinmux PB1/TXD6 refused (-KOS_EACCES): the task does not hold the console pin\n");
    }
    else
    {
        ksnprintf(m, sizeof(m), "[rxdrv] ERROR: PB1/TXD6 not refused, rc %d\n", owned);
        kos::print(m);
    }
    // PMR alone would hand the pin to the function an earlier holder left in PmnPFS.
    int const no_select = kos_pinmux_set(KICKOS_PIN_P80, PINMUX_PMR);
    if (no_select == -KOS_EINVAL)
    {
        kos::print("[rxdrv] pinmux P80 PMR without PSEL refused (-KOS_EINVAL)\n");
    }
    else
    {
        ksnprintf(m, sizeof(m), "[rxdrv] ERROR: PMR without PSEL answered rc %d\n", no_select);
        kos::print(m);
    }
    verdict("pinmux P80 ASEL", kos_pinmux_set(KICKOS_PIN_P80, PINMUX_PFS_EN | PFS_ASEL), -KOS_EINVAL);

    // The holder reaches arch_periph_enable, which has nothing to gate on the port block.
    verdict("periph_enable holder", kos_periph_enable(kos_window_index(window)), 0);

    // The same again, on a pin that already drives.
    verdict("gpio config", kos_gpio_config(&g_led6, g_led6.mask, &mode), 0);
    kos::print("[rxdrv] blinking LED6 (P80) via the port window\n");

    // The read is of the pad, not of the latch (UM sec.22.3.3): the console-visible proof the pin moved.
    bool ok = true;
    for (int i = 0; i < DRIVER_BLINKS; i++)
    {
        kos_gpio_clear(&g_led6, g_led6.mask);
        kos_sleep_for(kos_ns(HALF_PERIOD_NS));
        int const lo = static_cast<int>(kos_gpio_read(&g_led6));
        kos_gpio_set(&g_led6, g_led6.mask);
        kos_sleep_for(kos_ns(HALF_PERIOD_NS));
        int const hi = static_cast<int>(kos_gpio_read(&g_led6));

        char s[64];
        ksnprintf(s, sizeof(s), "[rxdrv] blink %d pad=0/%d pad=1/%d\n", i + 1, lo, hi);
        kos::print(s);
        if (lo != 0 or hi != 1)
        {
            ok = false;
        }
    }
    if (ok)
    {
        kos::print("[rxdrv] PASS (pad tracked the drive on every cycle)\n");
    }
    else
    {
        kos::print("[rxdrv] FAIL (pad did not track the drive)\n");
    }

    std::thread sibling(sibling_drive);
    sibling.join();
    verdict("std::thread drives the pad", g_sibling_pad, 2);

    char place[12];
    ksnprintf(place, sizeof(place), "%x", static_cast<unsigned>(kos_window_index(window)));
    char const* const argv[] = {"rxpoke", place, nullptr};
    kos_task_params params = {};
    params.argv = argv;
    kos_task_t poker = KOS_TASK_NONE;
    int const created = kickos::apps::create_peer("rxdrv_poke", params, &poker);
    if (created != 0)
    {
        ksnprintf(m, sizeof(m), "[rxdrv] ERROR: poker create rc %d\n", created);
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
