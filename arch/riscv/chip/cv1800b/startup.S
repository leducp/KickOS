/* SPDX-License-Identifier: CECILL-C
 * Copyright (c) 2026 Philippe Leduc
 *
 * CV1800B startup, on its C906 main core. The loader enters _start in machine mode with DDR up and
 * the caches on (tools/uboot/milkv-duo).
 *
 * Register facts: XuanTie C906 user manual (openc906, 2024-06-27), 16.1.7.1 for mxstatus, 10.6 for
 * the PLIC's permission register.
 */

#include "boot_layout.ld.h"

#define MXSTATUS            0x7c0
#define MXSTATUS_MM         (1 << 15)   /* misaligned accesses resolved in hardware */
#define MXSTATUS_UCME       (1 << 16)   /* user mode runs the cache instructions */
#define MXSTATUS_CLINTEE    (1 << 17)   /* the CLINT's supervisor interrupts are taken */
#define MXSTATUS_MAEE       (1 << 21)   /* page-table entries carry a memory type in bits 63:59 */
#define MXSTATUS_THEADISAEE (1 << 22)   /* the vendor's own instructions run */
#define PLIC_PER            (KICKOS_LAYOUT_PLIC_BASE + 0x1FFFFC)

/* THEADISAEE lets the kernel clean its data cache (cache_c906.cc). Supervisor mode cannot switch it,
 * so threads get the vendor's arithmetic and load/store instructions too, which touch the general
 * registers alone and obey the page rights. PLIC_PER bit 0 lets supervisor mode reach the PLIC. */
.macro rv64_chip_machine_init
    li      t0, MXSTATUS_UCME
    csrc    MXSTATUS, t0
    li      t0, MXSTATUS_MM + MXSTATUS_CLINTEE + MXSTATUS_MAEE + MXSTATUS_THEADISAEE
    csrs    MXSTATUS, t0
    li      t0, PLIC_PER
    li      t1, 1
    sw      t1, 0(t0)
.endm

#include <rv64_start.inc>
