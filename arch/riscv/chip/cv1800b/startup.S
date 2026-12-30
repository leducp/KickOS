/* SPDX-License-Identifier: CECILL-C
 * Copyright (c) 2026 Philippe Leduc
 *
 * CV1800B startup, on either of its C906 cores. The loader enters _start in machine mode on the main one,
 * with DDR up and the caches on (tools/uboot/milkv-duo); node 0 of an AMP partition starts the second
 * core out of reset, its caches off.
 *
 * Register facts: XuanTie C906 user manual (openc906, 2024-06-27), 16.1.7.1 for mxstatus, 16.1.7.2 for
 * mhcr, 16.1.7.3 for mcor, 16.1.7.4 for mhint, 15.1.9 for the cache instruction, 10.6 for the PLIC's
 * permission register.
 */

#include "boot_layout.ld.h"

#define MXSTATUS            0x7c0
#define MXSTATUS_MM         (1 << 15)   /* misaligned accesses resolved in hardware */
#define MXSTATUS_UCME       (1 << 16)   /* user mode runs the cache instructions */
#define MXSTATUS_CLINTEE    (1 << 17)   /* the CLINT's supervisor interrupts are taken */
#define MXSTATUS_MAEE       (1 << 21)   /* page-table entries carry a memory type in bits 63:59 */
#define MXSTATUS_THEADISAEE (1 << 22)   /* the vendor's own instructions run */
#define PLIC_PER            (KICKOS_LAYOUT_PLIC_BASE + 0x1FFFFC)

#define MHCR                0x7c1
#define MHCR_DE             (1 << 1)    /* the data cache is on */
#define MHCR_ON             0x17f       /* both caches, write-allocate, the branch predictors, write bursts */
#define MCOR                0x7c2
#define MCOR_BOTH           (3 << 0)    /* of both caches */
#define MCOR_INV            (1 << 4)
#define MCOR_BHT_INV        (1 << 16)
#define MCOR_BTB_INV        (1 << 17)
#define MCOR_ALL_INV        (MCOR_INV + MCOR_BHT_INV + MCOR_BTB_INV)
#define MHINT               0x7c5
#define MHINT_ON            0x610c      /* both prefetches, 16 lines ahead for data; no allocation past 3 lines stored */

#define AMP_NODE0           (KICKOS_AMP_OWN_IMAGE && KICKOS_AMP_NODE_ID == 0)

/* THEADISAEE lets the kernel clean its data cache (cache_c906.cc). Supervisor mode cannot switch it,
 * so threads get the vendor's arithmetic and load/store instructions too, which touch the general
 * registers alone and obey the page rights. PLIC_PER bit 0 lets supervisor mode reach the PLIC.
 *
 * A data cache that is on holds what the loader wrote, one that is off holds nothing of anybody's: it is
 * emptied before it goes on, with the instruction cache and the branch predictors. Each bit of MCOR reads
 * 0 once its operation is over. */
.macro rv64_chip_machine_init
    .option push
    .option arch, +xtheadcmo, +xtheadsync
    li      t0, MXSTATUS_UCME
    csrc    MXSTATUS, t0
    li      t0, MXSTATUS_MM + MXSTATUS_CLINTEE + MXSTATUS_MAEE + MXSTATUS_THEADISAEE
    csrs    MXSTATUS, t0
    li      t0, PLIC_PER
    li      t1, 1
    sw      t1, 0(t0)
    csrr    t0, MHCR
    andi    t0, t0, MHCR_DE
    bnez    t0, 1f
    li      t0, MCOR_BOTH + MCOR_ALL_INV
    csrw    MCOR, t0
    li      t1, MCOR_ALL_INV
2:  csrr    t0, MCOR
    and     t0, t0, t1
    bnez    t0, 2b
1:  li      t0, MHINT_ON
    csrw    MHINT, t0
    li      t0, MHCR_ON
    csrw    MHCR, t0
#if AMP_NODE0
    /* Whether node 1 was loaded too, asked here because its slice is closed to this node from the PMP
       entries on. THE MARK IS TAKEN: memory outlives a reset, and a later load of node 0 alone must not
       start the image this one leaves. Node 0 entered again in the same memory finds its own answer of
       before, so it is written either way. */
    la      t0, kickos_cv1800b_node1_loaded
    sw      zero, 0(t0)
    li      t0, KICKOS_AMP_IMAGE_END
    ld      t1, KICKOS_RV64_AMP_MARK_AT(t0)
    li      t2, KICKOS_RV64_AMP_MARK
    bne     t1, t2, 1f
    sd      zero, KICKOS_RV64_AMP_MARK_AT(t0)
    la      t0, kickos_cv1800b_node1_loaded
    li      t1, 1
    sw      t1, 0(t0)
1:  /* The loader wrote node 1's image through this core's cache, which the second core does not see. No
       line of the window stays behind either: machine mode, which has no uncached memory, may not touch
       it from here on. */
    th.dcache.ciall
    th.sync.s
#endif
    .option pop
.endm

#if AMP_NODE0
    .section .smpboot, "aw", @progbits
    .balign 4
    .global kickos_cv1800b_node1_loaded
kickos_cv1800b_node1_loaded:
    .word   0
#endif

#include <rv64_start.inc>
