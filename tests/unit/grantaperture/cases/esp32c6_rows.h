// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The ESP32-C6 gate rows both views' real gate (arch/riscv/chip/esp32c6/window_gate.cc) reads: node 0
// holds UART1 and RTC_WDT, node 1 LP_I2C, and, past what any composition may declare, each node GDMA:
// a bus master stays refused.

#ifndef KICKOS_TESTS_UNIT_GRANTAPERTURE_CASES_ESP32C6_ROWS_H
#define KICKOS_TESTS_UNIT_GRANTAPERTURE_CASES_ESP32C6_ROWS_H

#include <kickos/sys/partition_gate.h>

#include <stddef.h>
#include <stdint.h>

extern "C"
{
    kickos_gate_row const kickos_gate_rows[] = {
        {0x60001000ull, 0x1000ull, 0, 0, 0, KICKOS_GATE_R | KICKOS_GATE_W, 0},
        {0x60080000ull, 0x1000ull, 0, 0, 0, KICKOS_GATE_R | KICKOS_GATE_W, 0},
        {0x600B1C00ull, 0x400ull, 1, 0, 0, KICKOS_GATE_R | KICKOS_GATE_W, 0},
        {0x600B1800ull, 0x400ull, 1, 0, 1, KICKOS_GATE_R | KICKOS_GATE_W, 0},
        {0x60080000ull, 0x1000ull, 0, 0, 1, KICKOS_GATE_R | KICKOS_GATE_W, 0},
    };
    uint16_t const kickos_gate_row_count = sizeof(kickos_gate_rows) / sizeof(kickos_gate_rows[0]);

    int c6_window_gate_open(uintptr_t base, size_t size);
}

#define CASE_GATE c6_window_gate_open

#endif
