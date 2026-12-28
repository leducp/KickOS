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

/* The peripherals are below 0x3000_0000, the PLIC and the CLINT above 0x7000_0000. */
#define KICKOS_RV64_MMIO_GIGAPAGES 2

#endif
