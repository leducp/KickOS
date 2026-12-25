// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The RAW UART driver class: the in-process contract every UART backend implements. Form is
// the "object in C": a POD struct plus free functions taking it by pointer, no ctor, no
// dtor, no vtable. It links under the KERNEL BAR: no exceptions, no STL, explicit init,
// never implicit lifetime. It compiles as C, because the same code must link from the
// kernel and from unprivileged userspace unchanged.
//
// FIVE CALLS: open, read, write, flush, close. Interrupt arming, status-flag clearing,
// FIFO recovery and error-latch handling are MECHANISM and stay inside these five.
//
// A task may hold several channels open at once, each through its own kos_uart: a backend keeps
// no state outside that object.
//
// EXACTLY ONE DEFINITION PER IMAGE, and the build selects it: a per-chip local backend, or a
// proxy marshalling onto a service endpoint. An image carrying a SECOND definition does not
// report a duplicate symbol; it keeps the real backend's archive member out of the link and
// drives the other definition instead.
//
// THE CLASS MOVES BYTES AND NOTHING ELSE. CRLF expansion, retry-on-full and the console's
// line discipline belong to each consumer: <kickos/sys/uart_service.h> for the service
// route, kernel/init/console.cc for the panic route.
//
// READ AND WRITE NEVER BLOCK, SPIN OR OWN A BUFFER. Each carries an explicit length and
// returns what actually moved, so a short transfer is the ordinary case and the retry policy
// is the caller's. <kickos/sys/uart.h> is the 1:1 serialization of these calls and caps an
// inline payload at KOS_EP_MSG_MAX, so a call promising an unbounded transfer here could not
// be serialized 1:1 later. flush is the ONE call that waits.

#ifndef KICKOS_DRIVER_UART_H
#define KICKOS_DRIVER_UART_H

#include <kickos/sys/errno.h> // KOS_EINVAL, KOS_ENOTSUP, for the shared cfg checks below
#include <kickos/sys/uart.h>  // kos_uart_stats, kos_uart_parity: the wire contract's own

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

    // The instance. A CLOSED HANDLE has `regs` 0. A HANDLE IS USED BY THE THREAD THAT OPENED
    // IT (kos_window_index).
    struct kos_uart
    {
        uintptr_t regs;               // where the opening thread reaches the register window
        uint16_t window;              // that window's place in the opening thread's spawn list
        struct kos_uart_stats* stats; // never null after open; see kos_uart_config
    };

    // What a channel is opened WITH. UART vocabulary only: a device class must not be able
    // to read a service's priority, kind or thread name. The channel's identity is an argument
    // of the open, never a field here.
    struct kos_uart_config
    {
        struct kos_uart_stats* stats; // NOT optional; see kos_uart_open
        uint32_t baud;                // 0 = adopt the rate the channel is already running at
        uint8_t data_bits;
        uint8_t parity; // enum kos_uart_parity
        uint8_t stop_bits;
        uint8_t rsv; // reserved zero
        // Which of its device's lines the backend routes its events onto, for a backend that can.
        uint16_t line_index;
    };

    // The cfg clauses every backend refuses IDENTICALLY, stated once in the contract's own
    // header so a backend cannot grow its own dialect of them. Returns 0, or -KOS_EINVAL.
    //
    // EVERY kos_uart_open_window MUST CALL THIS FIRST, before it touches a register or binds
    // the object. stats is dereferenced on every read, so a backend that took it as absent
    // would fault on its first byte. Checking it here once is what lets the transfer paths
    // stay branch-free.
    static inline int32_t kos_uart_cfg_check(struct kos_uart_config const* cfg)
    {
        if (cfg->stats == 0)
        {
            return -KOS_EINVAL;
        }
        if (cfg->rsv != 0u or cfg->parity > KOS_UART_PARITY_SPACE)
        {
            return -KOS_EINVAL;
        }
        return 0;
    }

    // Bind the object to the channel `name` names, program baud and frame, and put the line
    // live. THE CHANNEL IS OPENED BY ITS CLASS NAME, "/dev/uart0", NEVER BY ADDRESS: the board
    // device of that name gives the raw device, and the caller's grant of that device gives
    // the window (kos_grant_mmio), which answers for the task's entry thread only.
    //
    // Returns THE BAUD THE CHANNEL IS ACTUALLY RUNNING AT as a STRICTLY POSITIVE value, or a
    // negative kos_errno. 0 IS NEITHER: a divisor whose achieved rate truncates to zero is
    // refused rather than reported, or a consumer testing the return for failure reads a dead
    // line as a live one.
    //
    // THE RETURN IS NEVER AN ECHO OF cfg->baud. A backend that can neither program the
    // rate nor read it back REFUSES: a consumer that cannot tell "programmed" from
    // "ignored" has no way to learn its bytes are leaving at the wrong rate.
    //
    // cfg->baud IS ANY RATE THE CHANNEL'S DIVIDER CAN REACH: the open programs the nearest
    // setting the divider has and returns the rate that gives, rounded down. THE RETURN IS WHAT
    // TELLS THE CALLER HOW CLOSE IT GOT, and whether that is close enough is the caller's to
    // judge. -KOS_ENOTSUP only where the hardware cannot: a request that rounds to no setting
    // of the divider, or past a maximum the part's manual states. A channel whose divider the
    // backend cannot write has the one setting it runs at.
    //
    // cfg->baud == 0 asks for no rate change: the channel keeps whatever divisor it already
    // has and open reports that rate. It is not a licence to return an unknown rate; a
    // backend that cannot read its divisor back still refuses.
    //
    // A BACKEND THAT DOES REPROGRAM WAITS FOR ITS TRANSMIT PATH TO GO IDLE FIRST, and refuses
    // -KOS_EBUSY when its own bound expires with the path still busy. Writing the divisor or
    // the frame into a live shifter corrupts that byte on the wire, and on several parts the
    // write is discarded instead, leaving a channel whose real rate nothing knows. The wait
    // precedes every channel-register write, so this refusal leaves the channel exactly as
    // open found it and a caller may retry.
    //
    // Errors, one meaning each; every backend runs kos_uart_cfg_check first:
    //   -KOS_EINVAL   a malformed cfg: what kos_uart_cfg_check rejects, or a line_index the
    //                 backend's device has no line for.
    //   -KOS_ENOENT   a name no UART row of the board carries.
    //   -KOS_EACCES   a row whose raw device the caller holds no grant of, or a pin of it the
    //                 caller's task does not hold.
    //   -KOS_EBADF    a place that holds no device window.
    //   -KOS_EPERM    a register store the platform refused.
    //   -KOS_EBUSY    a block the kernel holds, or a transmit path still busy at the bound.
    //   -KOS_EIO      a block that does not answer: one that never left reset, or whose register
    //                 update never completes.
    //   -KOS_ENOTSUP  a frame, rate, clock or gate this platform cannot do: a parity its
    //                 controller cannot express, stick parity (MARK, SPACE) included.
    // The K64's and the RP's PL011 backends turn their block on themselves and answer what
    // kos_periph_enable does: -KOS_EBADF, -KOS_EBUSY, -KOS_EIO or -KOS_ENOTSUP, as above. ON THE
    // STM32F411, THE RX72M, THE XMC4800, THE ESP32 AND THE ESP32-C6 A CALLER THAT OPENS A UART
    // OTHER THAN THE CONSOLE'S CALLS kos_periph_enable ON ITS WINDOW FIRST: a block
    // with no clock is refused with -KOS_ENOTSUP or -KOS_EBUSY, or opens and moves no byte.
    //
    // THE OPEN ROUTES THE PINS OF ITS BOARD DEVICE, each with the pad the board file states. A
    // channel no board device wires, or one of a board device over a device with no pins, keeps
    // the pins it has. The caller's task holds them, or -KOS_EACCES comes back before any
    // register of the channel is written. No refusal and no close takes a pin back: a line
    // left undriven reads as a break at the far end. RTS and CTS are routed where the board
    // wires them and the controller's own flow control stays off.
    //
    // A BOARD DEVICE MAY WIRE TX ALONE OR RX ALONE, and the open runs both directions all the same.
    // No call has an error for the side with no pin. With no TX pin, kos_uart_write takes its
    // bytes and counts them as sent, and they reach no wire. With no RX pin, kos_uart_read answers
    // for the level the chip gives an unconnected input: high is an idle line and returns 0; low
    // is a break, counted in stats.rx_framing where the engine measures it.
    //
    // cfg->stats is validated ONCE here and never again: a consumer that wants no counters
    // supplies a private struct rather than a null pointer. The service route points it at
    // the shared ring block, where the counters outlive the driver thread. AN ACCEPTED OPEN
    // ADDS TO stats->measured THE RECEIVE COUNTERS ITS CONTROLLER CAN MEASURE
    // (kos_uart_stats_measure); a refused one adds none.
    //
    // Nothing may transfer before open returns non-negative. Several parts also make the
    // divisor unwritable while the transmitter is enabled.
    //
    // A refusal leaves u->regs 0, whatever a close made on the way answered.
    int32_t kos_uart_open(struct kos_uart* u, char const* name,
                          struct kos_uart_config const* cfg);

    // kos_uart_open for a thread handed its window by its spawn, as every packaged driver's
    // is. `window` is the place of the channel's device window in the calling thread's spawn
    // list, as kos_window_get takes it. `device` is that window's /raw path, which finds the
    // first board device over it, or the board device's own /dev name, -KOS_ENOENT where an
    // engine that routes pins finds no such name; null for a device no board entry wires. A
    // packaged driver has the /raw path alone.
    int32_t kos_uart_open_window(struct kos_uart* u, uint32_t window, char const* device,
                                 struct kos_uart_config const* cfg);

    // Take up to n bytes from the receiver and return how many were delivered. Also the place
    // the chip's receive-error latches are read and cleared, which is why it must be called
    // even by a consumer that discards the bytes: on several parts an uncleared framing or
    // overrun flag inhibits all further reception.
    //
    // A BYTE RECEIVED WITH A FRAMING OR PARITY ERROR IS DROPPED: counted in stats.rx_framing or
    // rx_parity, not delivered, not counted in rx_bytes, and the call returns no error for it.
    // A controller that does not tag the byte the error belongs to delivers it and counts the
    // error. The call examines at most n received words, dropped ones included, SO A RETURN OF
    // 0 DOES NOT SAY THE RECEIVER IS EMPTY: n words all dropped return 0 with more behind them.
    // Only a return below n with nothing dropped by the call does.
    //
    // A BYTE THE RECEIVER FLAGGED AS NOISY IS COUNTED IN stats.rx_noise AND DELIVERED, unless a
    // framing or parity error drops it: the flag warns about the line and condemns no byte.
    //
    // A HARDWARE OVERRUN IS COUNTED IN stats.rx_dropped, once for each overrun flag seen, and
    // the bytes read around it are delivered. The count is a lower bound: the flag says one
    // byte at least was lost, not how many. The consumer that owns the ring counts the bytes
    // its ring refused in the same counter.
    //
    // EVERY READ OF A REGISTER THAT CLEARS ERROR LATCHES COUNTS THEM, whichever call makes it.
    //
    // Counts stats.rx_bytes: the bytes delivered.
    uint32_t kos_uart_read(struct kos_uart* u, unsigned char* dst, uint32_t n);

    // Hand up to n bytes to the transmitter and return how many it took, 0 when the
    // transmit buffer or FIFO is full. NEVER spins waiting for room.
    //
    // THIS CALL OWNS THE TX INTERRUPT. A return below n arms the source, so the next
    // drain-room event wakes the consumer; a return of exactly n disarms it. A consumer
    // arming on its own guess would arm an IDLE transmitter, which on a transition-triggered
    // part raises nothing and waits forever.
    //
    // A CONSUMER THAT STOPS SHORT OF EMPTYING ITS QUEUE MUST CALL AGAIN WITH WHAT IS LEFT,
    // even if that is nothing: the disarm only happens on a call that was not refused, so
    // draining in fixed-size segments has to end on a call the device accepted whole.
    //
    // The count is what the DEVICE accepted, so a caller staging out of a ring must release
    // exactly that many (kos_byte_ring_peek then kos_byte_ring_drop) rather than popping
    // first. stats.tx_bytes belongs to the producer that queued the bytes.
    uint32_t kos_uart_write(struct kos_uart* u, unsigned char const* src, uint32_t n);

    // Wait until the transmit path has drained, then return 0. -KOS_EBUSY when the backend's
    // own bound expired with bytes still in flight.
    //
    // "DRAINED" IS AS STRONG AS THE SILICON ALLOWS AND NO STRONGER. With a shifter or
    // frame-finished indication it means the last stop bit left the pin; with only FIFO
    // occupancy it means the FIFO emptied and a byte may still be shifting, so a consumer
    // that must not clip the final byte needs its own delay. Each backend states which it
    // is at its definition.
    //
    // The scope is the device's transmit path; a consumer holding bytes in a ring of its own
    // drains that first.
    int32_t kos_uart_flush(struct kos_uart* u);

    // kos_uart_flush's test taken once: 0 where the transmit path has drained, -KOS_EBUSY with
    // bytes still in flight. NEVER waits.
    int32_t kos_uart_drained(struct kos_uart* u);

    // One character of the longest frame the class opens (start, 8 data, parity, 2 stop), rounded
    // up, on a generator that takes `bit_clocks` periods of a `hz` clock for each bit.
    static inline kos_duration_t kos_uart_char_time(uint64_t bit_clocks, uint64_t hz)
    {
        return kos_ns((int64_t)((12u * bit_clocks * 1000000000ull + hz - 1u) / hz));
    }

    // kos_uart_flush for a backend whose part raises nothing when its shifter empties: test, then
    // sleep one `step` and test again, `sleeps` times at most.
    static inline int32_t kos_uart_flush_timed(struct kos_uart* u, kos_duration_t step,
                                               uint32_t sleeps)
    {
        if (kos_uart_drained(u) == 0)
        {
            return 0;
        }
        for (uint32_t i = 0; i < sleeps; i++)
        {
            kos_sleep_for(step);
            if (kos_uart_drained(u) == 0)
            {
                return 0;
            }
        }
        return -KOS_EBUSY;
    }

    // Quiesce the channel: transmit and receive off, every interrupt source this backend
    // armed disarmed. Returns 0, or a negative kos_errno. Idempotent: an object whose regs is 0
    // returns 0 and nothing is touched, and a close that returns 0 zeroes regs. A CLOSE
    // THAT FAILS KEEPS IT, so the caller can retry it.
    //
    // The regs rules here and in kos_uart_open take a kos_uart that was zero-initialised: one
    // never opened and never zeroed holds an indeterminate address, which a close stores
    // through.
    //
    // RELEASES NOTHING: the device window and any ring block are still held after this returns. A
    // block the open enabled through kos_periph_enable is disabled again, which on a chip whose
    // bus gates it per privilege makes its registers fault until the next open. Flush FIRST,
    // because stopping the channel truncates a frame that is still shifting.
    int32_t kos_uart_close(struct kos_uart* u);

#ifdef __cplusplus
}
#endif

#endif
