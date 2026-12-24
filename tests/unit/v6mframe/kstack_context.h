// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The context of an arch whose trap entry runs on a per-thread kernel stack, included ahead of
// every header in place of the sim's kickos/arch/context.h, which has no kernel_sp.

#ifndef KICKOS_TESTS_UNIT_V6MFRAME_KSTACK_CONTEXT_H
#define KICKOS_TESTS_UNIT_V6MFRAME_KSTACK_CONTEXT_H

#include <stddef.h>
#include <stdint.h>

// The guard of the header this one replaces.
#define KICKOS_ARCH_CONTEXT_H

#define ARCH_CONTEXT_SIZE 2048

struct arch_context
{
    alignas(16) unsigned char opaque[ARCH_CONTEXT_SIZE];
    uintptr_t kernel_sp;
};

#endif
