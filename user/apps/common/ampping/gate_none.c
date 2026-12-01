// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include "book.h"

void ampping_gate_arm(struct ampbook_row* book)
{
    (void)book;
}

void ampping_gate_serve(struct ampbook_row* book)
{
    (void)book;
}

void ampping_gate_report(struct ampbook_row* book)
{
    (void)book;
}

void ampping_gate_served(struct ampbook_row* row, uint32_t served)
{
    (void)row;
    (void)served;
}

void ampping_gate_close(struct ampbook_row* book, kos_cap_t ep)
{
    (void)book;
    (void)ep;
}
