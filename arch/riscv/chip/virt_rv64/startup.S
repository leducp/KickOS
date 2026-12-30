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
 * there. A slice that begins with zeros holds no image, node 0's having been started alone: its hart
 * stays here, where running it would trap into this image's vector. */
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
    lwu     t1, 0(t0)
    beqz    t1, 5b
    jr      t0
9:
.endm

    .section .smpboot, "aw", @progbits
    .balign 8
    .global kickos_rv64_amp_entry
kickos_rv64_amp_entry:
    .fill   KICKOS_DOORBELL_CORES, 8, 0
#endif

#include <rv64_start.inc>
