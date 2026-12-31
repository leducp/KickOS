// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The partition region every node of the ampping partition maps, `/shm/ampbook`: one row per
// node, each written by that node's task alone and read by node 0's.

#ifndef KICKOS_USER_APPS_COMMON_AMPPING_BOOK_H
#define KICKOS_USER_APPS_COMMON_AMPPING_BOOK_H

#include <stdatomic.h>
#include <stdint.h>

#include <kickos/sys.h>

#define AMPBOOK_NAME "/shm/ampbook"

// The region's initial word, which no node stores as a mark.
#define AMPBOOK_UNSET 0u

struct ampbook_row
{
    // The first port the partition names the node, biased by one.
    _Atomic uint32_t alive;
    // The calls its server answered, stored ahead of each reply.
    _Atomic uint32_t served;
    // A gate witness's read of a device the node holds.
    _Atomic uint32_t gate_held;
    // Set before a refused access, so one never made is told from one the node did not survive.
    _Atomic uint32_t gate_probing;
    // A memory witness: in node 0's row the address of a word node 0 owns, in the serving node's
    // the address it stores to.
    _Atomic uint32_t gate_word;
    // The serving node's count, moved after each answer and, from its refused access on, about
    // every millisecond for as long as it runs.
    _Atomic uint32_t gate_beat;
    // The core clock the node's kernel states, in Hz, or how far the RTC a node holds moved.
    _Atomic uint32_t gate_clock;
    uint32_t rsv[9];
};

_Static_assert(sizeof(struct ampbook_row) == 64u, "a row is its own 64 bytes");

// The port of this task's first crossing of `right` (KOS_CAP_WAIT to serve, KOS_CAP_SIGNAL to
// use) whose server is `node`, any node for KOS_AMP_NO_ENTRY, and its capability, looked up by its
// /amp name; KOS_AMP_NO_ENTRY where it holds none.
uint32_t ampping_crossing(uint8_t right, uint32_t node, kos_cap_t* cap);

// The rounds node 0 calls across.
#define AMPPING_ROUNDS 4

// The board's gate witness: node 0's step before it marks its row, the serving node's reads, made
// before it serves, node 0's report of them, the serving node's step ahead of each answer, `served`
// calls in, and node 0's last step, once every round is answered, with the crossing it calls on.
// Each is empty on a board whose partition states no gate.
void ampping_gate_arm(struct ampbook_row* book);
void ampping_gate_serve(struct ampbook_row* book);
void ampping_gate_report(struct ampbook_row* book);
void ampping_gate_served(struct ampbook_row* row, uint32_t served);
void ampping_gate_close(struct ampbook_row* book, kos_cap_t ep);

#endif
