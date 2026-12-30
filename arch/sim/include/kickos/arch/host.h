// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What a program of the sim asks of the PC, each a call of its own: nothing else of a program's
// reaches the PC's libraries. arch/sim/sim.cc answers them, on the calling thread's kernel stack.

#ifndef KICKOS_ARCH_HOST_H
#define KICKOS_ARCH_HOST_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// The clock the kernel reads, in nanoseconds: the counter a board opens to its programs.
uint64_t kickos_host_clock(void);

// Sends `n` bytes to the wire of every simulated UART, the process's standard output.
void kickos_host_write(void const* bytes, size_t n);

// The FIFO of the loopback UART of interrupt line `line` was filled: its interrupt comes once the
// load has left.
void kickos_host_uart_load(int line);

#ifdef __cplusplus
}
#endif

#endif
