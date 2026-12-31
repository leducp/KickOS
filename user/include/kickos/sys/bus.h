// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The SPI/I2C bus-service wire ABI: the request and reply structs a client and a bus driver exchange 1:1
// over a kos_call endpoint. Fixed-width, naturally aligned, no compiler pragmas; native endianness is
// fine, the payload is kernel-copied within one machine and never crosses a link.

#ifndef KICKOS_SYS_BUS_H
#define KICKOS_SYS_BUS_H

#include <stdint.h>

#include <kickos/sys/static_assert.h>

#ifdef __cplusplus
extern "C"
{
#endif

// proto (kos_bus_req.proto): sanity tag, the driver rejects a mismatch.
enum kos_bus_proto
{
    KOS_BUS_SPI = 0,
    KOS_BUS_I2C = 1
};

// op (kos_bus_req.op). XFER clocks, CONFIG answers the rate the request's setting gives and keeps nothing.
// BEGIN holds the bus for the caller until END or the deadline that follows its header: between the two the
// service takes requests on its hold endpoint alone, XFER and END, and from the holder alone. CS_FIND answers
// the number of a chip select, one byte, for its name in the board file, which follows the header with its final
// zero: the setting in the header says nothing. I2C has XFER and CONFIG only.
enum kos_bus_op
{
    KOS_BUS_OP_XFER = 0,
    KOS_BUS_OP_CONFIG = 1,
    KOS_BUS_OP_BEGIN = 2,
    KOS_BUS_OP_END = 3,
    KOS_BUS_OP_CS_FIND = 4
};

// Max segments in one request (bounds the inline framing arithmetic below).
enum
{
    KOS_BUS_SEG_MAX = 8
};

// kos_bus_seg.flags, the I2C phase controls. An SPI request has no segment.
enum kos_bus_seg_flags
{
    KOS_BUS_SEG_RD = 1 << 0,  // I2C: this segment reads (absent = writes)
    KOS_BUS_SEG_STOP = 1 << 1 // I2C: STOP after this segment (absent = repeated START)
};

// kos_bus_req.mode bits. SPI: clock polarity/phase + bit order. I2C: address width.
enum kos_bus_mode
{
    KOS_BUS_MODE_CPOL = 1 << 0,      // SPI clock idle level
    KOS_BUS_MODE_CPHA = 1 << 1,      // SPI sample edge
    KOS_BUS_MODE_LSB_FIRST = 1 << 2, // SPI shift LSB first
    KOS_BUS_ADDR_10BIT = 1 << 0      // I2C 10-bit addressing (overlaps CPOL: distinct protos)
};

// Every call to a bus service starts with this header. A kos_bus_deadline follows it in an XFER and in an SPI
// BEGIN, and in no other op. Then, for I2C, nseg kos_bus_seg, then the payload bytes (SPI: the bytes to send, as
// many as come back; I2C: wr-segment bytes only, rd segments carry no request bytes).
struct kos_bus_req
{
    uint8_t proto;  // enum kos_bus_proto
    uint8_t op;     // enum kos_bus_op
    uint8_t device; // SPI: the chip select, a place in the board's row or KOS_SPI_CS_NONE; I2C: 0
    uint8_t nseg;   // I2C XFER: 1 .. KOS_BUS_SEG_MAX; else 0
    // The setting of the device, which the service applies to this request alone.
    uint32_t hz;       // target clock, rounded down
    uint16_t addr;     // I2C 7/10-bit address (width flag in mode); SPI 0
    uint8_t mode;      // enum kos_bus_mode
    uint8_t word_bits; // SPI frame size, 0 for 8
};

// The kos_monotonic_t by which a transfer or an SPI transaction is over, in two words so that every ABI lays the
// struct out alike.
struct kos_bus_deadline
{
    uint32_t lo;
    uint32_t hi;
};

struct kos_bus_seg
{
    uint16_t len;  // bytes clocked in this segment
    uint8_t flags; // enum kos_bus_seg_flags
    uint8_t rsv;
};

// Reply payload: the SERVICE-level result. The kernel-level status is kos_call's
// return; this status is the driver's own outcome. rx bytes follow (SPI: as many as were sent;
// I2C: rd-segment data concatenated).
struct kos_bus_rsp
{
    int16_t status; // 0, or a negative KOS_E*-taxonomy service error
    uint16_t len;   // rx bytes following
};

// Inline budget under KOS_EP_MSG_MAX (256): the 12 B header and the 8 B deadline leave an SPI transfer 236 B of
// data, and 8 * 4 B segs an I2C one 204 B.
KOS_STATIC_ASSERT(sizeof(struct kos_bus_req) == 12, "kos_bus_req must stay 12 bytes (wire ABI)");
KOS_STATIC_ASSERT(sizeof(struct kos_bus_deadline) == 8, "kos_bus_deadline must stay 8 bytes (wire ABI)");
KOS_STATIC_ASSERT(sizeof(struct kos_bus_seg) == 4, "kos_bus_seg must stay 4 bytes (wire ABI)");
KOS_STATIC_ASSERT(sizeof(struct kos_bus_rsp) == 4, "kos_bus_rsp must stay 4 bytes (wire ABI)");

#ifdef __cplusplus
}
#endif

#endif
