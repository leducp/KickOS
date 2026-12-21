// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// QEMU virt RV64 IRQ-driven buffered UART console driver on the NS16550A, taken at the console
// handover.
//
// This task's stdout is the kernel console, which the wire does not carry while this driver
// owns the UART.

#ifndef KICKOS_DRIVER_NS16550IRQ_H
#define KICKOS_DRIVER_NS16550IRQ_H

#ifdef __cplusplus
extern "C"
{
#endif

    struct kos_driver_instance;

    // The driver's START. Returns 0, or -1 on any failure.
    // The task's priority must be at or above every stdout client's: a rendezvous donates none.
    int ns16550irq_console_start(struct kos_driver_instance* instance);

#ifdef __cplusplus
}
#endif

#endif
