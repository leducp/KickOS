// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The SPI driver class. It must keep compiling as C.
//
// ONE SET OF CALLS, TWO KINDS OF BUS. A handle reaches the task's OWN bus, through the chip's engine on
// a register window the task holds, or one ANOTHER TASK SERVES, through messages (<kickos/sys/bus.h>) to
// that task's endpoint. kos_spi_bus_open picks by what the composition gave the caller, and the caller's
// code is the same for both. Where the two differ, the call below says so: "an own bus", "a served bus".
//
// A task may hold several buses open at once, of both kinds, each through its own kos_spi_bus: no state
// is kept outside that object and the devices opened on it.
//
// ONE ENGINE PER IMAGE: the chip's packaged SPI driver carries this class and its engine, and on a chip
// with no SPI engine the class serves the buses of other tasks alone. A SECOND definition of the class in
// an image goes unreported where it covers every call the image makes: it keeps the driver's archive member
// out of the link and is driven instead. One that misses a call fails the link on duplicate symbols.

#ifndef KICKOS_DRIVER_SPI_H
#define KICKOS_DRIVER_SPI_H

#include <kickos/sys/abi.h> // kos_cap_t, KOS_EP_MSG_MAX
#include <kickos/sys/bus.h> // kos_bus_seg / kos_bus_mode / kos_bus_cs_policy

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

    enum
    {
        KOS_SPI_SEG_MAX = KOS_BUS_SEG_MAX,

        // Controller words one device's configuration folds down to, kept in the handle.
        KOS_SPI_PROG_WORDS = 2,

        // The LARGEST transfer this API accepts, in bytes: the inline endpoint budget, not
        // a property of any controller.
        KOS_SPI_XFER_MAX = KOS_EP_MSG_MAX - (int)sizeof(struct kos_bus_req)
                           - KOS_SPI_SEG_MAX * (int)sizeof(struct kos_bus_seg)
    };

    // The bus's identity is an argument of the open, never a field here. A served bus uses none of
    // these: its line is its service's.
    struct kos_spi_bus_config
    {
        kos_cap_t irq;  // the pacing IRQ cap, KOS_CAP_NONE when the engine polls
        // The notification that line signals, and the bit it signals there. Both are
        // meaningless when `irq` is KOS_CAP_NONE: the engine then never blocks.
        kos_cap_t notify;
        uint32_t notify_bit;
        // Which of its device's lines `irq` is, for an engine that routes its events onto one.
        uint32_t irq_index;
    };

    // AN OPEN HANDLE has `regs` set for an own bus and `ep` set for a served one, never both, so
    // `regs` 0 alone does not say closed. A CLOSED HANDLE has `regs` 0 and `ep` KOS_CAP_NONE, or 0 as
    // a zero-initialised one has: 0 is standard output's capability, which is never a handle's. A
    // HANDLE IS USED BY THE THREAD THAT OPENED IT (kos_window_index).
    struct kos_spi_bus
    {
        uintptr_t regs;  // where the opening thread reaches the register window, for an own bus
        uint16_t window; // that window's place in the opening thread's spawn list,
                         // KOS_TABLE_NONE for a served bus and in a closed handle
        kos_cap_t ep;    // the endpoint of the service, for a served bus
        void const* board; // IMPLEMENTATION-PRIVATE: the engine's board device row, or null
        kos_cap_t irq;
        kos_cap_t notify;
        uint32_t notify_bit;
    };

    struct kos_spi_device_config
    {
        uint32_t hz;       // 0 only where the engine fixes one rate for the whole bus
        uint8_t slot;      // this device's slot on the bus, < KOS_BUS_DEV_MAX
        uint8_t mode;      // enum kos_bus_mode
        uint8_t word_bits; // 0 = the 8-bit default
        uint8_t cs_policy; // enum kos_bus_cs_policy
        uint8_t cs_index;  // the controller CS line, or the GPIO pin slot
        uint8_t rsv[3];    // reserved zero
    };

    struct kos_spi_device
    {
        struct kos_spi_bus* bus;           // the bus this handle was issued against
        uint32_t hz;                       // the rate kos_spi_device_open reported
        uint32_t prog[KOS_SPI_PROG_WORDS]; // IMPLEMENTATION-PRIVATE controller words
        uint8_t slot;
        uint8_t mode;
        uint8_t word_bits;
        uint8_t cs_policy;
        uint8_t cs_index;
        uint8_t rsv[3];
    };

    // Bind the object to the bus `name` names and bring it up to the point where a device can
    // be opened against it. Returns 0, or a negative kos_errno. Nothing may transfer before
    // it returns 0.
    //
    // THE BUS IS OPENED BY ITS NAME, and only the task's entry thread opens by name. In this order:
    //   1. an OWN bus: the board device of that name ("/dev/spi0") gives the raw device, and the
    //      caller's grant of that device gives the window (kos_grant_mmio);
    //   2. a SERVED bus: the caller's use of the path `name` gives the endpoint of the task that serves
    //      it (kos_grant_endpoint). Any path a composition serves a bus under will do.
    // So a task that drives a bus and serves it under the same name opens its own window.
    //
    // On an own bus the engine does its whole bring-up here, so the caller already holds the window
    // grant and, where the engine is interrupt-paced, the line cap. On a served one the open sends
    // nothing: the service brought the controller up, and a dead one is reported by the first call that
    // sends.
    //
    //   -KOS_EINVAL   a null argument, or a line or notification the engine needs and was not handed or
    //                 cannot bind.
    //   -KOS_ENOENT   a name no SPI row of the board carries and no endpoint of the caller has.
    //   -KOS_EACCES   a row the caller holds neither the raw device nor an endpoint of, or one of its
    //                 pins, or the port of a GPIO chip select that the engine drives itself.
    //   -KOS_EPERM    a bring-up store the platform refused or discarded.
    //   -KOS_EBUSY    a block the kernel holds.
    //   -KOS_EIO      a block that never left reset, or never finished the frames a dead driver left.
    //   -KOS_ENOTSUP  a block the chip cannot gate, or a window opened on a chip with no SPI engine.
    //
    // A refusal but one for a null argument leaves the handle closed.
    int32_t kos_spi_bus_open(struct kos_spi_bus* b, char const* name,
                             struct kos_spi_bus_config const* cfg);

    // kos_spi_bus_open for a thread handed its window by its spawn, as every packaged driver's
    // is. IT NEVER REACHES A SERVICE. `window` is the place of the controller's device window in the
    // calling thread's spawn list, as kos_window_get takes it: -KOS_EBADF for a place that holds none,
    // or one shorter than the engine's register block. `device` is that window's /raw path, which
    // finds the board device for an engine that reads one, which muxes the pins it wires and
    // answers -KOS_ENOENT for a path no board device is over; null for a device no board entry
    // wires. A refusal but one for a null `b` or `cfg` leaves the handle closed.
    int32_t kos_spi_bus_open_window(struct kos_spi_bus* b, uint32_t window, char const* device,
                                    struct kos_spi_bus_config const* cfg);

    // Issue a device handle against an open bus. Returns THE BIT CLOCK THE DEVICE WILL
    // ACTUALLY BE CLOCKED AT, rounded DOWN, or a negative kos_errno. NEVER an echo of
    // cfg->hz; an engine that can neither program the rate nor read the divider back REFUSES.
    // cfg->hz == 0 is admitted only by an engine that fixes one rate for the whole bus at
    // kos_spi_bus_open, and reports that rate; an engine that keeps a rate per device refuses it
    // -KOS_EINVAL, the rate its controller holds being another device's.
    //
    // A well-formed request this controller cannot express is -KOS_ENOTSUP rather than
    // something quietly ignored, so cs_policy and mode are worth setting deliberately. A bus that is
    // not open is -KOS_EINVAL.
    //
    // A SERVED BUS adds the refusals of its service, -KOS_EACCES for a slot or a right the
    // composition did not give the caller, and those of kos_call, -KOS_ECONNREFUSED for a dead service
    // among them. A reply the service malformed is -KOS_EIO, one carrying no rate included.
    //
    // THE HANDLE IS NOT REVALIDATED ON EVERY TRANSFER: it holds a pointer to its bus and the
    // folded controller words, so it must not outlive the bus and must not be copied to
    // another bus by hand.
    int32_t kos_spi_device_open(struct kos_spi_device* d, struct kos_spi_bus* b,
                                struct kos_spi_device_config const* cfg);

    // The segment arithmetic both kinds of bus apply. Returns 0, or the negative kos_errno
    // kos_spi_transfer owes its caller.
    static inline int32_t kos_spi_seg_check(struct kos_bus_seg const* seg, uint8_t nseg,
                                           uint32_t len)
    {
        uint32_t sum = 0u;

        if (seg == 0)
        {
            return -KOS_EINVAL;
        }
        if (nseg < 1u)
        {
            return -KOS_EINVAL;
        }
        if (nseg > (uint8_t)KOS_SPI_SEG_MAX)
        {
            return -KOS_EINVAL;
        }
        if (len == 0u)
        {
            return -KOS_EINVAL;
        }
        if (len > (uint32_t)KOS_SPI_XFER_MAX)
        {
            return -KOS_EINVAL;
        }
        for (unsigned i = 0u; i < nseg; i++)
        {
            if (seg[i].flags != 0u)
            {
                return -KOS_EINVAL;
            }
            if (seg[i].rsv != 0u)
            {
                return -KOS_EINVAL;
            }
            sum += seg[i].len;
        }
        if (sum != len)
        {
            return -KOS_EINVAL;
        }
        return 0;
    }

    // Clock one transaction to `d`: apply its profile, assert its chip select, clock `len`
    // bytes full duplex across `nseg` segments, release the chip select. Returns `len`, or a
    // negative kos_errno. An engine that finds its controller no longer moving bytes answers
    // -KOS_EIO, with the controller stopped and the chip select released; `buf` is then unspecified.
    // A served bus adds what kos_spi_device_open says of it, and -KOS_EPIPE for a service that died
    // with the request in hand, which says nothing of what reached the device.
    //
    // `buf` IS IN PLACE AND FULL DUPLEX: it holds the bytes to send on entry and the bytes
    // received on return, one byte per frame. A caller that wants its outgoing bytes back
    // must keep its own copy.
    //
    // ONE CHIP-SELECT BRACKET SPANS ALL SEGMENTS: nothing deasserts between them. `len` must
    // equal the sum of the segment lengths, or -KOS_EINVAL.
    //
    // kos_bus_seg.flags are the I2C phase controls; a non-zero flags or rsv here is
    // -KOS_EINVAL rather than something quietly dropped.
    //
    // THERE IS NO SHORT TRANSFER. `len` above KOS_SPI_XFER_MAX is -KOS_EINVAL on both kinds of
    // bus: a half-clocked transaction cannot be resumed, its chip select having
    // already been released. A consumer moving more splits it into transactions the target
    // accepts as separate.
    int32_t kos_spi_transfer(struct kos_spi_device* d, struct kos_bus_seg const* seg, uint8_t nseg,
                             unsigned char* buf, uint32_t len);

    // Quiesce the bus: the controller stopped, every interrupt source the engine armed
    // disarmed, the chip select left at its idle level. Returns 0, or a negative kos_errno.
    // Idempotent. On a served bus it closes the handle alone: the controller runs on for the other
    // clients of its service.
    //
    // RELEASES NOTHING. The window grant, the line cap and the endpoint cap belong to the
    // consumer that acquired them and are still held after this returns. A block the open
    // enabled through kos_periph_enable is disabled again where the chip can, which on one whose
    // bus gates it per privilege makes its registers fault until the next open. Device handles
    // issued against this bus are dead once it returns and must not be transferred through.
    int32_t kos_spi_bus_close(struct kos_spi_bus* b);

    // BLOCKING, WITH NO DEADLINE ANY ARGUMENT HERE CAN EXPRESS. kos_call takes one, but these
    // calls name none, so a served bus is called with KOS_NEVER and a transfer against a service that
    // stopped replying blocks that thread forever. What saves it is the endpoint dead for good,
    // no receiver left and no holder able to seat one: the parked caller wakes with
    // -KOS_ECONNREFUSED. An image that keeps a receive-bearing or handout-bearing cap alive
    // outside the service thread defeats that.

#ifdef __cplusplus
}
#endif

#endif
