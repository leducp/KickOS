// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The per-thread carve off the LOW end of the thread's own stack, so it costs no MPU
// descriptor of its own: a pool thread's libc state first (tls_libc_carve bytes, whose last
// KICKOS_REENT_CELL_WORDS words are the cell that ends where the TLS block starts), then the TLS
// block, which the thread pointer names less the image's offset (tls_thread_pointer). Idle's
// stack carries the TLS block at most.
//
// Where the thread pointer is no register (ARCH_TLS_REGISTER), a program finds it from its libc
// state, the base of its stack block.

#ifndef KICKOS_TLS_H
#define KICKOS_TLS_H

#include <stddef.h>
#include <stdint.h>

namespace kickos
{

struct Thread;

// Each image's TLS block is its own span of the link's one thread-local segment (<kickos/sys/
// image.h>), at the image's offset in it, `image` naming the image of the thread's task
// (task_image).

// Image `image`'s TLS block: zero where the board compiles no TLS, and where the image declares
// no thread_local.
size_t tls_block_size(size_t image);

// The thread pointer of a thread of image `image` whose TLS block starts at `block`: below it
// by the image's offset in the segment, so that the image's own offsets land in its block.
uintptr_t tls_thread_pointer(size_t image, uintptr_t block);

// What a pool thread of image `image` gives its libc state below the TLS block, from the image's
// header.
size_t tls_libc_carve(size_t image);

// What a pool thread's stack pays: its libc state and the TLS block.
size_t tls_pool_carve_size(size_t image);

// What `t`'s stack pays: tls_pool_carve_size(), or for an idle TCB the TLS block alone, and nothing
// where the thread pointer is no register.
size_t tls_carve_size(Thread const* t);

// `block` is the TLS block's start, copied from image `image`'s template. Safe with a zero block
// size.
void tls_seat(void* block, size_t image);

// True iff a pool thread's stack block at (base, size) can carry its carve: on the
// stack alignment and larger than the carve.
bool tls_stack_admissible(uintptr_t base, size_t size, size_t image);

// Answers the stack base as the kernel reaches it; null where nothing was carved. Panics on a
// stack the carve does not fit.
// A pointer and no aggregate: a returned struct costs thread_create a stack slot on the
// kstacks-0 syscall path, whose red zone has four bytes to spare.
void* tls_carve(Thread const* t, void* stack_base, size_t stack_size);

}

#endif
