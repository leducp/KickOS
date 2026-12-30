// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The device half of the partition gate's witness on qemu-riscv64 (gate_pmp.c has the rest). Node 1's task
// reads the RTC its composition names, which its locked PMP entries open to it.

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "book.h"

#include <kickos/amp.h>
#include <kickos/sys.h>

// goldfish RTC, TIME_LOW: the low half of a count of nanoseconds (QEMU, virt machine).
#define GATE_RTC_TIME_LOW 0x0u

void ampping_gate_serve(struct ampbook_row* book)
{
    kos_window_t const rtc = kos_grant_mmio("/raw/rtc");
    if (kos_window_addr(rtc) == NULL)
    {
        return;
    }
    uint32_t const volatile* const low
        = (uint32_t const volatile*)((uintptr_t)kos_window_addr(rtc) + GATE_RTC_TIME_LOW);
    uint32_t const before = *low;
    kos_sleep_for(kos_us(100u));
    atomic_store_explicit(&book[KOS_AMP_SELF_NODE].gate_clock, *low - before, memory_order_release);
}

void ampping_gate_report(struct ampbook_row* book)
{
    printf("ampping: gate: node 1's own RTC moved: %d\n",
           (int)(atomic_load_explicit(&book[1].gate_clock, memory_order_acquire) != 0u));
}
