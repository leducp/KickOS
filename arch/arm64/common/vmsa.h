/* SPDX-License-Identifier: CECILL-C
 * Copyright (c) 2026 Philippe Leduc
 *
 * VMSAv8-64 descriptor and control-register constants for ARM64 startup.
 * Chips define their DRAM extents separately. Assembly includes this file;
 * use preprocessor definitions only.
 */

#ifndef KICKOS_ARCH_ARM64_COMMON_VMSA_H
#define KICKOS_ARCH_ARM64_COMMON_VMSA_H

/* Descriptor bits (4 KiB granule: a level-1 block spans 1 GiB, a level-2 block 2 MiB). */
#define BLOCK           (1 << 0)        /* valid, and a block rather than a table */
#define AF              (1 << 10)       /* access flag: 0 faults on first touch */
#define SH_INNER        (3 << 8)        /* inner shareable, for Normal memory */
#define ATTR_NORMAL     (0 << 2)        /* MAIR_EL1 Attr0 */
#define ATTR_DEVICE     (1 << 2)        /* MAIR_EL1 Attr1 */
#define ATTR_NOCACHE    (2 << 2)        /* MAIR_EL1 Attr2 */
#define TABLE           (3 << 0)        /* valid, and a table rather than a block */
#define UXN             (1 << 54)       /* never executable at EL0 */
#define PXN             (1 << 53)       /* never executable at EL1 */
#define AP_RW_EL0       (1 << 6)        /* AP=0b01: read/write at EL1 and at EL0 */
#define AP_RO_EL0       (3 << 6)        /* AP=0b11: read-only at EL1 and at EL0 */
#define AP_RW_EL1       (0 << 6)        /* AP=0b00: read/write at EL1, no access at EL0 */
#define AP_RO_EL1       (2 << 6)        /* AP=0b10: read-only at EL1, no access at EL0 */

/* Both boot roots grant EL1 only; a task's own TTBR0 root replaces the boot one. EL0-writable
 * memory cannot execute at EL1, so code and data need separate blocks. The linker aligns and
 * checks code against the 2 MiB block size; 4 KiB pages would need a third-level table.
 */
#define L2_BLOCK_SIZE   0x200000

#define L2_ENTRIES      512             /* one 4 KiB table of 8-byte descriptors */
/* One level-1 entry spans a whole level-2 table. Every chip links DRAM at 1 GiB, so its entry is
 * index 1 in both roots and a level-2 table's slot 0 describes the VA one level-1 entry up. */
#define L1_BLOCK_SIZE   (L2_ENTRIES * L2_BLOCK_SIZE)
#define DRAM_L1_ENTRY   1

/* MAIR_EL1: Attr0 Normal write-back, read/write-allocate; Attr1 Device-nGnRnE;
 * Attr2 Normal inner/outer noncacheable. For Attr2, both nibbles are 0b0100;
 * zero would select Device memory (DDI 0487 M.b, D24.2.126).
 */
#define MAIR_VALUE      0x4400FF

/* T0SZ/T1SZ=25 select 39-bit virtual addresses starting at level 1.
 * IPS=0b010 selects 40-bit outputs. The 4 KiB granule encodings differ:
 * TG1=0b10, TG0=0b00 (DDI 0487 M.b, TCR_EL1).
 */
#define TCR_T0SZ        25
#define TCR_IRGN0_WB    (1 << 8)
#define TCR_ORGN0_WB    (1 << 10)
#define TCR_SH0_INNER   (3 << 12)
#define TCR_TG0_4K      (0 << 14)
#define TCR_T1SZ        (25 << 16)
#define TCR_IRGN1_WB    (1 << 24)
#define TCR_ORGN1_WB    (1 << 26)
#define TCR_SH1_INNER   (3 << 28)
#define TCR_TG1_4K      (2 << 30)
#define TCR_IPS_40BIT   (2 << 32)
/* Request 16-bit ASIDs. AS is RES0 on 8-bit hardware; read TCR and ASIDBits
 * to determine the effective width. TTBR0 readback cannot determine it.
 * Set this at boot so secondary PEs inherit it through their boot record.
 */
#define TCR_AS_16BIT    (1 << 36)
#define TCR_VALUE       (TCR_T0SZ | TCR_IRGN0_WB | TCR_ORGN0_WB | TCR_SH0_INNER | \
                         TCR_TG0_4K | TCR_T1SZ | TCR_IRGN1_WB | TCR_ORGN1_WB | \
                         TCR_SH1_INNER | TCR_TG1_4K | TCR_IPS_40BIT | TCR_AS_16BIT)

/* SCTLR_EL1, written whole: no bit a stage before the kernel left survives. UMA stays clear, so
 * an EL0 access to DAIF traps. SCTLR_EL1_V80 is the fields RES1 where their feature is absent, set so
 * EL1 behaves as on ARMv8.0 (DDI 0487 M.b D24.2.174): LSMAOE [29], nTLSMD [28], SPAN [23],
 * EIS [22], TSCXT [20], EOS [11], SED [8], ITD [7]. SED and ITD only affect an AArch32 EL0, which
 * this port never enters.
 */
#define SCTLR_M         (1 << 0)
#define SCTLR_C         (1 << 2)
#define SCTLR_SA        (1 << 3)
#define SCTLR_SA0       (1 << 4)
#define SCTLR_I         (1 << 12)
#define SCTLR_DZE       (1 << 14)        /* EL0 DC ZVA */
#define SCTLR_UCT       (1 << 15)        /* EL0 CTR_EL0 reads */
#define SCTLR_NTWI      (1 << 16)        /* EL0 WFI not trapped */
#define SCTLR_NTWE      (1 << 18)        /* EL0 WFE not trapped */
#define SCTLR_UCI       (1 << 26)        /* EL0 cache maintenance by VA */
#define SCTLR_EL1_V80   ((1 << 29) | (1 << 28) | (1 << 23) | (1 << 22) | (1 << 20) | (1 << 11) | \
                         (1 << 8) | (1 << 7))
#define SCTLR_EL1_VALUE (SCTLR_EL1_V80 | SCTLR_M | SCTLR_C | SCTLR_I | SCTLR_SA | SCTLR_SA0 | \
                         SCTLR_DZE | SCTLR_UCT | SCTLR_NTWI | SCTLR_NTWE | SCTLR_UCI)

#endif
