/* SPDX-License-Identifier: CECILL-C
 * Copyright (c) 2026 Philippe Leduc
 *
 * QEMU `virt`'s facts under the RV64 layout. Plain integer constants only.
 */
#ifndef KICKOS_ARCH_RISCV_CHIP_VIRT_RV64_BOOT_LAYOUT_LD_H
#define KICKOS_ARCH_RISCV_CHIP_VIRT_RV64_BOOT_LAYOUT_LD_H

#include <rv64_layout.ld.h>

/* The physical extent this platform implements, in bits, a BOARD fact: RISC-V publishes no
 * identity register reporting it, and the PTE's PPN field is 44 bits in every RV64 mode. The
 * map editor refuses a range beyond it before the leaf is written.
 */
#define KICKOS_RV64_PHYS_ADDR_BITS 32

/* The CLINT, whose msip word per hart IS the cross-hart doorbell. startup.S's machine-mode
 * trampoline lowers a raise on it to mip.SSIP and reaches it UNTRANSLATED at this address; a
 * supervisor writer adds KICKOS_RV64_VA_BASE.
 */
#define KICKOS_RV64_CLINT_PA         KICKOS_LAYOUT_CLINT_BASE

#define KICKOS_RV64_UART_STRIDE      1
#define KICKOS_RV64_SSTC             1
/* Both harts of an AMP pair start together, in node 0's image, which parks the other. */
#if KICKOS_AMP_OWN_IMAGE && KICKOS_AMP_NODE_ID == 0
#define KICKOS_RV64_CHIP_INIT        1
#else
#define KICKOS_RV64_CHIP_INIT        0
#endif
#if KICKOS_NUM_CORES > 1 || KICKOS_AMP_NODE
#define KICKOS_RV64_MSIP_DOORBELL    1
#else
#define KICKOS_RV64_MSIP_DOORBELL    0
#endif
#define KICKOS_RV64_MMIO_GIGAPAGES   1
#define KICKOS_RV64_PTE_NORMAL       0
#define KICKOS_RV64_PTE_NOCACHE      0
#define KICKOS_RV64_PTE_DEVICE       0

#define KICKOS_RV64_TEST_FINISHER_PA KICKOS_LAYOUT_TEST_FINISHER_BASE
#define KICKOS_RV64_FINISHER_PASS    0x5555
#define KICKOS_RV64_FINISHER_FAIL    0x3333

/* The finisher's FAIL word carries the exit status in its top half, and 0 there exits 0, which
 * reads as a pass, so the pre-translation prologue shifts KICKOS_FATAL_STATUS in.
 */
#include <fatal_status.ld.h>

#endif
