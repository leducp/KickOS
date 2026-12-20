/* SPDX-License-Identifier: CECILL-C
 * Copyright (c) 2026 Philippe Leduc
 *
 * i.MX 8M Plus EVK (quad Cortex-A53) startup. The image enters at the ELF entry point with the
 * MMU and caches off. A64 loads no SP from a vector table, so SP is set here; .data and .bss
 * are Reset_Handler's.
 *
 * The part hands over at EL3 with no BL31 under the image (QEMU's imx8mp-evk sets no PSCI
 * conduit), so the EL3 block programs what a lower EL cannot reach and erets to EL1: the kernel
 * is an EL1 kernel, EL3 having no TTBR1. An entry at EL2 or at EL1 is also accepted (a board
 * booted through ATF and U-Boot), EL2 dropping to EL1 and both skipping that block.
 *
 * The MMU comes up before any C: with SCTLR_EL1.M clear every access is Device-nGnRnE and
 * natural alignment is mandatory, while GCC and newlib stage wide copies through unaligned
 * q-register `ldur`/`stur`, so compiled code alignment-faults (EC 0x25, DFSC 0x21).
 *
 * Everything in .text.init is reached untranslated: an absolute literal holds a high virtual
 * address no walk can resolve yet and `adrp` to a high symbol is out of reach. x9 carries the
 * offset back to the physical address.
 */

#include <vmsa.h>
#include <el2.h>
#include <boot_el1.inc>

#include <chip_layout.h>

#if ((KICKOS_LAYOUT_DRAM_SIZE) % L2_BLOCK_SIZE) != 0 || ((KICKOS_LAYOUT_DRAM_SIZE) / L2_BLOCK_SIZE) > L2_ENTRIES
#error "KICKOS_LAYOUT_DRAM_SIZE is not a whole number of L2_BLOCK_SIZE blocks within one level-2 table"
#endif
#define RAM_L2_BLOCKS   ((KICKOS_LAYOUT_DRAM_SIZE) / L2_BLOCK_SIZE)

/* The EL3 handover set (DDI 0487 M.b). SCR_EL3 bits [5:4] are RES1. NS moves the lower levels
 * to Non-secure, where this part's GIC-500 reports a single Security state and semihosting is
 * admitted. */
#define SCR_EL3_NS      (1 << 0)
#define SCR_EL3_RES1    (3 << 4)
#define SCR_EL3_RW      (1 << 10)       /* the next lower level is AArch64 */
#define SCR_EL3_VALUE   (SCR_EL3_NS | SCR_EL3_RES1 | SCR_EL3_RW)

/* The system counter feeding CNTPCT_EL0, written into CNTFRQ_EL0 at EL3: the 24 MHz base
 * divided by three, which CNTFID0 itself reads (IMX8MPRM rev 3 section 4.11.4.1.1). It divides
 * a second exactly, keeping the ns-per-tick conversion lossless. */
#define KICKOS_IMX8MP_SYSCNT_HZ 8000000

    .section .text.init, "ax"
    .global _start
_start:
    KICKOS_ARM64_BOOT_ENTRY
    cmp     x20, #1
    b.eq    .Lat_el1
    cmp     x20, #3
    b.eq    .Lat_el3

    KICKOS_ARM64_EL2_STACK_TOP
    bl      kickos_arm64_el2_drop
    b       .Lat_el1

    /* --- EL3: what a lower EL cannot program for itself --------------------------- */
.Lat_el3:
    msr     cptr_el3, xzr           /* CPTR_EL3.TFP resets UNKNOWN: it would trap the FP below */
    msr     mdcr_el3, xzr

    /* EL1's access to the ICC_* registers is gated at both higher levels, and EL2's own
       ICC_SRE_EL2 by this one. */
    mov     x0, #KICKOS_ARM64_ICC_SRE_ON
    msr     ICC_SRE_EL3, x0
    isb

    /* CNTFRQ_EL0 is writable at EL3 only and reads UNKNOWN out of reset. */
    ldr     x0, =KICKOS_IMX8MP_SYSCNT_HZ
    msr     CNTFRQ_EL0, x0

    /* Ahead of the EL2 half: at EL3 a write of ICC_SRE_EL2 is UNDEFINED while EL2 is not
       enabled, which SCR_EL3.NS does on a core with no Secure EL2 (IHI 0069H.b, 12.2.24). */
    ldr     x0, =SCR_EL3_VALUE
    msr     SCR_EL3, x0
    isb

    /* The EL2 half, as a kernel entered at EL2 programs it for itself. C: x9 is not kept. */
    KICKOS_ARM64_EL2_STACK_TOP
    bl      kickos_arm64_el2_open
    ldr     x9, =__kickos_arm64_va_base

    ldr     x0, =KICKOS_ARM64_SPSR_EL1H_MASKED
    msr     SPSR_EL3, x0
    adr     x0, .Lat_el1
    msr     ELR_EL3, x0
    isb
    eret

.Lat_el1:
    /* SP_EL1 is UNKNOWN across either eret; the SP written at _start was the entry level's
       bank. */
    KICKOS_ARM64_BOOT_SP

    KICKOS_ARM64_BOOT_EL1

    KICKOS_ARM64_BOOT_HIGH

#include <boot_tables.inc>

    .end
