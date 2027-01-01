// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The SPI driver class. It must keep compiling as C.
//
// THE CALLER SAYS WHO DRIVES THE CONTROLLER. kos_spi_bus_open opens the task's OWN bus: the chip's engine
// runs in the calling thread, on a register window the task holds. kos_spi_bus_connect reaches a SERVED
// bus: another task drives it, and each call is a message (<kickos/sys/bus.h>) to that task's endpoint.
// Neither tries the other. The calls after them are the same. Where the two differ, the call below says so:
// "an own bus", "a served bus".
//
// CODE HANDED AN OPEN BUS RUNS ON EITHER KIND WITHIN THE LIMITS OF A SERVED ONE: at most
// KOS_SPI_SERVED_LEN_MAX bytes in a transfer, and a deadline at most KOS_SPI_SERVED_DEADLINE_MAX_MS out, so
// KOS_NEVER for a transfer inside a transaction alone. An own bus has neither limit.
//
// A task may hold several buses open at once, of both kinds, each through its own kos_spi_bus: no state
// is kept outside that object and the devices opened on it.
//
// ONE ENGINE PER IMAGE. An archive of the chip carries the opens and the engine, which a program
// links by naming the class (kickos_link_class_backends). The connect and the calls are in the user
// library, so a program that only connects names nothing, and runs on a chip with no SPI engine too.

#ifndef KICKOS_DRIVER_SPI_H
#define KICKOS_DRIVER_SPI_H

#include <kickos/sys/abi.h> // kos_cap_t, KOS_EP_MSG_MAX
#include <kickos/sys/bus.h> // kos_bus_mode, and the messages for the size of one

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

    enum
    {
        // Controller words one device's configuration folds down to, kept in the handle.
        KOS_SPI_PROG_WORDS = 2,

        // THE LIMITS OF A SERVED BUS, whose other clients wait meanwhile. The bytes of one transfer, which is
        // what one message holds:
        KOS_SPI_SERVED_LEN_MAX = KOS_EP_MSG_MAX - (int)sizeof(struct kos_bus_req)
                                 - (int)sizeof(struct kos_bus_deadline),
        // and how far out a deadline may lie, in milliseconds.
        KOS_SPI_SERVED_DEADLINE_MAX_MS = 1000,

        // kos_spi_device_config.cs of a device nothing selects: one that is selected for good.
        KOS_SPI_CS_NONE = 15
    };

    // The bus's identity is an argument of the open, never a field here.
    struct kos_spi_bus_config
    {
        // What the lines of the bus raise. ALL ZERO, WHAT MOST PROGRAMS WANT: what they raise in the
        // composition, which the open finds. Else yours, for a line you attached with
        // kos_watch. A transfer waits for any bit of it and takes it.
        struct kos_event event;
    };

    // IMPLEMENTATION-PRIVATE: what the bus runs its calls on.
    struct kos_spi_calls;
    struct kos_spi_device;

    // `calls` is null in a CLOSED HANDLE, a zero-initialised one included, and set in an open one. A
    // HANDLE IS THE TASK'S: any thread of it may use one, ONE THREAD AT A TIME. CLOSE AN OPEN HANDLE BEFORE IT IS
    // OPENED OR CONNECTED AGAIN: neither call closes it, and an own controller would run on with no handle.
    struct kos_spi_bus
    {
        struct kos_spi_calls const* calls;
        uintptr_t regs;  // where the task reaches the register window, for an own bus
        uint16_t window; // that window's place in the task's window list, for an own bus
        kos_cap_t ep;    // the endpoint of the service, for a served bus
        kos_cap_t hold;  // the one it takes a transaction's transfers on, KOS_CAP_NONE for none
        void const* board; // IMPLEMENTATION-PRIVATE: the board device row of an own bus, or null
        struct kos_event event; // what a transfer waits for, all zero where the engine polls or the bus is served
        // IMPLEMENTATION-PRIVATE: the open transaction. Its device, null for none, its deadline, and the
        // error that ended it before its kos_spi_end, 0 while it runs and 1 inside one of its transfers.
        struct kos_spi_device* held;
        kos_monotonic_t held_until;
        int32_t held_rc;
    };

    struct kos_spi_device_config
    {
        uint32_t hz;       // 0 only where the engine fixes one rate for the whole bus
        uint8_t cs;        // the chip select: its place in the board row's `chip_selects`, which
                           // kos_spi_cs_find gives for its name, or KOS_SPI_CS_NONE
        uint8_t mode;      // enum kos_bus_mode
        uint8_t word_bits; // 0 = the 8-bit default
        uint8_t rsv;       // reserved zero
    };

    struct kos_spi_device
    {
        struct kos_spi_bus* bus;           // the bus this handle was issued against
        uint32_t hz;                       // THE BIT CLOCK THE DEVICE IS REALLY CLOCKED AT
        uint32_t prog[KOS_SPI_PROG_WORDS]; // IMPLEMENTATION-PRIVATE controller words
        uint8_t cs;
        uint8_t mode;
        uint8_t word_bits;
        uint8_t rsv;
    };

    // Bind the object to the board's bus `name` ("/dev/spi0"), which THE CALLING TASK DRIVES ITSELF, and
    // bring it up to the point where a device can be opened against it. Returns 0, or a negative
    // kos_errno. Nothing may transfer before it returns 0.
    //
    // The board device of that name gives the raw device, and the caller's grant of that device the window
    // (kos_find_device). NOTHING ELSE IS TRIED: a bus of that name another task serves is kos_spi_bus_connect's.
    // Any thread of the task may open it.
    //
    // The engine does its whole bring-up here. The open first arms the lines of the bus the composition gives
    // the task, so no event of the controller comes before its line is armed. It takes no bit: what another
    // source of the notification raised is still there after it. A line the task claimed itself
    // (kos_irq_claim) is armed by its kos_irq_ack, before the open.
    //
    // `cfg` may be null, for what a zeroed one says. An event of the caller's is checked by the first
    // transfer that waits for it, not here.
    //
    //   -KOS_EINVAL   a null argument but `cfg`, or a cfg->event with only one of its two fields set.
    //   -KOS_ENOENT   a name no SPI row of the board carries.
    //   -KOS_EACCES   a row whose raw device the caller does not hold, or one of its pins, or the port of
    //                 a GPIO chip select that the engine drives itself, or a bus the task does not watch, for
    //                 an engine that waits for its line.
    //   -KOS_EPERM    a thread whose core mask is not the lines' core, or a bring-up store the platform
    //                 refused or discarded.
    //   -KOS_EBUSY    a block the kernel holds.
    //   -KOS_EIO      a block that never left reset, or never finished the frames a dead driver left.
    //   -KOS_ENOTSUP  a block the chip cannot gate.
    //
    // A refusal but one for a null argument leaves the handle closed.
    int32_t kos_spi_bus_open(struct kos_spi_bus* b, char const* name,
                             struct kos_spi_bus_config const* cfg);

    // kos_spi_bus_open for a window named by its place. `window` is the place of the controller's
    // device window in the task's window list, as kos_window_get takes it: -KOS_EBADF for a place that
    // holds none, or one shorter than the engine's register block. `device` is that window's /raw path, which
    // finds the board device for an engine that reads one, which muxes the pins it wires and answers
    // -KOS_ENOENT for a path no board device is over; null for a device no board entry wires. A refusal but one
    // for a null `b` leaves the handle closed.
    int32_t kos_spi_bus_open_window(struct kos_spi_bus* b, uint32_t window, char const* device,
                                    struct kos_spi_bus_config const* cfg);

    // Bind the object to the bus ANOTHER TASK SERVES under `path`, any path the composition gives the
    // caller a use of ("/dev/spi1", "/svc/sensors"). Returns 0, or a negative kos_errno. A window the
    // caller holds is never tried. Any thread of the task may connect.
    //
    // WHAT A SERVED BUS COSTS:
    //   - Every kos_spi_cs_find, kos_spi_device_open, kos_spi_transfer, kos_spi_begin and kos_spi_end is one
    //     IPC round trip, and the bytes are copied both ways.
    //   - A transfer and a transaction keep to the limits of a served bus (KOS_SPI_SERVED_LEN_MAX,
    //     KOS_SPI_SERVED_DEADLINE_MAX_MS).
    //   - Each request carries the setting of its device, which the service turns into controller words
    //     again. Outside a transaction it does so for every transfer. It keeps nothing of a client, so
    //     one that restarted needs no new kos_spi_device_open.
    //   - Other tasks may use the same service, and the same device of it, each with its own speed and mode.
    //     It takes one call at a time, by the priority of the callers. A call waits for the one it is
    //     running, or for the whole transaction another client holds: KOS_SPI_SERVED_DEADLINE_MAX_MS at most.
    //     Then it waits for those of higher priority, and those of its own that came before it.
    //   - The clients that wait do not raise the priority of the one that holds the bus.
    //   - The controller, its interrupt and its bring-up are the service's: there is no config here.
    //   - A call may fail for the service: -KOS_ECONNREFUSED for a dead one, -KOS_EPIPE for one that died
    //     with the request in hand, -KOS_EACCES for a chip select or a right the composition did not give.
    //
    // The connect sends nothing, so a dead service is reported by the first call that sends.
    //
    //   -KOS_EINVAL   a null argument.
    //   -KOS_ENOENT   a path no task of the composition serves.
    //   -KOS_EACCES   a path the caller has no use of, one it serves itself included.
    //
    // A refusal but one for a null argument leaves the handle closed.
    int32_t kos_spi_bus_connect(struct kos_spi_bus* b, char const* path);

    // The number of the chip select the board file calls `name` ("selo0", "PTC4"), for
    // kos_spi_device_config.cs. Returns 0 with it in *cs, or a negative kos_errno with *cs KOS_SPI_CS_NONE.
    //
    //   -KOS_EINVAL   a null argument.
    //   -KOS_ENOENT   a name the board file does not give to a chip select of this bus.
    //   -KOS_EACCES   on a served bus, a chip select the composition did not give the caller.
    //   -KOS_EBADF    a closed bus.
    //   -KOS_EBUSY    a bus in a transaction.
    //
    // A SERVED BUS asks its service, as kos_spi_device_open does, with the same refusals.
    int32_t kos_spi_cs_find(struct kos_spi_bus const* b, char const* name, uint8_t* cs);

    // Issue a device handle against an open bus. Returns 0, or a negative kos_errno. d->hz is then THE BIT
    // CLOCK THE DEVICE WILL ACTUALLY BE CLOCKED AT, rounded DOWN, never an echo of cfg->hz: an engine that
    // can neither program the rate nor read the divider back REFUSES.
    // cfg->hz == 0 is admitted only by an engine that fixes one rate for the whole bus at
    // kos_spi_bus_open, and reports that rate; an engine that keeps a rate per device refuses it
    // -KOS_EINVAL, the rate its controller holds being another device's.
    //
    // A well-formed request this controller cannot express is -KOS_ENOTSUP rather than
    // something quietly ignored, a chip select the board does not wire to this bus included. A null argument
    // is -KOS_EINVAL, a closed bus -KOS_EBADF, and one in a transaction -KOS_EBUSY.
    //
    // It touches no register, and nothing is reserved: several handles, in several tasks, may name one chip
    // select. A SERVED BUS sends one request, which has no deadline and waits its turn as a transfer does.
    // It adds the refusals of its service, -KOS_EACCES for a chip select or a right the composition did not
    // give the caller, and those of kos_call, -KOS_ECONNREFUSED for a dead service among them. A reply the
    // service malformed is -KOS_EIO, one carrying no rate included.
    //
    // A refusal leaves the device handle as it was: a device already open keeps its setting. Zero a handle
    // before its first open, as a transfer on a zeroed one answers -KOS_EBADF.
    //
    // THE HANDLE IS NOT REVALIDATED ON EVERY TRANSFER: it holds a pointer to its bus and the
    // folded controller words, so it must not outlive the bus and must not be copied to
    // another bus by hand.
    int32_t kos_spi_device_open(struct kos_spi_device* d, struct kos_spi_bus* b,
                                struct kos_spi_device_config const* cfg);

    // Clock `len` bytes full duplex to `d`, with its own setting: those of `tx` go out, one byte per frame, and
    // those that come in go to `rx`. Returns 0 once all of them went through, or a negative kos_errno: THERE IS
    // NO SHORT TRANSFER.
    //
    // A null `tx` sends zeros, and a null `rx` drops what comes in. Not both. THE TWO MAY BE THE SAME BUFFER,
    // and else must not overlap.
    //
    // Outside a transaction the call is one chip-select period: it asserts the chip select, clocks and
    // releases it. Inside one (kos_spi_begin) it only clocks.
    //
    // `until` bounds the whole call: the wait for the bus, then the bytes. One already passed clocks nothing.
    // Inside a transaction the deadline of the transaction bounds the call too, whichever comes first, so `until`
    // may be KOS_NEVER there on both kinds of bus.
    //
    // AT THE DEADLINE THE CONTROLLER STOPS, in the middle of a word or at its end, and the chip select is released:
    // the device takes nothing of what is left. A controller that cannot drop the words it holds clocks them out
    // ahead of the next transfer, with no chip select asserted. SO A DEVICE WITH NONE (KOS_SPI_CS_NONE) may be left
    // in the middle of a word after -KOS_ETIMEDOUT or -KOS_EIO, and take such words later: its user must bring it
    // back in step.
    //
    // ON AN OWN BUS any `len` and any `until` goes, KOS_NEVER included. A controller that stops moving
    // bytes ends the call, whatever `until` is, after a bound its engine states at its definition.
    //
    // ON A SERVED BUS `len` is KOS_SPI_SERVED_LEN_MAX at most, and `until` KOS_SPI_SERVED_DEADLINE_MAX_MS out at
    // most. More bytes under one chip-select period are several transfers in a transaction. The deadline goes
    // with the request, so the service gives up on the bytes when the caller does. Inside a transaction the
    // service alone applies `until`, and the call may answer later, at the deadline of the transaction at most.
    //
    // A THREAD CANCELLED OR KILLED ON AN OWN BUS may leave the chip select asserted and the controller running: one
    // cancelled between two waits ends inside this call. THE NEXT TRANSFER OR BEGIN PUTS THAT RIGHT, whatever its
    // device: it releases every chip select of the bus, and no byte of the old transfer reaches the new one.
    // kos_spi_bus_close releases them too. Until one of these the device stays selected. INSIDE A TRANSACTION none of
    // them does: only kos_spi_end on the same device handle releases it (kos_spi_begin). A device with no chip select
    // may be left in the middle of a word, and on a PL022 it receives the old words still queued ahead of the next
    // transfer. On a served bus the service goes on with the transfer and
    // releases the chip select itself.
    //
    // Errors:
    //   -KOS_EINVAL       a null `d`, two null buffers, a `len` of 0, or on a served bus a deadline too far
    //                     out, KOS_NEVER included.
    //   -KOS_EMSGSIZE     on a served bus, a `len` over KOS_SPI_SERVED_LEN_MAX.
    //   -KOS_EBADF        a closed handle: zeroed, or on a bus that is closed.
    //   -KOS_ETIMEDOUT    the deadline passed. The device may have seen some of the bytes, and on a served bus
    //                     all of them. The controller is stopped and the chip select released.
    //   -KOS_EIO          the controller no longer moves bytes. It is stopped and the chip select released.
    //   -KOS_ECANCELED    the thread was cancelled in a wait, and its next system call ends it. The chip select is
    //                     released, on the XMC USIC at the end of the word in hand. Or another thread ended inside a
    //                     transfer of this transaction, and nothing was clocked now.
    //   -KOS_EBUSY        this handle's bus is in a transaction with another device.
    //   -KOS_EPIPE        a service that died with the request in hand, which says nothing of what reached
    //                     the device. A served bus also adds what kos_spi_device_open says of it.
    //
    // After a failure what `rx` holds is unspecified.
    int32_t kos_spi_transfer(struct kos_spi_device* d, void const* tx, void* rx, uint32_t len,
                             kos_monotonic_t until);

    // Open a transaction: hold the bus and the chip select of `d` across several transfers, to the
    // kos_spi_end or to `until`. Returns 0, or a negative kos_errno with nothing held.
    //
    //     kos_spi_begin(&flash, until);
    //     kos_spi_transfer(&flash, ...);
    //     kos_spi_transfer(&flash, ...);
    //     kos_spi_end(&flash);
    //
    // `until` is the deadline of the WHOLE transaction, the wait for the bus included. An own bus takes any,
    // KOS_NEVER included. On a served bus one more than KOS_SPI_SERVED_DEADLINE_MAX_MS out, KOS_NEVER included, is
    // -KOS_EINVAL: the caller's own code runs between the transfers, and nothing else bounds it. One already
    // passed is -KOS_ETIMEDOUT. When it passes, the service of a served bus releases the chip select and gives
    // the bus to the next client, whatever the holder is doing, dead or not. ON AN OWN BUS NOTHING RUNS BETWEEN
    // TWO CALLS: a chip select held past the deadline is released by the next transfer or the kos_spi_end.
    //
    // A TRANSFER RUNNING WHEN IT PASSES STOPS THERE, with -KOS_ETIMEDOUT, though the device may have seen some of
    // the bytes. A transfer that has not started by the deadline is never clocked.
    //
    // THE OTHER CLIENTS WAIT, whatever their priority. The worst wait a transaction or a transfer costs them
    // is its deadline, KOS_SPI_SERVED_DEADLINE_MAX_MS at most, and what the engine takes to stop.
    //
    // A TRANSACTION ENDS AT ITS FIRST FAILURE: a transfer that failed on the bus, a transfer that ran into its own
    // deadline, or the deadline of the transaction. The chip select is released and the bus is free: at once
    // after a failed transfer, and at the deadline as above. Each later transfer, and the kos_spi_end, then
    // answers that same code and clocks nothing, so a device never takes the rest of a command as a new one. A
    // transfer that the call itself refuses for its arguments clocks nothing and ends nothing.
    //
    // A SERVICE THAT DIED LOST THE TRANSACTION, though it restarted: the next transfer or the kos_spi_end answers
    // -KOS_EPIPE when it died with the request in hand or another client holds the bus by then, and else
    // -KOS_ETIMEDOUT at the deadline of the transaction.
    //
    // A THREAD THAT ENDS INSIDE ITS TRANSACTION LEAVES IT OPEN on the bus handle, and no other can begin. Any thread
    // of the task then ends it with kos_spi_end(d), so `d` must not be on the stack of the thread that ended. Where
    // that thread was inside a transfer, each later transfer and the kos_spi_end answer -KOS_ECANCELED. One cancelled
    // inside kos_spi_begin may end there with nothing open on the handle, or return from it with the transaction open,
    // and so leave it. One cancelled inside kos_spi_end leaves nothing open.
    //
    // Only kos_spi_transfer to `d` and kos_spi_end go through meanwhile. Another device of this handle's bus,
    // kos_spi_cs_find, kos_spi_device_open and kos_spi_bus_close are -KOS_EBUSY to the kos_spi_end. A second
    // handle connected to the same path is another client: a call on it waits for this transaction, to its
    // deadline if the same thread made both.
    //
    // The chip select falls at the first clock at the latest: an engine that drives it as a GPIO asserts it
    // here, and the XMC USIC with the first word. With KOS_SPI_CS_NONE the transaction holds the bus alone.
    //
    //   -KOS_EBADF    a closed handle.
    //   -KOS_EDEADLK  this handle's bus is in a transaction already.
    //   -KOS_ENOTSUP  a served bus whose server is a program that takes no transaction.
    //   Else what kos_spi_transfer answers.
    int32_t kos_spi_begin(struct kos_spi_device* d, kos_monotonic_t until);

    // End the transaction of `d` and release its chip select. Returns 0 when the chip select was held to
    // here, or what ended the transaction before: -KOS_ETIMEDOUT for its deadline, -KOS_EPIPE for a service
    // that died and lost it, -KOS_ECANCELED for a thread that ended inside one of its transfers. The transaction
    // is over on every return. -KOS_EPERM with none open on `d`, -KOS_EBADF for a closed handle.
    int32_t kos_spi_end(struct kos_spi_device* d);

    // Quiesce the bus: the controller stopped, every interrupt source the engine armed
    // disarmed, the chip select left at its idle level. Returns 0, or a negative kos_errno.
    // Idempotent: a closed handle returns 0. A null `b` is -KOS_EINVAL, and a bus in a transaction -KOS_EBUSY.
    // A CLOSE THAT FAILS LEAVES THE HANDLE OPEN, so the caller can retry it. On a served bus it closes the
    // handle alone and has no other refusal: the controller runs on for the other clients of its service.
    //
    // RELEASES NOTHING. The window grant, the line cap and the endpoint cap belong to the
    // consumer that acquired them and are still held after this returns. A block the open
    // enabled through kos_periph_enable is disabled again where the chip can, which on one whose
    // bus gates it per privilege makes its registers fault until the next open. Device handles
    // issued against this bus are dead once it returns and must not be transferred through.
    int32_t kos_spi_bus_close(struct kos_spi_bus* b);

#ifdef __cplusplus
}

namespace kos
{
    // A transaction as long as its scope. Where status() is not 0 the bus was not taken, and a transfer is one
    // on its own: test it first. The destructor discards what kos_spi_end answers.
    class SpiTransaction
    {
    public:
        SpiTransaction(struct kos_spi_device& device, kos_monotonic_t until)
            : device_(&device)
            , status_(kos_spi_begin(&device, until))
        {
        }

        ~SpiTransaction()
        {
            if (status_ == 0)
            {
                (void)kos_spi_end(device_);
            }
        }

        SpiTransaction(SpiTransaction const&) = delete;
        SpiTransaction& operator=(SpiTransaction const&) = delete;

        // What kos_spi_begin answered.
        int32_t status() const
        {
            return status_;
        }

    private:
        struct kos_spi_device* device_;
        int32_t status_;
    };
}
#endif

#endif
