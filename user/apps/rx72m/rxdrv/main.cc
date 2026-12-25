// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// RX72M (RXv3) LED6 blink: per-thread peripheral isolation on the RX MPU, which is CPU-side and
// checks every user-mode access to the whole address space, the SFR aperture included (UM
// r01uh0804ej0120 sec.17.1, Table 17.1). The task's entry opens P80 through the GPIO class,
// probes kos_periph_enable as the window's holder, drives and reads back LED6 through the port
// window its composition grants, then a child thread holding no window probes the same call and
// writes the console pin's function select in the MPC, which nothing grants: the fault kills the
// child and ends the task.
//
// LED6 is P80, active-low (board UM r12uz0098ej0110 Table 5-9).

#include <kickos/chip_limits.h>
#include <kickos/chip_mmap.h>
#include <kickos/driver/gpio.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/libc/fmt.h>

#include <stdint.h>
#include <stdlib.h>

// Without enforcement the ungranted write lands and prints an isolation-failure line.
#if !KICKOS_HAVE_MPU
#error "rxdrv requires enforcement: build the board's base variant, not its flat one"
#endif

namespace
{
    constexpr uint32_t WINDOW_BYTES = 0x50u;

    // arch_pinmux_set `func` word, mirrored from arch/rx/chip/rx72m/regs/mpc.h: [6:0] the PmnPFS
    // byte but its ASEL bit, [8] the PORTm.PMR bit value, [9] arm the PFS write.
    constexpr uint32_t PINMUX_PMR = 1u << 8;
    constexpr uint32_t PINMUX_PFS_EN = 1u << 9;
    constexpr uint32_t PFS_PSEL_HIZ = 0x00u; // general I/O
    constexpr uint32_t PFS_ASEL = 0x80u;     // the ADC's or the DAC's pin

    // PB1PFS (UM sec.23.2): PFS block at MPC + 0x40, one byte per pin, eight per port, which is
    // how the chip file numbers a pin.
    constexpr uintptr_t PB1PFS = kickos::rx::mmap::MPC + 0x40u + KICKOS_PIN_PB1;

    constexpr int DRIVER_BLINKS = 10;
    constexpr uint64_t HALF_PERIOD_NS = 250000000ull;

    inline volatile uint8_t& r8(uintptr_t a)
    {
        return *reinterpret_cast<volatile uint8_t*>(a);
    }

    void verdict(char const* what, int rc, int want)
    {
        char const* v = "FAIL";
        if (rc == want)
        {
            v = "PASS";
        }
        char m[80];
        ksnprintf(m, sizeof(m), "[rxdrv] %s %s rc %d (want %d)\n", v, what, rc, want);
        kos::print(m);
    }

    struct PokeArg
    {
        uintptr_t win; // never dereferenced as memory by a thread that does not hold it
        uint32_t place; // where the entry thread holds the window
    };

    // Holds no window.
    void poker(void* arg)
    {
        PokeArg const* const poke = static_cast<PokeArg const*>(arg);
        // The refusal contract: the call never reaches the chip for a place that holds no device
        // window in the calling thread.
        verdict("periph_enable non-holder", kos_periph_enable(poke->place), -KOS_EBADF);

        // A plain store, so the report names the escalating write: an RMW would fault on its read.
        kos::print("[rxdrv] poking UNGRANTED MPC PB1PFS @ 0x0008C199 (expect MPU FAULT)\n");
        r8(PB1PFS) = PFS_PSEL_HIZ;

        kos::print("[rxdrv] UNGRANTED ACCESS DID NOT FAULT (MPU not enforcing)\n");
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

    struct kos_gpio led6;
    // It starts high, the LED off.
    struct kos_gpio_mode mode = {};
    mode.direction = KOS_GPIO_OUTPUT;
    mode.level = 1;
    int const opened = kos_gpio_open(&led6, "/dev/gpio0", &mode);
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
    verdict("gpio config", kos_gpio_config(&led6, led6.mask, &mode), 0);
    kos::print("[rxdrv] blinking LED6 (P80) via the port window\n");

    // The read is of the pad, not of the latch (UM sec.22.3.3): the console-visible proof the pin moved.
    bool ok = true;
    for (int i = 0; i < DRIVER_BLINKS; i++)
    {
        kos_gpio_clear(&led6, led6.mask);
        kos_sleep_for(kos_ns(HALF_PERIOD_NS));
        int const lo = static_cast<int>(kos_gpio_read(&led6));
        kos_gpio_set(&led6, led6.mask);
        kos_sleep_for(kos_ns(HALF_PERIOD_NS));
        int const hi = static_cast<int>(kos_gpio_read(&led6));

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

    static PokeArg poke;
    poke.win = win;
    poke.place = kos_window_index(window);
    auto const child = kos::thread::create(poker, &poke, "rxpoke", 10);
    if (not child.valid())
    {
        ksnprintf(m, sizeof(m), "[rxdrv] ERROR: poker spawn rc %d\n", child.error());
        kos::print(m);
        exit(1);
    }
    (void)child.join();
    exit(1);
}
