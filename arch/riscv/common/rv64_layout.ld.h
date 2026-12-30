/* SPDX-License-Identifier: CECILL-C
 * Copyright (c) 2026 Philippe Leduc
 *
 * The memory layout every RV64 chip links and boots by. Plain integer constants only: read by both
 * rv64imac.ld.h and rv64_start.inc. A chip's own boot_layout.ld.h includes this and adds:
 *
 *   KICKOS_RV64_PHYS_ADDR_BITS      the physical extent the part implements
 *   KICKOS_RV64_UART_STRIDE         bytes from one 16550 register to the next: 1, read as bytes,
 *                                   or 4, read as words
 *   KICKOS_RV64_CLINT_PA            the CLINT
 *   KICKOS_RV64_SSTC                1 where the timer is Sstc's stimecmp, else 0
 *   KICKOS_RV64_CHIP_INIT           1 where startup.S defines rv64_chip_machine_init, else 0
 *   KICKOS_RV64_MSIP_DOORBELL       1 where another core rings this one by its CLINT msip word, else 0
 *   KICKOS_RV64_MMIO_GIGAPAGES      how many 1 GiB leaves from physical 0 hold the devices
 *   KICKOS_RV64_PTE_NORMAL, _NOCACHE, _DEVICE
 *                                   what a leaf of each memory type carries in bits 63:54, all 0
 *                                   where the physical address alone gives the type
 *   KICKOS_RV64_TEST_FINISHER_PA    the test finisher, left undefined on a part with none
 *   KICKOS_RV64_REFUSED_RING_PA, _VALUE
 *                                   the store by which an AMP node whose boot is refused before its
 *                                   kernel runs tells node 0, left undefined on a part with none
 *
 * An own-image AMP partition needs a `pmp` partition gate in the chip file: the composition's system
 * target then carries kickos_rv64_pmp_rows, the PMP entries that hold the node
 * (<kickos/sys/partition_gate.h>).
 */
#ifndef KICKOS_ARCH_RISCV_COMMON_RV64_LAYOUT_LD_H
#define KICKOS_ARCH_RISCV_COMMON_RV64_LAYOUT_LD_H

#include <board_pins.h>
#include <chip_layout.h>

/* The image's share of the part's DRAM: an AMP node's is its slice of the partition. */
#if KICKOS_AMP_OWN_IMAGE
#include <amp_partition.ld.h>
#define KICKOS_RV64_DRAM_BASE KICKOS_AMP_IMAGE_BASE
#define KICKOS_RV64_DRAM_SIZE KICKOS_AMP_IMAGE_SIZE
#else
#define KICKOS_RV64_DRAM_BASE KICKOS_LAYOUT_DRAM_BASE
#define KICKOS_RV64_DRAM_SIZE KICKOS_LAYOUT_DRAM_SIZE
#endif

/* What an own-image AMP node's image begins with, this far into its slice: a slice without it holds no
 * image, node 0 having been loaded alone. */
#define KICKOS_RV64_AMP_MARK_AT 8
#define KICKOS_RV64_AMP_MARK    0x31534f6b63694b7f

/* VA = PA + this, so kernel text links at 0xFFFFFFFF_80000000. The top 2 GiB is the one base
 * the prebuilt medlow libc and libgcc multilibs link against, and it is canonical at every
 * paging mode the Kconfig choice offers.
 */
#define KICKOS_RV64_VA_BASE 0xFFFFFFFF00000000

/* The console, the board's, physical: reached untranslated before paging is on, and at
 * KICKOS_RV64_VA_BASE plus this once it is.
 *
 * The paging mode is a Kconfig choice and lives in <kickos/arch/rv64_paging.h>, which this file
 * may not include: the linker script reads it with no arch include directory.
 */
#define KICKOS_RV64_UART0_PA         KICKOS_BOARD_CONSOLE_BASE

/* The boot/trap stack reservation below _estack, SPLIT PER HART: a secondary runs its early
 * supervisor C and its park loop on one of these before it reaches an idle thread's stack, and
 * an interrupt taken while parked builds its frame there too. Hart N's top is _estack minus N
 * strides, so hart 0 keeps the top of RAM and the one-core carve is the whole reservation.
 */
#define KICKOS_RV64_BOOT_STACK_SIZE 0x10000
#define KICKOS_RV64_HART_STACK_STRIDE (KICKOS_RV64_BOOT_STACK_SIZE / KICKOS_NUM_CORES)
#define KICKOS_RV64_UART_POLL_BOUND  100000
/* The app's half. Its text, rodata, data and bss link at KICKOS_RV64_APP_VA_BASE, which a
 * per-space root names and the boot root leaves empty. Image 0 links low and loads high over
 * one uniform delta, KICKOS_RV64_APP_LOAD_DELTA.
 *
 * The base is one whole level-2 slot, index 1, empty at every level in the boot tables, so a
 * space built by copying the boot root owns the subtree under it outright.
 */
#define KICKOS_RV64_APP_VA_BASE  0x40000000
#define KICKOS_RV64_APPTEXT_SIZE 0x00100000
#define KICKOS_RV64_APPDATA_SIZE 0x00100000

/* The kernel's share of DRAM below the app's load window: text, rodata, the ctor arrays, the
 * TLS template and the boot page tables. Also the write-execute boundary: startup.S maps
 * exactly this much read-execute and everything above it read-write, so the value must be a
 * whole number of 2 MiB level-1 leaves, which that file refuses at assembly time.
 */
#define KICKOS_RV64_KTEXT_SIZE 0x00200000

/* The app's load window sits directly above the kernel's, so one delta covers both app regions;
 * added again to KICKOS_RV64_VA_BASE it names the kernel's own alias of that frame.
 */
#define KICKOS_RV64_APP_LMA_BASE   (KICKOS_RV64_DRAM_BASE + KICKOS_RV64_KTEXT_SIZE)
#define KICKOS_RV64_APP_LOAD_DELTA (KICKOS_RV64_APP_LMA_BASE - KICKOS_RV64_APP_VA_BASE)

/* The span of output addresses the kernel-window level-2 slot covers, so an address in it is
 * reached by adding KICKOS_RV64_VA_BASE. startup.S checks this against the slot's own span.
 */
#define KICKOS_RV64_KERNEL_WINDOW_SIZE 0x40000000

/* Where that slot starts: an AMP node's slice may begin anywhere in it. */
#define KICKOS_RV64_KERNEL_WINDOW_BASE \
    (KICKOS_RV64_DRAM_BASE - KICKOS_RV64_DRAM_BASE % KICKOS_RV64_KERNEL_WINDOW_SIZE)

/* Where the RAM the kernel maps from KICKOS_RV64_DRAM_BASE up ends: with the slot, or with an AMP
 * node's slice. */
#if KICKOS_AMP_OWN_IMAGE
#define KICKOS_RV64_KERNEL_RAM_END KICKOS_AMP_IMAGE_END
#else
#define KICKOS_RV64_KERNEL_RAM_END (KICKOS_RV64_DRAM_BASE + KICKOS_RV64_KERNEL_WINDOW_SIZE)
#endif

#endif
