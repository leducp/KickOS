/* SPDX-License-Identifier: CECILL-C
 * Copyright (c) 2026 Philippe Leduc
 *
 * Linker script for QEMU's RV64 `virt` machine.
 */

#include "boot_layout.ld.h"
#include <rv64imac.ld.h>

#if !KICKOS_IMAGE_PROGRAM
#include <boot_arena.ld.h>
KICKOS_BOOT_ARENA_ASSERT(__kickos_ram_start, __kickos_ram_end)
KICKOS_POOL_ARENA_ASSERT(__kickos_ram_start, __kickos_ram_end)
#endif
