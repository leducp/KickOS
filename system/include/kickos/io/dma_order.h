// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The barrier between a driver's accesses to a device's registers and those to the memory the device reads
// and writes by itself. An architecture not named here has none, and a driver of a bus master adds it.

#ifndef KICKOS_IO_DMA_ORDER_H
#define KICKOS_IO_DMA_ORDER_H

#if defined(__arm__) || defined(__aarch64__)
// Every access ahead of it is complete, for the device too, before any access after it starts. A C++ fence
// orders for the other cores alone: on armv8a it is DMB ISH, and a bus master is outside that domain.
static inline void dma_order()
{
    __asm volatile("dsb sy" ::: "memory");
}
#elif defined(__riscv)
// Every access ahead of it, to memory and to a device, is before any access after it.
static inline void dma_order()
{
    __asm volatile("fence iorw, iorw" ::: "memory");
}
#endif

#endif
