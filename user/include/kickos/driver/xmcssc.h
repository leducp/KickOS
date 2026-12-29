// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The XMC4800 USIC SSC (SPI) bus SERVICE, the XMC sibling of the K64F DSPI service
// (<kickos/driver/k64dspi.h>). A client reaches it through the SPI class
// <kickos/driver/spi.h>.
//
// Chip select is the controller's own HARDWARE line, one the board file names. SCTR.FLE=63 hands the frame
// end to the software TCSR.SOF/EOF markers, so MSLS asserts on the first word and releases only
// after the last, or at the end of a transaction. PCR.FEM (RM 18.4.5.1) is what holds it in between, however late software is with
// the next word: on the board, a frame of 4 words gives 2 edges of MSLS with FEM set, and 8 with
// FEM clear, one pulse for each word.
//
// THE DATA PATH IS INTERNAL LOOP-BACK (DX0 = own transmitter, RM 18.2.3.5): rx == tx entirely
// on-chip, and SELO0 is armed but NEVER routed to a port pin, the IOCR pin-mux staying
// privileged and untouched. So no test witnesses the MSLS hold.

#ifndef KICKOS_DRIVER_XMCSSC_H
#define KICKOS_DRIVER_XMCSSC_H

#ifdef __cplusplus
extern "C"
{
#endif

    struct kos_driver_start;

    // The SPI bus driver's START. Returns 0, or a negative -KOS_E*.
    int xmc_spi0_start(struct kos_driver_start const* start);

#ifdef __cplusplus
}
#endif

#endif
