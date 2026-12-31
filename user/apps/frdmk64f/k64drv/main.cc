// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// K64F LPTMR0 driver as the task's entry, over the window and line its composition grants: it
// clocks the timer through kos_periph_enable, counts the 1 kHz LPO to a 250 ms compare for ten
// ticks on the line, then has a task holding no window (slot.cc) read the counter. The SYSMPU sees
// no device and the AIPS bridge opens a whole slot to every unprivileged thread, so that read
// succeeds: the slot is the gate, not the window.

#include <kickos/apps/peer_run.h>
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/libc/fmt.h>

#include <stdint.h>
#include <stdlib.h>

namespace
{
    // K64 RM 42.3.
    constexpr uintptr_t CSR_OFFSET = 0x00u;
    constexpr uintptr_t PSR_OFFSET = 0x04u;
    constexpr uintptr_t CMR_OFFSET = 0x08u;
    constexpr uint32_t WINDOW_BYTES = 0x10u;

    constexpr uint32_t CSR_TEN = 1u << 0;
    constexpr uint32_t CSR_TIE = 1u << 6;
    constexpr uint32_t CSR_TCF = 1u << 7; // w1c
    // PCS=01 selects the 1 kHz LPO (RM 3.8.4.1) and PBYP clocks the counter with it directly.
    constexpr uint32_t PSR_PCS_LPO = 1u << 0;
    constexpr uint32_t PSR_PBYP = 1u << 2;
    constexpr uint32_t COMPARE = 249u; // 250 LPO counts per tick

    constexpr int TICKS = 10;

    inline volatile uint32_t& r32(uintptr_t a)
    {
        return *reinterpret_cast<volatile uint32_t*>(a);
    }

    [[noreturn]] void give_up(char const* what, int rc)
    {
        char m[80];
        ksnprintf(m, sizeof(m), "[k64drv] ERROR: %s rc %d\n", what, rc);
        kos::print(m);
        exit(1);
    }
}

int main(int, char**)
{
    kos_window_t const window = kos_grant_mmio("/raw/lptmr0");
    kos_line_t const line = kos_grant_irq("irq");
    uintptr_t const win = reinterpret_cast<uintptr_t>(kos_window_addr(window));
    if (win == 0u or kos_window_size(window) < WINDOW_BYTES or line.cap == KOS_CAP_NONE)
    {
        give_up("no /raw/lptmr0 window or irq line", -KOS_EBADF);
    }

    // Ungates the clock and opens the slot: until then any access to it is a bus error.
    int rc = kos_periph_enable(kos_window_index(window));
    if (rc != 0)
    {
        give_up("periph_enable(LPTMR0)", rc);
    }

    kos_cap_t note = KOS_CAP_NONE;
    rc = kos_notify_create(&note);
    if (rc == 0)
    {
        rc = kos_watch(KOS_WATCH_IRQ, KOS_IRQ_FIRED, line.cap, note, nullptr);
    }
    if (rc != 0)
    {
        give_up("the line's notification", rc);
    }

    // RM 42.4.1: CSR is written with the timer off before PSR and CMR, and TIE goes in last.
    r32(win + CSR_OFFSET) = 0u;
    r32(win + PSR_OFFSET) = PSR_PCS_LPO | PSR_PBYP;
    r32(win + CMR_OFFSET) = COMPARE;
    r32(win + CSR_OFFSET) = CSR_TIE | CSR_TEN;
    kos::print("[k64drv] LPTMR0 counting the 1 kHz LPO, compare every 250 ms\n");

    for (int tick = 1; tick <= TICKS; tick++)
    {
        rc = kos_notify_wait(note, 1u, KOS_NEVER, nullptr);
        if (rc != 0)
        {
            give_up("the wait for the line", rc);
        }
        // TCF is a level: cleared before the next wait rearms the line, with the
        // other CSR bits written as they stand.
        r32(win + CSR_OFFSET) = CSR_TCF | CSR_TIE | CSR_TEN;
        char s[48];
        ksnprintf(s, sizeof(s), "[k64drv] tick %d\n", tick);
        kos::print(s);
    }

    kos_task_params params = {};
    kos_task_t reader = KOS_TASK_NONE;
    rc = kickos::apps::create_peer("k64drv_slot", params, &reader);
    if (rc != 0)
    {
        give_up("create of the windowless reader", rc);
    }
    int status = 0;
    while (kickos::apps::wait_dead(reader, &status, std::chrono::seconds{1}) == -KOS_ETIMEDOUT)
    {
    }
    r32(win + CSR_OFFSET) = 0u;
    kos::print("[k64drv] done\n");
}
