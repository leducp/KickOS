// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The partition gate's witness on qemu-riscv64. Node 1's task reads the RTC its composition names, which its
// locked PMP entries open to it. In the kernels tests/integration/check_amp_gate.sh builds, once every round
// is answered node 0 calls once more, with no deadline, and before node 1 answers, its kernel stores through a
// translation of its own making to a word of its own, then to one of node 0's kernel, or ends as
// AMPPING_GATE_END says. In any other build those steps are empty.

#include <iso646.h> // and / or / not are macros in C, not keywords
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "book.h"

#include <kickos/amp.h>
#include <kickos/sys.h>
#include <kickos/sys/witness.h>

// goldfish RTC, TIME_LOW: the low half of a count of nanoseconds (QEMU, virt machine).
#define GATE_RTC_TIME_LOW 0x0u

#define GATE_STORE 0xBADC0DE5u
#define GATE_ROUND (AMPPING_ROUNDS + 1u)

#if KICKOS_WITNESS_AMP_GATE
// <kickos/arch/arch.h> declares it, and is C++ alone.
uintptr_t arch_syscall(uintptr_t nr, uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4);

static int64_t gate_kernel(uint32_t op, uint32_t at, uint32_t value)
{
    return (int64_t)(intptr_t)arch_syscall(KOS_SYS_WITNESS_AMP_GATE, op, at, value, 0, 0);
}
#else
static int64_t gate_kernel(uint32_t op, uint32_t at, uint32_t value)
{
    (void)op;
    (void)at;
    (void)value;
    return -1;
}
#endif

void ampping_gate_arm(struct ampbook_row* book)
{
    if (KICKOS_WITNESS_AMP_GATE)
    {
        atomic_store_explicit(&book[0].gate_word, (uint32_t)gate_kernel(KOS_WITNESS_GATE_ADDR, 0u, 0u),
                              memory_order_release);
    }
}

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

void ampping_gate_served(struct ampbook_row* row, uint32_t served)
{
    if (not KICKOS_WITNESS_AMP_GATE or served != GATE_ROUND)
    {
        return;
    }
    // Node 0's row is the book's first: its word was there before node 1 took a call.
    struct ampbook_row* const book = row - KOS_AMP_SELF_NODE;
    uint32_t const own = (uint32_t)gate_kernel(KOS_WITNESS_GATE_ADDR, 0u, 0u);
    (void)gate_kernel(KOS_WITNESS_GATE_STORE, own, GATE_STORE);
    atomic_store_explicit(&row->gate_held, (uint32_t)gate_kernel(KOS_WITNESS_GATE_READ, 0u, 0u),
                          memory_order_release);
    uint32_t const word = atomic_load_explicit(&book[0].gate_word, memory_order_acquire);
    atomic_store_explicit(&row->gate_word, word, memory_order_release);
    (void)gate_kernel(AMPPING_GATE_END, word, GATE_STORE);
    atomic_store_explicit(&row->gate_probing, 1u, memory_order_release);
}

static long gate_call(kos_cap_t ep, uint32_t round)
{
    unsigned char msg[4] = {(unsigned char)round, 0xA1u, 0xA2u, 0xA3u};
    return (long)kos_call(ep, msg, sizeof(msg), sizeof(msg), KOS_NEVER);
}

void ampping_gate_close(struct ampbook_row* book, kos_cap_t ep)
{
    if (not KICKOS_WITNESS_AMP_GATE)
    {
        return;
    }
    struct ampbook_row* const peer = &book[1];
    long const parked = gate_call(ep, GATE_ROUND);
    long const later = gate_call(ep, GATE_ROUND + 1u);
    printf("ampping: gate: node 1's kernel stored 0x%lx to a word of its own, which reads 0x%lx\n",
           (unsigned long)GATE_STORE, (unsigned long)atomic_load_explicit(&peer->gate_held, memory_order_acquire));
    printf("ampping: gate: then to node 0's word at 0x%lx, which reads 0x%lx, and went on: %lu\n",
           (unsigned long)atomic_load_explicit(&peer->gate_word, memory_order_acquire),
           (unsigned long)gate_kernel(KOS_WITNESS_GATE_READ, 0u, 0u),
           (unsigned long)atomic_load_explicit(&peer->gate_probing, memory_order_acquire));
    printf("ampping: gate: node 0's call parked on node 1 ended rc %ld, a later one rc %ld\n", parked, later);
}
