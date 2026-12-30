// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A raw aligned buffer, so the freestanding kernel TUs that embed it in the TCB never pull in
// <ucontext.h>. The sim backend casts it to its private layout and static_asserts the fit.

#ifndef KICKOS_ARCH_CONTEXT_H
#define KICKOS_ARCH_CONTEXT_H

#include <stddef.h>
#include <stdint.h>

#define ARCH_CONTEXT_SIZE 2048

// The x86-64 psABI puts a thread's thread_locals below its thread pointer. What arch_context_tls
// writes at the pointer is above them.
#define KICKOS_ARCH_TLS_TCB 0
#define KICKOS_ARCH_TLS_ABOVE 32

struct arch_context
{
    // The top of the thread's kernel stack block, which arch/sim/sim.cc runs the kernel and the
    // signal handlers on. Zero on idle.
    uintptr_t kernel_sp;
    alignas(16) unsigned char opaque[ARCH_CONTEXT_SIZE];
};

#endif
