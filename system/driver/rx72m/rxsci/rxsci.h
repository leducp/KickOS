// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// RX72M SCI buffered IRQ-driven userspace UART driver.
//
// TXI and RXI are EDGE. ERI, a group-interrupt source, is LEVEL and is claimed because a frame in
// error raises it alone, no RXI, and stops reception until kos_uart_read has cleared the error
// flags (UM sec.42.3.9 p.2241). TEI, LEVEL too, is NOT claimed: kos_uart_flush polls TEND.
//
// The RX MPU checks every user-mode access over the whole address space, SFR aperture
// included, with no carve-out (UM sec.17.1 and Table 17.1). 16 bytes is the MPU minimum,
// so the SCI window also exposes SNFR..TDRL at +0x08..+0x0F.

#ifndef KICKOS_DRIVER_RX72M_RXSCI_H
#define KICKOS_DRIVER_RX72M_RXSCI_H

#ifdef __cplusplus
extern "C"
{
#endif

    struct kos_driver_start;

    // The driver's START. The IRQ thread runs one priority above the task's, which must sit at
    // or above every stdout client's: a rendezvous has no priority inheritance. Returns 0, or
    // -1 on any failure.
    int rxsci_console_start(struct kos_driver_start const* start);

#ifdef __cplusplus
}
#endif

#endif
