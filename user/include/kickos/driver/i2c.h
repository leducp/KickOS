// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The I2C driver class. It must keep compiling as C.
//
// The caller says who drives the controller. kos_i2c_bus_open opens the task's own bus: the chip's
// engine runs in the calling thread, on a register window the task holds. kos_i2c_bus_connect reaches a
// served bus: another task drives it, and each call is a message (<kickos/sys/bus.h>) to that task's
// endpoint. Neither tries the other. The calls after them are the same. Where the two differ, the call below
// says so: "an own bus", "a served bus".
//
// Code handed an open bus runs on either kind within the limits of a served one: at most
// KOS_I2C_SERVED_LEN_MAX bytes in a transfer, and a deadline at most KOS_I2C_SERVED_DEADLINE_MAX_MS out, so
// never KOS_NEVER. An own bus has neither limit.
//
// A task may hold several buses open at once, of both kinds, each through its own kos_i2c_bus: no state is
// kept outside that object and the devices opened on it.
//
// One engine per image. An archive of the chip carries the open and the engine, which a program links by
// naming the class (kickos_link_class_backends). The connect and the calls are in the user library, so a
// program that only connects names nothing, and runs on a chip with no I2C engine too.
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

        // The limits of a served bus, whose other clients wait meanwhile. The bytes of one transfer, its
        // reads included, which is what one message holds beside its header, its deadline and its segments:
        KOS_I2C_SERVED_LEN_MAX = KOS_EP_MSG_MAX - (int)sizeof(struct kos_bus_req)
                                 - (int)sizeof(struct kos_bus_deadline)
                                 - KOS_I2C_SEG_MAX * (int)sizeof(struct kos_bus_seg),
        // and how far out a deadline may lie, in milliseconds.
        KOS_I2C_SERVED_DEADLINE_MAX_MS = 1000,

        // The highest SCL rate an engine programs, in hertz: Fast-mode Plus (UM10204 Rev.7
        // sec.5.2). Hs-mode and Ultra Fast-mode (sec.5.3, sec.5.4) are not this class's transaction.
        KOS_I2C_HZ_MAX = 1000000
    };

    // What an engine tells the shared checks below about its controller. A controller with one
    // rate for the whole bus, or one that cannot clock an address alone, adds its bit with its
    // engine: the first takes the rate at kos_i2c_bus_open and answers -KOS_ENOTSUP to a device
    // asking for less, the second probes with a one-byte read.
    enum kos_i2c_engine
    {
        KOS_I2C_ENGINE_ADDR_10BIT = 1 << 0 // sends a 10-bit address
    };

    // The bus's identity is an argument of the open, never a field here.
    struct kos_i2c_bus_config
    {
        // What the lines of the bus raise. All zero, what most programs want: what they raise in the
        // composition, which the open finds. Else yours, for a line you attached with
        // kos_watch. A transfer waits for any bit of it and takes it.
        struct kos_event event;
    };

    // Private to the implementation: what the bus runs its calls on.
    struct kos_i2c_calls;

    // `calls` is null in a closed handle, a zeroed one included, and set in an open one. A handle is the
    // task's: any thread of it may use one, one thread at a time. Close an open handle before it is opened or
    // connected again: neither call closes it, and an own controller would run on with no handle.
    struct kos_i2c_bus
    {
        struct kos_i2c_calls const* calls;
        uintptr_t regs;    // where the task reaches the register window, for an own bus
        uint16_t window;   // that window's place in the task's window list, for an own bus
        kos_cap_t ep;      // the endpoint of the service, for a served bus
        struct kos_event event; // what a transfer waits for, all zero where the engine polls or the bus is served
        void const* board; // private to the engine: the board device row
    };

    struct kos_i2c_device_config
    {
        uint32_t hz;   // a ceiling, never 0
        uint16_t addr; // 7-bit address, or 10-bit with KOS_BUS_ADDR_10BIT in mode
        uint8_t mode;  // enum kos_bus_mode; only KOS_BUS_ADDR_10BIT is an I2C bit
        uint8_t rsv;   // reserved zero
    };

    struct kos_i2c_device
    {
        struct kos_i2c_bus* bus;           // the bus this handle was issued against
        uint32_t hz;                       // the SCL frequency the device is clocked under
        uint32_t prog[KOS_I2C_PROG_WORDS]; // private to the implementation: controller words
        uint16_t addr;
        uint8_t mode;
    };

    // Bind the object to the board's bus `name` ("/dev/i2c0"), which the calling task drives itself, and
    // bring it up to the point where a device can be opened against it. Returns 0 or a negative kos_errno.
    // Nothing may transfer before it returns 0. A failure leaves the handle closed.
    //
    // The board device of that name gives the raw device, and the caller's grant of that device the window
    // (kos_find_device). Nothing else is tried: a bus of that name another task serves is
    // kos_i2c_bus_connect's. Any thread of the task may open it.
    //
    // The engine does its whole bring-up here, pins included. The open first arms the lines of the bus the
    // composition gives the task, so no event of the controller comes before its line is armed. It takes no
    // bit: what another source of the notification raised is still there after it. A line the task claimed
    // itself (kos_irq_claim) is armed by its kos_irq_ack, before the open. `cfg` may be null, for what a
    // zeroed one says. An event of the caller's is checked by the first transfer that waits for it, not
    // here. The engine routes the row's pins itself: pins[0] is SCL,
    // pins[1] is SDA, and each `select` is the whole word kos_pinmux_set takes. A caller never
    // routes a bus pin.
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
    //   -KOS_EINVAL   a null argument but `cfg`, or a cfg->event with only one of its two fields set.
    //   -KOS_ENOENT   no I2C bus of the board carries that name on a block this engine drives.
    //   -KOS_EACCES   the task lacks the grant of the bus's device or one of its pins, or does not watch
    //                 the bus, for an engine that waits for its line.
    //   -KOS_EBADF    a device window shorter than the controller's registers.
    //   -KOS_EPERM    a thread whose core mask is not the lines' core.
    //   -KOS_EBUSY    a line is still held after the recovery.
    //   -KOS_EIO      the controller did not take its bring-up.
    //   -KOS_ENOTSUP  the platform gives the controller no clock this engine can run it at.
    //   Any other refusal of kos_periph_enable or kos_pinmux_set comes back as the kernel
    //   answered it.
    // Every failure leaves the block disabled and the pins at their `release` word.
    int32_t kos_i2c_bus_open(struct kos_i2c_bus* b, char const* name,
                             struct kos_i2c_bus_config const* cfg);

    // Bind the object to the bus another task serves under `path`, any path the composition gives the
    // caller a use of ("/svc/i2c"). Returns 0, or a negative kos_errno. A window the caller holds is never
    // tried. Any thread of the task may connect.
    //
    // What a served bus costs:
    //   - Every kos_i2c_device_open and kos_i2c_transfer is one IPC round trip, and the bytes are copied
    //     both ways.
    //   - A transfer keeps to the limits of a served bus (KOS_I2C_SERVED_LEN_MAX,
    //     KOS_I2C_SERVED_DEADLINE_MAX_MS).
    //   - Each request carries the address and the rate of its device, which the service turns into
    //     controller words again. It keeps nothing of a client, so a service that restarted needs no new
    //     kos_i2c_device_open.
    //   - Other tasks may use the same service, and the same device of it, each at its own rate. It runs one
    //     transfer at a time, by the priority of the callers. A transfer lasts to its deadline at most,
    //     KOS_I2C_SERVED_DEADLINE_MAX_MS, plus the engine's cleanup.
    //   - The controller, its interrupt and its bring-up are the service's: there is no config here.
    //   - A call may fail for the service: -KOS_ECONNREFUSED for a dead one, -KOS_EPIPE for one that died
    //     with the request in hand, -KOS_EACCES for an address or a right the composition did not give.
    //   - Every address in reach is one the composition names: a task that scans a bus owns it. A 10-bit
    //     address under 0x80 cannot be named there, so such a device is -KOS_EACCES.
    //
    // The connect sends nothing, so a dead service is reported by the first call that sends.
    //
    //   -KOS_EINVAL   a null argument.
    //   -KOS_ENOENT   a path no task of the composition serves.
    //   -KOS_EACCES   a path the caller has no use of, one it serves itself included.
    //
    // A refusal but one for a null argument leaves the handle closed.
    int32_t kos_i2c_bus_connect(struct kos_i2c_bus* b, char const* path);

    // The cfg checks every engine makes, malformed before unsupported. `engine` is the caller's
    // enum kos_i2c_engine bits. Returns 0, -KOS_EINVAL or -KOS_ENOTSUP. It runs before the engine
    // or the service sees the call.
    static inline int32_t kos_i2c_device_cfg_check(struct kos_i2c_device_config const* cfg,
                                                   uint32_t engine)
    {
        uint8_t const known = (uint8_t)KOS_BUS_ADDR_10BIT;
        uint16_t top = 0x7Fu;

        if (cfg == 0 or cfg->rsv != 0u or (cfg->mode & (uint8_t)~known) != 0u)
        {
            return -KOS_EINVAL;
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

    // Issue a device handle against an open bus. Returns 0 or a negative kos_errno. d->hz is then the SCL
    // frequency this device is clocked under, in hertz, never an echo of cfg->hz. `*d` is
    // written on every return and is all zero on a failure.
    //
    // `cfg->hz` is a ceiling: the engine takes the fastest setting that does not exceed it. A
    // value above what the controller reaches, KOS_I2C_HZ_MAX at most, is rounded down, never
    // refused.
    //
    // On an own bus it is pure: it validates, derives the controller words and stores them, reading
    // and writing no controller register, so it neither waits nor meets a held bus. The words reach
    // the controller at the start of each transfer. On a served bus it sends one request, which has
    // no deadline and waits its turn as a transfer does.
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
    // Errors: what kos_i2c_device_cfg_check refuses; -KOS_EINVAL for a null pointer; -KOS_EBADF for a
    // closed bus; -KOS_ENOTSUP for a rate under the slowest the controller reaches or a clock the chip
    // cannot report.
    //
    // A served bus adds the refusals of its service: -KOS_EACCES for an address the composition
    // did not give the caller, -KOS_EBUSY while the service cannot open a held bus, and what kos_call
    // answers, -KOS_ECONNREFUSED for a dead service among them. A reply the service malformed is -KOS_EIO.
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
    // address byte's acknowledgement is the whole result. A controller that cannot send an address
    // alone reads one byte instead and drops it (kos_i2c_probe). A zero-length read segment is
    // never legal.
    static inline int32_t kos_i2c_seg_check(struct kos_bus_seg const* seg, uint8_t nseg,
                                            uint32_t len)
    {
        uint32_t sum = 0u;
        uint8_t const known = (uint8_t)(KOS_BUS_SEG_RD | KOS_BUS_SEG_STOP);

        if (seg == 0 or nseg < 1u or nseg > (uint8_t)KOS_I2C_SEG_MAX)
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

    // The checks every kos_i2c_transfer makes of its arguments, ahead of the limits of a served bus and of
    // the deadline. Writes `*xferred` 0. Returns 0, or the negative kos_errno kos_i2c_transfer owes its
    // caller. It runs before the engine or the service sees the call.
    static inline int32_t kos_i2c_transfer_check(struct kos_i2c_device const* d,
                                                 struct kos_bus_seg const* seg, uint8_t nseg,
                                                 unsigned char const* buf, uint32_t len,
                                                 uint32_t* xferred)
    {
        int32_t rc = 0;

        if (xferred == 0)
        {
            return -KOS_EINVAL;
        }
        *xferred = 0u;
        if (d == 0)
        {
            return -KOS_EINVAL;
        }
        if (d->bus == 0 or d->bus->calls == 0)
        {
            return -KOS_EBADF;
        }
        rc = kos_i2c_seg_check(seg, nseg, len);
        if (rc != 0)
        {
            return rc;
        }
        if (len != 0u and buf == 0)
        {
            return -KOS_EINVAL;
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
    // A segment holds 65535 bytes at most, what kos_bus_seg.len counts, and so a list
    // KOS_I2C_SEG_MAX times that. The next segment starts with its address again, so a device
    // takes or sends no more than one segment under one address.
    //
    // `until` is a mandatory deadline on the whole list, enforced in software. One already
    // passed is -KOS_ETIMEDOUT with the bus untouched. It bounds only legitimate activity: a
    // byte in flight, a device stretching the clock. On expiry the transaction is abandoned and
    // -KOS_ETIMEDOUT is returned. Unlike a timed syscall this leaves state behind: the peer saw
    // part of a transaction.
    //
    // On an own bus any `len` and any `until` goes, KOS_NEVER included. No engine can tell a device
    // that stretches the clock from one that holds it for good, so nothing but `until` ends that wait:
    // under KOS_NEVER it lasts until the thread is cancelled.
    //
    // On a served bus `len` is KOS_I2C_SERVED_LEN_MAX at most, and `until`
    // KOS_I2C_SERVED_DEADLINE_MAX_MS out at most.
    //
    // The call returns no later than `until` plus the engine's cleanup, a fixed sequence whose
    // worst case the engine states, in time, at its definition. The cleanup lets out the bytes
    // the controller already holds, so a device can receive more than `xferred` counts.
    //
    // On a served bus the deadline travels with the request, and bounds its wait for its turn too. The
    // service gives up on the device when the caller does, and answers a request whose deadline passed in
    // the queue with the bus untouched. The caller's -KOS_ETIMEDOUT then counts 0.
    //
    // A line held at the start is not waited on: another master, a stuck device or a bus an
    // earlier expiry left held answers -KOS_EBUSY at once, with nothing sent. An engine whose
    // controller cannot see it answers -KOS_ETIMEDOUT at `until`.
    //
    // Every timed wait tests its condition once more after the clock sample that found its limit
    // passed: the thread can be preempted between the two, and hardware that finished meanwhile
    // is not a failure.
    //
    // Size `until` for the bytes and for the device: at nine clocks a byte, 65535 of them take 5.9 s
    // at 100 kHz, and clock stretching is normal on real sensors and can last for a conversion.
    //
    // A transfer never runs the line recovery. On an error it issues a STOP where it owns the
    // bus and resets its own controller at most; it clocks no SCL pulse. The original error is
    // returned whatever that achieved. A bus it left held is met by the next transfer as
    // -KOS_EBUSY, and freed by kos_i2c_bus_close then kos_i2c_bus_open. The service of a served bus
    // does those two itself after such an answer, so its client only tries again.
    //
    // Errors:
    //   -KOS_EBUSY      the bus is busy: a line is held at the start. Nothing was sent.
    //   -KOS_EAGAIN     arbitration was lost. Earlier payload bytes may have reached the
    //                   device, so retry the whole list only if it is repeatable.
    //   -KOS_ETIMEDOUT  `until` passed. Never a controller's own timeout flag.
    //   -KOS_ENXIO      an address was not acknowledged.
    //   -KOS_EIO        a data byte was not acknowledged, or the controller faulted in its own
    //                   sequence: a command or FIFO error, a bus error, an abort that is neither
    //                   a NACK nor lost arbitration.
    //   -KOS_ENOTSUP    a list this controller cannot express, or a clock it cannot follow,
    //                   with the bus untouched.
    //   -KOS_EINVAL     what kos_i2c_transfer_check refuses, or on a served bus a deadline too far
    //                   out, KOS_NEVER included.
    //   -KOS_EMSGSIZE   on a served bus, a `len` over KOS_I2C_SERVED_LEN_MAX.
    //   -KOS_EBADF      a closed handle: zeroed, or on a bus that is closed.
    //   -KOS_ECANCELED  the thread was cancelled in a wait, and its next system call ends it. The
    //                   controller is off the bus, or the next transfer takes it off, but not always
    //                   with a STOP: a device stopped in the middle of a byte may hold a line, which
    //                   that transfer answers -KOS_EBUSY. A cancel that comes between two waits may
    //                   end the thread inside this call, which then cleans nothing up; the next
    //                   transfer does. A thread that ends while it resets the controller's block may
    //                   leave it stopped: each transfer is then -KOS_EBUSY until kos_i2c_bus_close
    //                   and kos_i2c_bus_open.
    //   -KOS_EPERM      a wait was refused: the thread's core mask is not the lines' core, or the
    //                   notification is gone or may not be waited on any more. The transaction
    //                   was abandoned as on expiry.
    //   -KOS_EPIPE      a service that died with the request in hand, which says nothing of what
    //                   reached the device. A served bus also adds what kos_i2c_device_open says
    //                   of it, and -KOS_EACCES for a segment that writes with no `write` right or
    //                   reads with no `read` right.
    //   Any other refusal is the kernel's answer to the reset of a controller an ended thread left on.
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
    // There is no short transfer: a return below `len` is an error, never a partial success.
    int32_t kos_i2c_transfer(struct kos_i2c_device* d, struct kos_bus_seg const* seg, uint8_t nseg,
                             unsigned char* buf, uint32_t len, kos_monotonic_t until,
                             uint32_t* xferred);

    // Whether a device answers at `d`'s address: 1 for present, 0 for kos_i2c_transfer's -KOS_ENXIO,
    // or any other negative kos_errno of kos_i2c_transfer.
    //
    // It writes the address alone, and nothing else, WHERE THE CONTROLLER CAN. The DesignWare one
    // (the Milk-V Duo's) cannot: there the probe READS ONE BYTE and drops it. A read can change a
    // device: it may take a byte out of a queue, move an address pointer or clear a status. So probe
    // there only addresses where a lost byte does no harm.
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
    // Idempotent: a closed handle returns 0. It waits on nothing open-ended, and a
    // controller that would not stop is disabled all the same: the handle is closed on every
    // return.
    //
    // It releases nothing else. The window grant and the lines belong to the consumer and are still held
    // afterwards. Device handles issued against this bus are dead once it returns. On a served bus it
    // closes the handle alone: the controller runs on for the other clients of its service.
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

#ifdef __cplusplus
}
#endif

#endif
