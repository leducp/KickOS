/* SPDX-License-Identifier: CECILL-C
 * Copyright (c) 2026 Philippe Leduc
 *
 * QEMU `virt` RV64 startup. QEMU with `-bios none -kernel <elf>` loads each PT_LOAD segment at
 * its p_paddr and enters at the LOWEST of them, so _start runs at 0x8000_0000.
 */

#include "boot_layout.ld.h"
#include <rv64_start.inc>
