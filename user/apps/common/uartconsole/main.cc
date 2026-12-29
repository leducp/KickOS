// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Console demo. The board's composition names the uart program as stdout, so the init hands the UART to
// that unprivileged driver, and a constructor, main and a worker print through it. main first sees that the
// kernel console refuses it, as it does only once a service holds the console.
//
// UARTCONSOLE_SCRAMBLE_TEST instead garbles the K64's console UART from a thread holding no grant
// and panics: the panic must still reach the wire, the kernel reclaiming the console out of the
// published state.

#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <stdint.h>
#include <stdio.h>

#if !KICKOS_HAVE_MPU
#error "uartconsole requires enforcement: build the board's base variant, not its flat one"
#endif

namespace
{
    // _write classifies stdout per thread: a process-wide probe cached here would poison the
    // worker's printfs.
    __attribute__((constructor)) void line_ctor()
    {
        printf("[init] constructor line\n");
        fflush(stdout);
    }

    bool console_served()
    {
        constexpr char LINE[] = "[uartconsole] a line the kernel console took\n";
        int32_t const rc = KICKOS_KCONSOLE_MEASURED(ANSWER, LINE, sizeof(LINE) - 1u);
        if (rc != -KOS_EBUSY)
        {
            printf("[uartconsole] ERROR: the kernel console answered %ld\n", static_cast<long>(rc));
            fflush(stdout);
            return false;
        }
        printf("[main] the kernel console refuses a line, a service holds it\n");
        fflush(stdout);
        return true;
    }

#if !UARTCONSOLE_SCRAMBLE_TEST
    constexpr uint8_t WORKER_PRIO = 10;

    void worker(void*)
    {
        for (int i = 0; i < 5; i++)
        {
            printf("[worker] line %d via the userspace console driver\n", i);
            fflush(stdout);
            kos_sleep_for(kos_ms(100));
        }
        printf("[worker] done\n");
        fflush(stdout);
    }
#else
    // Above main so it runs at once, and below the driver as every stdout writer must be.
    constexpr uint8_t SCRAMBLER_PRIO = 11;
    // UART byte registers (RM ch.52): exactly the ones arch_console_reclaim undoes.
    constexpr uintptr_t OFF_BDH = 0x00u;
    constexpr uintptr_t OFF_BDL = 0x01u;
    constexpr uintptr_t OFF_C2 = 0x03u;
    constexpr uintptr_t OFF_C3 = 0x06u;
    constexpr uintptr_t OFF_MODEM = 0x0Du;
    constexpr uint8_t MODEM_TXCTSE = 1u << 0; // waits forever on an absent CTS
    constexpr uint8_t C3_TXINV = 1u << 4;

    inline volatile uint8_t& r8(uintptr_t a)
    {
        return *reinterpret_cast<volatile uint8_t*>(a);
    }

    void scrambler(void*)
    {
        uintptr_t const uart = KICKOS_BOARD_CONSOLE_BASE;
        r8(uart + OFF_MODEM) = MODEM_TXCTSE;
        r8(uart + OFF_BDH) = 0xFFu;
        r8(uart + OFF_BDL) = 0xFFu;
        r8(uart + OFF_C3) = C3_TXINV;
        r8(uart + OFF_C2) = 0; // TX off last
        kos::print("[scramble] console UART garbled (TXCTSE/baud/TXINV, TX off); ending the system\n");
        // A thread's fault, or its panic without KOS_AUTH_SYSTEM, ends its task alone and leaves
        // the console with its driver. Inside the kernel's 64-byte panic buffer.
        kos_panic("[uartconsole] PASS: the dead channel came back");
    }
#endif
}

int main(int, char**)
{
    if (not console_served())
    {
        return 1;
    }
#if UARTCONSOLE_SCRAMBLE_TEST
    // The lines above first, then the garble under them.
    kos_sleep_for(kos_ms(200));
    auto const s = kos::thread::create_caps(scrambler, nullptr, "scrambler", SCRAMBLER_PRIO, nullptr,
                                            0, KOS_POLICY_FIFO, std::chrono::nanoseconds{0},
                                            KOS_AUTH_SYSTEM);
    if (not s.valid())
    {
        kos::print("[uartconsole] ERROR: scrambler spawn failed\n");
        return 1;
    }
    (void)s.join();
    return 1;
#else
    printf("[main] line via the userspace driver\n");
    fflush(stdout);
    auto const w = kos::thread::create(worker, nullptr, "worker", WORKER_PRIO);
    if (not w.valid())
    {
        printf("[uartconsole] ERROR: worker spawn refused, errno %d\n", -w.error());
        return 1;
    }
    (void)w.join();
    return 0;
#endif
}
