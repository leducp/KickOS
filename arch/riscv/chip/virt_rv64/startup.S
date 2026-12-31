/* SPDX-License-Identifier: CECILL-C
 * Copyright (c) 2026 Philippe Leduc
 *
 * QEMU `virt` RV64 startup. QEMU with `-bios none -kernel <elf>` loads each PT_LOAD segment at
 * its p_paddr and enters at the LOWEST of them, so _start runs at 0x8000_0000.
 */

#include "boot_layout.ld.h"
#include <kickos/board_config.h>

#if KICKOS_AMP_OWN_IMAGE && KICKOS_AMP_NODE_ID == 0
/* Every hart of the machine enters node 0's image. The ones of the other nodes wait here for
 * arch_amp_release_peers to name their own image's entry, which they run as if they had started
 * there. The hart of a slice that holds no image stays here.
 * Node 0's own hart looks for those images, whose slices are closed to it from the PMP entries on. */
.macro rv64_chip_machine_init
    csrr    t0, mhartid
    li      t1, KICKOS_AMP_SELF_CORE
    beq     t0, t1, 9f
    mv      s11, t0
    li      t1, KICKOS_DOORBELL_CORES
    bltu    s11, t1, 6f
5:  csrw    mie, zero               /* for good: a ring must not wake it */
    wfi
    j       5b
6:  la      s10, kickos_rv64_amp_entry
    slli    t1, s11, 3
    add     s10, s10, t1
    RV64_HART_PARK s11, s10
    jr      t0
9:  li      t2, KICKOS_RV_AMP_MARK
    li      t3, 0
    .set    _node, 0
    .set    _base, KICKOS_AMP_PARTITION_BASE
    .irp    _size, KICKOS_AMP_SLICE_LIST
    li      t0, _base
    ld      t1, KICKOS_RV_AMP_MARK_AT(t0)
    bne     t1, t2, 8f
    li      t1, 1 << _node
    or      t3, t3, t1
8:
    .set    _node, _node + 1
    .set    _base, _base + \_size
    .endr
    la      t0, kickos_rv64_amp_loaded
    sw      t3, 0(t0)
.endm

    .section .smpboot, "aw", @progbits
    .balign 8
    .global kickos_rv64_amp_entry
kickos_rv64_amp_entry:
    .fill   KICKOS_DOORBELL_CORES, 8, 0
    .global kickos_rv64_amp_loaded
kickos_rv64_amp_loaded:
    .word   0
#endif

#include <rv64_start.inc>
