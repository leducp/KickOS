// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#ifndef KICKOS_ARCH_COMMON_BEFORE_COPY_H
#define KICKOS_ARCH_COMMON_BEFORE_COPY_H

#include <kickos/board_config.h>

// Marks every function that runs up to the end of kickos_ranges_init. Under KICKOS_KERNEL_IN_RAM the
// rest of the kernel's code is not in RAM before that, so these stay in flash.
#if KICKOS_KERNEL_IN_RAM
#define KICKOS_BEFORE_COPY __attribute__((section(".text.kickos_before_copy")))
#else
#define KICKOS_BEFORE_COPY
#endif

#endif
