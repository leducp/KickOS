/* SPDX-License-Identifier: CECILL-C
 * Copyright (c) 2026 Philippe Leduc
 *
 * What fip.bin carries in OpenSBI's place. The first stage enters it in machine mode, and its
 * own jump to the next image is an empty function.
 */
    .globl _start
_start:
    li      t0, UBOOT_BASE
    jr      t0
