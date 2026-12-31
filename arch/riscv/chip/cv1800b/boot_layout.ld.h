/* SPDX-License-Identifier: CECILL-C
 * Copyright (c) 2026 Philippe Leduc
 *
 * The CV1800B's facts under the RV64 layout. Plain integer constants only.
 */
#ifndef KICKOS_ARCH_RISCV_CHIP_CV1800B_BOOT_LAYOUT_LD_H
#define KICKOS_ARCH_RISCV_CHIP_CV1800B_BOOT_LAYOUT_LD_H

#include <rv64_layout.ld.h>

/* The memory map ends at 4 GiB (datasheet, 1.5). */
#define KICKOS_RV64_PHYS_ADDR_BITS 32

#define KICKOS_RV64_CLINT_PA       KICKOS_LAYOUT_CLINT_BASE
#define KICKOS_RV64_UART_STRIDE    4

/* The C906 has no menvcfg and no stimecmp CSR: its supervisor comparator is a CLINT register. */
#define KICKOS_RV64_SSTC           0

#define KICKOS_RV64_CHIP_INIT      1
/* The CLINT is each core's own: the two ring each other by the mailbox. */
#define KICKOS_RV64_MSIP_DOORBELL  0

/* The mailbox (mailbox.h): bits 0 and 1 of its ring register are the doorbells of the two cores. */
#define KICKOS_CV1800B_MAILBOX_RING    0x60
#define KICKOS_CV1800B_MAILBOX_REFUSED 2
#if KICKOS_AMP_OWN_IMAGE
#define KICKOS_RV64_REFUSED_RING_PA    (KICKOS_LAYOUT_MAILBOX_BASE + KICKOS_CV1800B_MAILBOX_RING)
#define KICKOS_RV64_REFUSED_RING_VALUE (1 << KICKOS_CV1800B_MAILBOX_REFUSED)
#endif

/* The peripherals are below 0x3000_0000, the PLIC and the CLINT above 0x7000_0000. */
#define KICKOS_RV64_MMIO_GIGAPAGES 2

/* Strong order is bit 63, cacheable 62, bufferable 61 (C906 user manual, Table 3.11 and Figure 5.2).
 * A table entry needs none (measured). */
#define KICKOS_RV64_PTE_NORMAL     0x6000000000000000
#define KICKOS_RV64_PTE_NOCACHE    0x2000000000000000
#define KICKOS_RV64_PTE_DEVICE     0x8000000000000000

#endif
