// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The ESP32-C6 partition gate's witness (docs/design-m10-fleet.md, section 9.5): each node reads
// the timer group version register through the /dev/timg it holds, and once every round is
// answered node 0 calls once more, and the LP node, before it answers, stores to a word of node 0's
// own memory, outside its slice and the partition window. The APM refuses that store and node 0's
// kernel stops node 1, failing the call parked on it and the next; node 0 reports both calls, its
// word and whether node 1's count still moves.

#include <iso646.h> // and / or / not are macros in C, not keywords
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "book.h"

#include <kickos/amp.h>
#include <kickos/sys.h>

// TIMG_NTIMERS_DATE_REG, reset 0x2206072 (TRM v1.2 Register 14.25, p.541).
#define AMPPING_TIMG_DATE 0xF8u
#define AMPPING_GATE_NODE 1u
#define AMPPING_GATE_WAIT_NS (20ull * 1000ull * 1000ull)
#define AMPPING_GATE_TRIES 40
#define AMPPING_GATE_WORD 0x600DF00Du
#define AMPPING_GATE_STORE 0xBADC0DE5u
#define AMPPING_BEAT_NS (1000ull * 1000ull)
#define AMPPING_HELD_MS 200u
// The round node 1 does not answer, and how long node 0 waits on it.
#define AMPPING_GATE_ROUND (AMPPING_ROUNDS + 1u)
#define AMPPING_GATE_CALL_US (1000u * 1000u)

// In node 0's image, node 0's own data: outside the LP slice and the window.
static uint32_t volatile ampping_gate_word = AMPPING_GATE_WORD;

static uint32_t ampping_date(char const* device)
{
    kos_window_t const window = kos_grant_mmio(device);
    if (kos_window_addr(window) == NULL or kos_window_size(window) <= AMPPING_TIMG_DATE)
    {
        return AMPBOOK_UNSET;
    }
    return *(uint32_t const volatile*)((uintptr_t)kos_window_addr(window) + AMPPING_TIMG_DATE);
}

void ampping_gate_arm(struct ampbook_row* book)
{
    atomic_store_explicit(&book[0].gate_word, (uint32_t)(uintptr_t)&ampping_gate_word, memory_order_release);
}

void ampping_gate_serve(struct ampbook_row* book)
{
    struct ampbook_row* const row = &book[KOS_AMP_SELF_NODE];
    atomic_store_explicit(&row->gate_clock, (uint32_t)kos_cpu_clock_hz(), memory_order_release);
    atomic_store_explicit(&row->gate_held, ampping_date("/dev/timg1"), memory_order_release);
    int tries;
    for (tries = 0; tries < AMPPING_GATE_TRIES; tries++)
    {
        uint32_t const word = atomic_load_explicit(&book[0].gate_word, memory_order_acquire);
        if (word != AMPBOOK_UNSET)
        {
            atomic_store_explicit(&row->gate_word, word, memory_order_release);
            return;
        }
        kos_sleep_for(kos_ns(AMPPING_GATE_WAIT_NS));
    }
}

void ampping_gate_report(struct ampbook_row* book)
{
    uint32_t const own = ampping_date("/dev/timg0");
    struct ampbook_row* const lp = &book[AMPPING_GATE_NODE];
    // The serving node marks its row alive only once its read has returned.
    int tries;
    for (tries = 0; tries < AMPPING_GATE_TRIES; tries++)
    {
        if (atomic_load_explicit(&lp->alive, memory_order_acquire) != AMPBOOK_UNSET)
        {
            break;
        }
        kos_sleep_for(kos_ns(AMPPING_GATE_WAIT_NS));
    }
    printf("ampping: gate: node 0 runs at %lu Hz, node %u at %lu Hz\n", (unsigned long)kos_cpu_clock_hz(),
           AMPPING_GATE_NODE, (unsigned long)atomic_load_explicit(&lp->gate_clock, memory_order_acquire));
    printf("ampping: gate: node 0 read 0x%lx from its timg0, node %u read 0x%lx from its timg1\n",
           (unsigned long)own, AMPPING_GATE_NODE,
           (unsigned long)atomic_load_explicit(&lp->gate_held, memory_order_acquire));
}

void ampping_gate_served(struct ampbook_row* row, uint32_t served)
{
    atomic_store_explicit(&row->gate_beat, served, memory_order_release);
    uint32_t const word = atomic_load_explicit(&row->gate_word, memory_order_acquire);
    if (served != AMPPING_GATE_ROUND or word == AMPBOOK_UNSET)
    {
        return;
    }
    atomic_store_explicit(&row->gate_probing, 1u, memory_order_release);
    *(uint32_t volatile*)(uintptr_t)word = AMPPING_GATE_STORE;
    uint32_t beat = served;
    while (true)
    {
        beat++;
        atomic_store_explicit(&row->gate_beat, beat, memory_order_release);
        kos_sleep_for(kos_ns(AMPPING_BEAT_NS));
    }
}

static long ampping_gate_call(kos_cap_t ep, uint32_t round)
{
    unsigned char msg[4];
    msg[0] = (unsigned char)round;
    msg[1] = 0xA1u;
    msg[2] = 0xA2u;
    msg[3] = 0xA3u;
    return (long)kos_call(ep, msg, sizeof(msg), sizeof(msg),
                          kos_after(kos_monotonic_now(), kos_us(AMPPING_GATE_CALL_US)));
}

void ampping_gate_close(struct ampbook_row* book, kos_cap_t ep)
{
    struct ampbook_row* const lp = &book[AMPPING_GATE_NODE];
    unsigned long const word = (unsigned long)atomic_load_explicit(&book[0].gate_word, memory_order_acquire);
    long const parked = ampping_gate_call(ep, AMPPING_GATE_ROUND);
    long const later = ampping_gate_call(ep, AMPPING_GATE_ROUND + 1u);
    printf("ampping: gate: node 0's call parked on node %u ended rc %ld, a call after the stop rc %ld\n",
           AMPPING_GATE_NODE, parked, later);
    int tries;
    for (tries = 0; tries < AMPPING_GATE_TRIES; tries++)
    {
        if (atomic_load_explicit(&lp->gate_probing, memory_order_acquire) != AMPBOOK_UNSET)
        {
            break;
        }
        kos_sleep_for(kos_ns(AMPPING_GATE_WAIT_NS));
    }
    if (atomic_load_explicit(&lp->gate_probing, memory_order_acquire) == AMPBOOK_UNSET)
    {
        printf("ampping: gate: node %u made no store to node 0's word at 0x%lx\n", AMPPING_GATE_NODE, word);
        return;
    }
    kos_sleep_for(kos_ns(AMPPING_GATE_WAIT_NS));
    unsigned long const before = (unsigned long)atomic_load_explicit(&lp->gate_beat, memory_order_acquire);
    kos_sleep_for(kos_ns(AMPPING_HELD_MS * 1000ull * 1000ull));
    unsigned long const after = (unsigned long)atomic_load_explicit(&lp->gate_beat, memory_order_acquire);
    printf("ampping: gate: node %u stored 0x%lx to 0x%lx, node 0's word at 0x%lx; node 0 reads 0x%lx there\n",
           AMPPING_GATE_NODE, (unsigned long)AMPPING_GATE_STORE,
           (unsigned long)atomic_load_explicit(&lp->gate_word, memory_order_acquire), word,
           (unsigned long)ampping_gate_word);
    printf("ampping: gate: node %u's count read %lu, then %lu %u ms later\n", AMPPING_GATE_NODE, before, after,
           AMPPING_HELD_MS);
}
