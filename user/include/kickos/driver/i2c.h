// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The I2C driver class: the contract every I2C backend implements. It must keep compiling as
// C: the same code links from the kernel and from unprivileged userspace.
//
// Only the kos_i2c_* names have C linkage, and an image holds one definition of them: the class
// front, or a mock. An engine is C++ in the namespace of its hardware block and is reached
// through the front alone.
//
// A task may hold several buses open at once, each through its own kos_i2c_bus: an engine keeps
// no state outside that object and the devices opened on it.
//
// What this class does not promise, because some controller cannot honour it:
//
//   1. No late ACK decision: no hook inspects a received byte and then picks ACK or NACK.
//   2. No hardware timeout: no backend arms a controller watchdog (see the deadline of
//      kos_i2c_transfer, which is software and mandatory). A controller whose own timeout cannot
//      be turned off states it at its engine's definition; a device that stretches past it is
//      -KOS_EIO.
//   3. No NACK detail beyond phase and position.
//   4. No bus-busy call: one controller has no such bit.
//
// The error codes carry their POSIX meaning, as Linux Documentation/i2c/fault-codes.rst applies
// it to I2C. kos_i2c_transfer lists them.

#ifndef KICKOS_DRIVER_I2C_H
#define KICKOS_DRIVER_I2C_H

#include <kickos/sys/abi.h> // kos_cap_t, KOS_EP_MSG_MAX
#include <kickos/sys/bus.h> // kos_bus_seg / kos_bus_mode / KOS_BUS_SEG_RD / KOS_BUS_SEG_STOP

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

    enum
    {
        KOS_I2C_SEG_MAX = KOS_BUS_SEG_MAX,

        // Controller words one device's configuration folds down to, kept in the handle.
        KOS_I2C_PROG_WORDS = 2,

        // The largest transfer this API accepts, in bytes: the inline endpoint budget.
        KOS_I2C_XFER_MAX = KOS_EP_MSG_MAX - (int)sizeof(struct kos_bus_req)
                           - KOS_I2C_SEG_MAX * (int)sizeof(struct kos_bus_seg),

        // How far out a transfer deadline may lie, in milliseconds. A held SCL stops every
        // device on the bus.
        KOS_I2C_DEADLINE_MAX_MS = 1000,

        // The highest SCL rate an engine programs, in hertz: Fast-mode Plus (UM10204 Rev.7
        // sec.5.2). Hs-mode and Ultra Fast-mode (sec.5.3, sec.5.4) are not this class's transaction.
        KOS_I2C_HZ_MAX = 1000000,

        // The most interrupt lines one bus's device has.
        KOS_I2C_LINES_MAX = 4
    };

    // What an engine tells the shared checks below about its controller. A controller with one
    // rate for the whole bus, or one that cannot clock an address alone, adds its bit with its
    // engine: the first takes the rate at kos_i2c_bus_open and answers -KOS_ENOTSUP to a device
    // asking for less, the second probes with a one-byte read.
    enum kos_i2c_engine
    {
        KOS_I2C_ENGINE_ADDR_10BIT = 1 << 0 // sends a 10-bit address
    };

    // What an interrupt-paced engine parks on.
    struct kos_i2c_bus_config
    {
        // The caps of the lines of the bus's device, in the order its chip lists them, and
        // KOS_CAP_NONE past the last.
        kos_cap_t irq[KOS_I2C_LINES_MAX];
        // The notification those lines signal and the bit they raise there. The caller must have
        // watched each line onto that bit (kos_watch), once for the line's life.
        kos_cap_t notify;
        uint32_t notify_bit;
    };

    // A closed handle has `regs` 0 and `ep` KOS_CAP_NONE; an open one never has both. A handle
    // is used by the thread that opened it (kos_window_index).
    struct kos_i2c_bus
    {
        uintptr_t regs;  // where a local engine's opening thread reaches its window
        uint16_t window; // that window's place in the opening thread's spawn list,
                         // KOS_TABLE_NONE in a proxy's handle and in a closed one
        kos_cap_t ep;    // a proxy's cap on the bus service endpoint
        uint32_t notify_bit;
        void const* board; // engine-private: the board device row
    };

    struct kos_i2c_device_config
    {
        uint32_t hz;    // a ceiling, never 0
        uint16_t addr;  // 7-bit address, or 10-bit with KOS_BUS_ADDR_10BIT in mode
        uint8_t slot;   // this device's slot on the bus, < KOS_BUS_DEV_MAX
        uint8_t mode;   // enum kos_bus_mode; only KOS_BUS_ADDR_10BIT is an I2C bit
        uint8_t rsv[4]; // reserved zero
    };

    struct kos_i2c_device
    {
        struct kos_i2c_bus* bus;           // the bus this handle was issued against
        uint32_t hz;                       // the rate kos_i2c_device_open reported
        uint32_t prog[KOS_I2C_PROG_WORDS]; // engine-private controller words
        uint16_t addr;
        uint8_t slot;
        uint8_t mode;
    };

    // The checks every kos_i2c_bus_open makes before it touches the bus. Returns 0 or
    // -KOS_EINVAL. The front runs it before the engine sees the call.
    static inline int32_t kos_i2c_bus_cfg_check(char const* name,
                                                struct kos_i2c_bus_config const* cfg)
    {
        if (name == 0 or cfg == 0 or cfg->notify_bit > 31u)
        {
            return -KOS_EINVAL;
        }
        return 0;
    }

    // Bind the object to the bus `name` and bring it up to the point where a device can be
    // opened against it. Returns 0 or a negative kos_errno. Nothing may transfer before it
    // returns 0. `*b` is written on every return and is a closed handle on a failure.
    //
    // The bus is opened by its class name, "/dev/i2c0", never by address. A local engine finds
    // the board device of that name in <board_devices.h> and reaches its window through the
    // grant of that row's device (kos_grant_mmio), which answers for the task's entry thread only.
    //
    // A local engine does its whole bring-up here, pins included. The caller holds the window
    // grant, the authority kos_pinmux_set asks for, the lines and their notification. The engine
    // routes the row's pins itself: pins[0] is SCL, pins[1] is SDA, and each `select` is the
    // whole word kos_pinmux_set takes. A caller never routes a bus pin.
    //
    // The engine binds the calling thread to `cfg->notify` (kos_notify_bind) and parks on its
    // bit between events, so every later call on this bus is that thread's. The thread stays
    // bound after a failure past the bind, as after a close.
    //
    // The line recovery runs here and nowhere else: at most nine SCL pulses while SDA reads low,
    // and a STOP each time SDA reads high, until both lines stay released. Another master may
    // own a line still held after it, or a device is wedged, and the engine cannot tell which.
    // The recovery clocks SCL, so on a bus with a second master, open while that master is
    // silent. An engine whose controller cannot clock SCL alone answers -KOS_EBUSY for a bus it
    // sees held.
    //
    // There is no deadline and no open-ended wait: every wait in open and close is a fixed
    // sequence, and each engine states its worst case for both, in time, at its definition.
    //
    // Errors:
    //   -KOS_EINVAL   what kos_i2c_bus_cfg_check refuses, a null `b`, or a line or notification
    //                 the engine needs and was not handed or cannot bind.
    //   -KOS_ENOENT   no I2C bus of the board carries that name on a block this engine drives.
    //   -KOS_EACCES   the thread lacks the grant of the bus's device.
    //   -KOS_EBUSY    the kernel holds one of the bus's pins, or a line is still held after
    //                 the recovery.
    //   -KOS_EIO      the controller did not take its bring-up.
    //   -KOS_ENOTSUP  the platform gives the controller no clock this engine can run it at.
    //   Any other refusal of kos_periph_enable or kos_pinmux_set comes back as the kernel
    //   answered it.
    // Every failure leaves the block disabled and the pins at their `release` word.
    int32_t kos_i2c_bus_open(struct kos_i2c_bus* b, char const* name,
                             struct kos_i2c_bus_config const* cfg);

    // kos_i2c_bus_open for a thread handed its window by its spawn, as every packaged driver's
    // is. `window` is the place of the controller's device window in the calling thread's
    // spawn list, as kos_window_get takes it: -KOS_EBADF for a place that holds none, or one
    // shorter than the engine's register block. `device` is that window's /raw path, which
    // finds the board device: -KOS_EINVAL for a null one, -KOS_ENOENT for one no I2C bus of the
    // board is wired over. Every other code is kos_i2c_bus_open's.
    int32_t kos_i2c_bus_open_window(struct kos_i2c_bus* b, uint32_t window, char const* device,
                                    struct kos_i2c_bus_config const* cfg);

    // The cfg checks every engine makes, malformed before unsupported. `engine` is the caller's
    // enum kos_i2c_engine bits. Returns 0, -KOS_EINVAL or -KOS_ENOTSUP. The front runs it before
    // the engine sees the call.
    static inline int32_t kos_i2c_device_cfg_check(struct kos_i2c_device_config const* cfg,
                                                   uint32_t engine)
    {
        uint8_t const known = (uint8_t)KOS_BUS_ADDR_10BIT;
        uint16_t top = 0x7Fu;

        if (cfg == 0 or cfg->slot >= (uint8_t)KOS_BUS_DEV_MAX
            or (cfg->mode & (uint8_t)~known) != 0u)
        {
            return -KOS_EINVAL;
        }
        for (unsigned i = 0u; i < sizeof(cfg->rsv); i++)
        {
            if (cfg->rsv[i] != 0u)
            {
                return -KOS_EINVAL;
            }
        }
        if ((cfg->mode & known) != 0u)
        {
            top = 0x3FFu;
        }
        if (cfg->addr == 0u or cfg->addr > top or cfg->hz == 0u)
        {
            return -KOS_EINVAL;
        }
        if ((cfg->mode & known) != 0u and (engine & (uint32_t)KOS_I2C_ENGINE_ADDR_10BIT) == 0u)
        {
            return -KOS_ENOTSUP;
        }
        return 0;
    }

    // Issue a device handle against an open bus. Returns the SCL frequency this device is
    // clocked under, in hertz, or a negative kos_errno; never an echo of cfg->hz. `*d` is
    // written on every return and is all zero on a failure.
    //
    // `cfg->hz` is a ceiling: the engine takes the fastest setting that does not exceed it. A
    // value above what the controller reaches, KOS_I2C_HZ_MAX at most, is rounded down, never
    // refused.
    //
    // It is pure: it validates, derives the controller words and stores them, reading and
    // writing no controller register, so it neither waits nor meets a held bus. The words reach
    // the controller at the start of each transfer.
    //
    // The reported rate is a ceiling on the wire. SCL rise and fall depend on bus capacitance
    // and pull-ups, which no controller can measure, and they only lengthen a period. The rate is
    // the setting's with both taken as nothing, rounded up to a whole hertz, so a real bus runs
    // under it.
    //
    // It stays the rate for the life of the handle. An engine on a chip whose peripheral clock
    // can change after boot derives the words again at the start of a transfer, with the
    // reported rate as the ceiling, or answers that transfer -KOS_ENOTSUP.
    //
    // Errors: what kos_i2c_device_cfg_check refuses; -KOS_EINVAL for a null pointer or a closed
    // bus; -KOS_ENOTSUP for a rate under the slowest the controller reaches or a clock the chip
    // cannot report; -KOS_EBUSY for a slot another client holds.
    //
    // The handle is not revalidated on every transfer: it holds a pointer to its bus and the
    // folded controller words, so it must not outlive the bus or be copied to another bus.
    int32_t kos_i2c_device_open(struct kos_i2c_device* d, struct kos_i2c_bus* b,
                                struct kos_i2c_device_config const* cfg);

    // The segment checks every backend applies. Returns 0, or the negative kos_errno
    // kos_i2c_transfer owes its caller.
    //
    // The last segment must carry KOS_BUS_SEG_STOP. The wire ABI can express a list without one,
    // but the transaction would return with the bus owned and SCL held, stopping every other
    // device on it.
    //
    // A zero-length write segment is legal: it is the address-only presence probe, where the
    // address byte's acknowledgement is the whole result. A zero-length read segment is never
    // legal.
    static inline int32_t kos_i2c_seg_check(struct kos_bus_seg const* seg, uint8_t nseg,
                                            uint32_t len)
    {
        uint32_t sum = 0u;
        uint8_t const known = (uint8_t)(KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP);

        if (seg == 0 or nseg < 1u or nseg > (uint8_t)KOS_I2C_SEG_MAX
            or len > (uint32_t)KOS_I2C_XFER_MAX)
        {
            return -KOS_EINVAL;
        }
        for (unsigned i = 0u; i < nseg; i++)
        {
            if ((seg[i].flags & (uint8_t)~known) != 0u or seg[i].rsv != 0u)
            {
                return -KOS_EINVAL;
            }
            if ((seg[i].flags & (uint8_t)KOS_BUS_SEG_RD) != 0u and seg[i].len == 0u)
            {
                return -KOS_EINVAL;
            }
            sum += seg[i].len;
        }
        if ((seg[nseg - 1u].flags & (uint8_t)KOS_BUS_SEG_STOP) == 0u or sum != len)
        {
            return -KOS_EINVAL;
        }
        return 0;
    }

    // The checks every kos_i2c_transfer makes before it touches a register. `now` is the
    // caller's clock sample. Writes `*xferred` 0. Returns 0, or the negative kos_errno
    // kos_i2c_transfer owes its caller. The front runs it before the engine sees the call.
    static inline int32_t kos_i2c_transfer_check(struct kos_i2c_device const* d,
                                                 struct kos_bus_seg const* seg, uint8_t nseg,
                                                 unsigned char const* buf, uint32_t len,
                                                 kos_monotonic_t until, kos_monotonic_t now,
                                                 uint32_t* xferred)
    {
        int32_t rc = 0;

        if (xferred == 0)
        {
            return -KOS_EINVAL;
        }
        *xferred = 0u;
        rc = kos_i2c_seg_check(seg, nseg, len);
        if (rc != 0)
        {
            return rc;
        }
        if (d == 0 or d->bus == 0 or (d->bus->regs == 0u and d->bus->ep == KOS_CAP_NONE))
        {
            return -KOS_EINVAL;
        }
        if ((len != 0u and buf == 0)
            or until.ns > now.ns + (int64_t)KOS_I2C_DEADLINE_MAX_MS * 1000000)
        {
            return -KOS_EINVAL;
        }
        if (until.ns <= now.ns)
        {
            return -KOS_ETIMEDOUT;
        }
        return 0;
    }

    // Run one transaction against `d`: a START, then each segment in turn, then the STOP the
    // last segment carries. Returns `len`, the whole stream including write bytes, or a negative
    // kos_errno.
    //
    // `buf` is the whole segment stream laid end to end, `len` bytes, one region per segment in
    // order. A write segment sources its bytes from its region and a read segment stores into
    // its region. It is not full duplex.
    //
    // KOS_BUS_SEG_STOP on a segment ends that transaction; without it the next segment starts
    // with a repeated START and the bus is never released. A list may carry several
    // transactions, and the bus is held for the whole list.
    //
    // `until` is a mandatory deadline on the whole list, enforced in software. A deadline more
    // than KOS_I2C_DEADLINE_MAX_MS out, KOS_NEVER included, is -KOS_EINVAL, and one already
    // passed is -KOS_ETIMEDOUT with the bus untouched. It bounds only legitimate activity: a
    // byte in flight, a device stretching the clock. On expiry the transaction is abandoned and
    // -KOS_ETIMEDOUT is returned. Unlike a timed syscall this leaves state behind: the peer saw
    // part of a transaction.
    //
    // The call returns no later than `until` plus the engine's cleanup, a fixed sequence whose
    // worst case the engine states, in time, at its definition. The cleanup lets out the bytes
    // the controller already holds, so a device can receive more than `xferred` counts.
    //
    // A line held at the start is not waited on: another master, a stuck device or a bus an
    // earlier expiry left held answers -KOS_EBUSY at once, with nothing sent. An engine whose
    // controller cannot see it answers -KOS_ETIMEDOUT at `until`.
    //
    // Every timed wait tests its condition once more after the clock sample that found its limit
    // passed: the thread can be preempted between the two, and hardware that finished meanwhile
    // is not a failure.
    //
    // Size `until` for the device, not the byte count. Clock stretching is normal on real
    // sensors and can last for a conversion.
    //
    // A transfer never runs the line recovery. On an error it issues a STOP where it owns the
    // bus and resets its own controller at most; it clocks no SCL pulse. The original error is
    // returned whatever that achieved. A bus it left held is met by the next transfer as
    // -KOS_EBUSY, and freed by kos_i2c_bus_close then kos_i2c_bus_open.
    //
    // Errors:
    //   -KOS_EBUSY      the bus is busy: a line is held at the start, or another client holds
    //                   the bus or device. Nothing was sent.
    //   -KOS_EAGAIN     arbitration was lost. Earlier payload bytes may have reached the
    //                   device, so retry the whole list only if it is repeatable.
    //   -KOS_ETIMEDOUT  `until` passed. Never a controller's own timeout flag.
    //   -KOS_ENXIO      an address was not acknowledged.
    //   -KOS_EIO        a data byte was not acknowledged, or the controller faulted in its own
    //                   sequence: a command or FIFO error, a bus error, an abort that is neither
    //                   a NACK nor lost arbitration.
    //   -KOS_ENOTSUP    a list this controller cannot express, or a clock it cannot follow,
    //                   with the bus untouched.
    //   -KOS_EINVAL     what kos_i2c_transfer_check refuses.
    //   -KOS_ECANCELED  the thread was cancelled in a wait. The transaction was abandoned as on
    //                   expiry.
    //   -KOS_EPERM      a wait refused the thread, which is not the one kos_i2c_bus_open bound.
    //                   The transaction was abandoned as on expiry.
    //
    // `xferred` is mandatory and written before every return, failures included; null is
    // -KOS_EINVAL. It counts payload bytes of `buf` across the whole list that were transferred
    // before the failure: for a write segment the bytes the device acknowledged, for a read
    // segment the bytes stored into `buf`. An address byte is never counted, nor the byte a NACK
    // refused: -KOS_ENXIO lands on a segment boundary, and a device that acknowledged two
    // register-address bytes and refused the next is -KOS_EIO at 2.
    //
    // It never over-counts. On success it is exactly `len`. On an error it is a lower bound,
    // exact wherever the hardware knows: the bytes after it are unproven, not unsent. An engine
    // whose controller places a NACK exactly says so at its definition.
    //
    // There is no short transfer. `len` above KOS_I2C_XFER_MAX is -KOS_EINVAL in every
    // implementation; a consumer moving more splits it into separate transactions. A return
    // below `len` is an error, never a partial success.
    int32_t kos_i2c_transfer(struct kos_i2c_device* d, struct kos_bus_seg const* seg, uint8_t nseg,
                             unsigned char* buf, uint32_t len, kos_monotonic_t until,
                             uint32_t* xferred);

    // Whether a device answers at `d`'s address, by one address-only write: 1 for present, 0
    // for kos_i2c_transfer's -KOS_ENXIO, or any other negative kos_errno of kos_i2c_transfer.
    static inline int32_t kos_i2c_probe(struct kos_i2c_device* d, kos_monotonic_t until)
    {
        struct kos_bus_seg seg;
        unsigned char byte = 0u;
        uint32_t xferred = 0u;
        int32_t rc = 0;

        seg.len = 0u;
        seg.flags = (uint8_t)KOS_BUS_SEG_STOP;
        seg.rsv = 0u;
        rc = kos_i2c_transfer(d, &seg, 1u, &byte, 0u, until, &xferred);
        if (rc == -KOS_ENXIO)
        {
            return 0;
        }
        if (rc < 0)
        {
            return rc;
        }
        return 1;
    }

    // Quiesce the bus: the controller stopped, every interrupt source this backend armed
    // disarmed, both lines released, both pins back at their `release` word, and the block
    // kos_i2c_bus_open enabled disabled again through kos_periph_disable. Returns 0, -KOS_EINVAL
    // for a null `b`, or the kernel's answer where a pin or the block did not go back.
    // Idempotent on a handle kos_i2c_bus_open wrote. It waits on nothing open-ended, and a
    // controller that would not stop is disabled all the same: the handle is closed on every
    // return.
    //
    // It releases nothing else. The window grant, the lines and their notification belong to
    // the consumer and are still held afterwards, the calling thread still bound to the
    // notification. Device handles issued against this bus are dead once it returns.
    int32_t kos_i2c_bus_close(struct kos_i2c_bus* b);

    // Where `xferred` lives on the wire. bus.h names kos_bus_rsp.len "rx bytes following"; on an
    // error return it is `xferred` instead. A write-only transaction makes the two disagree
    // (three bytes transferred, no rx byte to follow), so the sign of `status` decides:
    //
    //   status >= 0   len is rx bytes following, and they follow.
    //   status <  0   no reply payload follows, and len is `xferred`.
    //
    // A reader that sizes its copy by len without reading status reads bytes that are not
    // there. An aborted transaction discards whatever an earlier read segment had stored: the
    // transaction, not the segment, is the unit the client asked for. `status` carries the codes
    // of kos_i2c_transfer unchanged, the NACK phase included.
    //
    // The call blocks, and `until` does not cross the wire: struct kos_bus_req has no deadline
    // field, so a proxy cannot forward its caller's. The deadline a service enforces is the
    // service's own policy; the caller's argument bounds only its local work, its own kos_call
    // included, which takes a deadline. A caller parked in a call with none is woken with
    // -KOS_ECONNREFUSED only when the endpoint is dead for good: no receiver left and no holder
    // able to seat one.

#ifdef __cplusplus
}
#endif

#endif
