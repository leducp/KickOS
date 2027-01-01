// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The RAW UART driver class. Form is the "object in C": a POD struct plus free functions taking it
// by pointer, no ctor, no dtor. An open handle holds a pointer to one const table of functions, which
// its calls go through. It links under the KERNEL BAR: no exceptions, no STL, explicit init, never
// implicit lifetime. It compiles as C.
//
// THE CALLER SAYS WHO DRIVES THE UART. kos_uart_open opens the task's OWN UART: the chip's engine runs in
// the calling thread, on a register window the task holds. kos_uart_connect reaches a SERVED UART:
// another task drives it, and each call is a message (<kickos/sys/uart.h>) to that task's endpoint.
// Neither tries the other. The calls after them are the same, so code handed an open UART runs on either
// kind. Where the two differ, the call below says so: "an own UART", "a served UART".
//
// Interrupt arming, status-flag clearing, FIFO recovery and error-latch handling are MECHANISM and stay
// inside the calls.
//
// A task may hold several channels open at once, of both kinds, each through its own kos_uart: no
// state is kept outside that object.
//
// ONE ENGINE PER IMAGE. The chip's UART library carries the opens and the engine, which a program
// links by naming the class (kickos_link_class_backends). The connect and the calls are in the user
// library, so a program that only connects names nothing, and runs on a chip with no UART engine too.
//
// THE CLASS MOVES BYTES AND NOTHING ELSE. CRLF expansion, retry-on-full and the console's
// line discipline belong to each consumer: system/service/uart for the
// service route, kernel/init/console.cc for the panic route.
//
// READ AND WRITE OWN NO BUFFER. Each carries an explicit length and returns what actually moved. Under KOS_POLL they
// never wait for the line, so a short transfer is the ordinary case and the retry policy is the caller's. Under any
// other deadline a read waits for a first byte and a write until all is taken. A flush waits until all has left.
// ON A SERVED UART EVERY CALL BUT CLOSE ALSO WAITS FOR THE SERVICE'S REPLY, under KOS_POLL for as long as it takes.
// The service takes one request at a time: while a plain
// send of another client waits for room in its queue, which the line makes, it answers nobody. For a flush, and for
// a connect that changes the setting, it replies once the bytes it held have left, however long the line takes, so
// both take a deadline.

#ifndef KICKOS_DRIVER_UART_H
#define KICKOS_DRIVER_UART_H

#include <kickos/sys/errno.h> // KOS_EINVAL, KOS_ENOTSUP, for the shared cfg checks below
#include <kickos/sys/uart.h>  // kos_uart_stats, kos_uart_parity: the wire contract's own

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

    // IMPLEMENTATION-PRIVATE: what the handle runs its calls on.
    struct kos_uart_calls;

    // The instance. `calls` is null in a CLOSED HANDLE, a zero-initialised one included, and set in an
    // open one. A HANDLE IS THE TASK'S, as its window and its capability are: any thread of the task may
    // use it, ONE THREAD AT A TIME.
    struct kos_uart
    {
        struct kos_uart_calls const* calls;
        uintptr_t regs;               // where the task reaches the register window, for an own UART
        kos_cap_t ep;                 // the endpoint of the service, for a served UART
        uint16_t window;              // that window's place in the task's window list
        uint16_t engine_word;         // the engine's own, 0 where it keeps nothing here
        struct kos_uart_stats* stats; // where it counts: null on a served UART whose caller wants no counters
        uint32_t baud;                // THE RATE THE CHANNEL REALLY RUNS AT
        // What to wait for (kos_event_wait) after a -KOS_EAGAIN. All zero where nothing tells the task of this
        // UART: it does not watch it.
        struct kos_event event;
    };

    // What a channel is opened WITH. UART vocabulary only: a device class must not be able
    // to read a service's priority, kind or thread name. The channel's identity is an argument
    // of the open, never a field here.
    struct kos_uart_config
    {
        struct kos_uart_stats* stats; // the caller's counters; null: it wants none
        uint32_t baud;                // 0 = adopt the rate the channel is already running at
        uint8_t data_bits;
        uint8_t parity; // enum kos_uart_parity
        uint8_t stop_bits;
        uint8_t rsv; // reserved zero
        // Which of its device's lines the engine routes its events onto, for an engine that can (the
        // XMC4800's). 0: the first of them the task holds. Not used on a served UART.
        uint16_t line_index;
        // What the interrupt of an own UART raises. ALL ZERO, WHAT MOST PROGRAMS WANT: what its
        // lines raise in the composition, which the open finds. Else yours, for a line you attached
        // with kos_watch. Not used on a served UART.
        struct kos_event event;
    };

    // The cfg clauses every open refuses IDENTICALLY, stated once in the contract's own
    // header so an engine cannot grow its own dialect of them. Returns 0, or -KOS_EINVAL.
    //
    // EVERY OPEN CALLS THIS FIRST, before it looks a name up, touches a register, sends a message or
    // binds the object.
    static inline int32_t kos_uart_cfg_check(struct kos_uart_config const* cfg)
    {
        if (cfg->rsv != 0u or cfg->parity > KOS_UART_PARITY_SPACE)
        {
            return -KOS_EINVAL;
        }
        return 0;
    }

    // Bind the object to the board's UART `name` ("/dev/uart0"), which THE CALLING TASK DRIVES ITSELF,
    // program baud and frame, and put the line live. THE CHANNEL IS OPENED BY ITS NAME, NEVER BY ADDRESS,
    // and any thread of the task may open it.
    //
    // The board device of that name gives the raw device, and the caller's grant of that device the window
    // (kos_find_device). NOTHING ELSE IS TRIED: a UART of that name another task serves is
    // kos_uart_connect's.
    //
    // THE INTERRUPT OF THE UART IS ARMED BEFORE THE UART IS ENABLED, so a program calls this first and waits
    // on u->event after: the kernel keeps every interrupt from here until a wait takes it. The open arms the
    // lines of the UART the composition gives the task and takes no bit: what another source of the
    // notification raised is still there after it. A line the task claimed itself (kos_irq_claim) is armed by its
    // kos_irq_ack, before the open. A task that does not watch the UART opens it all the same, and polls.
    //
    // Returns 0, or a negative kos_errno. u->baud is then THE BAUD THE CHANNEL IS ACTUALLY RUNNING AT, never an
    // echo of cfg->baud and never 0: a backend that can neither program the rate nor read it back
    // REFUSES, for a consumer that cannot tell "programmed" from "ignored" has no way to learn its bytes
    // are leaving at the wrong rate.
    //
    // cfg->baud IS ANY RATE THE CHANNEL'S DIVIDER CAN REACH: the open programs the nearest setting the
    // divider has, and u->baud is the rate that gives, rounded down. IT TELLS THE CALLER HOW CLOSE THE
    // OPEN GOT, and whether that is close enough is the caller's to judge. -KOS_ENOTSUP only where the
    // hardware cannot: a request that rounds to no setting of the divider, or past a maximum the part's
    // manual states. A channel whose divider the backend cannot write has the one setting it runs at.
    //
    // cfg->baud == 0 asks for no rate change: the channel keeps whatever divisor it already
    // has and u->baud is that rate. It is not a licence to return an unknown rate; a
    // backend that cannot read its divisor back still refuses.
    //
    // A BACKEND THAT DOES REPROGRAM WAITS FOR ITS TRANSMIT PATH TO GO IDLE FIRST, and refuses
    // -KOS_EBUSY when its own bound expires with the path still busy. Writing the divisor or
    // the frame into a live shifter corrupts that byte on the wire, and on several parts the
    // write is discarded instead, leaving a channel whose real rate nothing knows. The wait
    // precedes every channel-register write, so this refusal leaves the channel exactly as
    // open found it and a caller may retry.
    //
    // Errors, one meaning each; every open runs kos_uart_cfg_check first:
    //   -KOS_EINVAL   a null argument, or a malformed cfg: what kos_uart_cfg_check rejects, a line_index the
    //                 engine's device has no line for, or an event with only one of its two fields set.
    //   -KOS_ENOENT   a name no UART row of the board carries.
    //   -KOS_EACCES   a row whose raw device the caller does not hold, or a pin of it the caller's task
    //                 does not hold.
    //   -KOS_EBADF    a place that holds no device window.
    //   -KOS_EPERM    a register store the platform refused, or a thread whose core mask is not the line's core.
    //   -KOS_EBUSY    a transmit path still busy at the bound.
    //   -KOS_EIO      a block that does not answer: one that never left reset, or whose register
    //                 update never completes.
    //   -KOS_ENOTSUP  a frame, rate, clock or gate this platform cannot do: a parity its
    //                 controller cannot express, stick parity (MARK, SPACE) included.
    // THE OPEN TURNS ITS BLOCK ON, clock and reset, before it reaches a register of it: the
    // caller prepares nothing. The console's block is on since the boot and opens the same way.
    // What kos_periph_enable refuses refuses the open: -KOS_EBADF, -KOS_EIO or -KOS_ENOTSUP, as
    // above. THE XMC4800 BACKEND SETS NO RATE: a channel other than the console's leaves reset
    // with none and is refused with -KOS_ENOTSUP.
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
    // for the level the chip gives an unconnected input: high is an idle line, with nothing to read; low
    // is a break, counted in stats.rx_framing where the engine measures it.
    //
    // cfg->stats is null where the caller wants no counters, and else outlives the handle. AN ACCEPTED
    // OPEN ADDS TO stats->measured THE RECEIVE COUNTERS ITS CONTROLLER CAN MEASURE
    // (kos_uart_stats_measure); a refused one adds none.
    //
    // Nothing may transfer before open returns 0. Several parts also make the
    // divisor unwritable while the transmitter is enabled.
    //
    // A refusal but one for a null argument leaves the handle closed, whatever a close made on the way
    // answered.
    int32_t kos_uart_open(struct kos_uart* u, char const* name,
                          struct kos_uart_config const* cfg);

    // kos_uart_open for a window named by its place. `window` is the place of the channel's
    // device window in the task's window list, as kos_window_get takes it. `device` is that
    // window's /raw path, which finds the first board device over it, or the board device's own /dev
    // name, -KOS_ENOENT where an engine that routes pins finds no such name; null for a device no board
    // entry wires.
    int32_t kos_uart_open_window(struct kos_uart* u, uint32_t window, char const* device,
                                 struct kos_uart_config const* cfg);

    // Bind the object to the UART ANOTHER TASK SERVES under `path`, any path the composition gives the
    // caller a use of ("/dev/uart1", "/svc/gps"). Returns 0, with the baud the channel is actually running at in
    // u->baud as kos_uart_open leaves it, or a negative kos_errno. u->event is what the service raises to a
    // task that watches `path`, and all zero in another. A window the caller holds is never tried. Any
    // thread of the task may connect.
    //
    // WHAT A SERVED UART COSTS:
    //   - Every call but the close is one IPC round trip or more (kos_uart_read, kos_uart_write), and the
    //     bytes are copied both ways.
    //   - Other tasks may use the same service. They share its line, its receive queue and its transmit
    //     queue: a byte one client reads is gone for the others, and bytes of several writers mix.
    //   - The block, its pins and its interrupt are the service's: cfg->line_index and cfg->event are not used.
    //   - A call may fail for the service: -KOS_ECONNREFUSED for a dead one, -KOS_EPIPE for one that died
    //     with the request in hand, -KOS_EACCES for a right the composition did not give.
    //
    // THE SETTING BELONGS TO THE SERVICE AND IS SHARED BY EVERY CLIENT. A connect that asks for the setting
    // in place (baud 0, the rate asked last or the rate the channel runs at, and the same frame) changes
    // nothing, drops no byte and needs no right. A connect that asks for another one sets it for every
    // client and needs the `config` right (KOS_UART_CONFIGURE of <kickos/sys/uart.h>). SO ANOTHER CLIENT WITH THAT
    // RIGHT MAY CHANGE THE SETTING AT ANY TIME, right after this returned too: u->baud is what it was then.
    //
    // `until` bounds the whole call. A connect that asks for the setting in place waits only its turn, though a
    // change of another client waits already. One that changes it also waits for the bytes the service holds to
    // leave at the old setting, and behind the flushes and the changes other clients asked before. KOS_NEVER waits
    // for good on a line that never moves.
    //
    // A TASK HAS ONE CHANGE WAITING AT MOST: a newer connect of it to the same path, unless refused at once, withdraws the
    // older change, one whose deadline passed included.
    //
    // cfg->stats, null for no counters, counts this handle alone, and rx_bytes is the only counter
    // measured: the channel's own are the service's (KOS_UART_STATS).
    //
    //   -KOS_EINVAL   a null argument, or what kos_uart_cfg_check rejects.
    //   -KOS_ENOENT   a path no task of the composition serves.
    //   -KOS_EACCES   a path the caller has no use of, one it serves itself included, or another setting
    //                 asked without `config`.
    //   -KOS_EIO      a reply that is not one of the protocol's.
    //   What the service's engine answers for the setting, -KOS_ENOTSUP and -KOS_EBUSY among them, as for
    //   kos_uart_open. -KOS_ENOTSUP is also a line with no rate at all, a USB console's.
    //   -KOS_ETIMEDOUT  `until` passed. Whether the setting changes is then unknown: a service that has the
    //                 request makes the change once its bytes have left, with the client gone or not. A connect
    //                 with the setting wanted instead withdraws it.
    //   -KOS_ECANCELED  another thread of the task connected to the same path meanwhile, and this change was not
    //                 made.
    //   -KOS_EAGAIN   KOS_POLL, always: no service answers that fast.
    //   What kos_call answers, -KOS_ECONNREFUSED for a dead service among them.
    //
    // A refusal but one for a null argument leaves the handle closed.
    int32_t kos_uart_connect(struct kos_uart* u, char const* path, struct kos_uart_config const* cfg,
                             kos_monotonic_t until);

    // Wait for a first byte, to `until` at most, then take up to n bytes from the receiver and return how many were
    // delivered, or a negative kos_errno where none was. It does not wait for n. An `n` of 0 returns 0.
    //
    //   -KOS_EAGAIN     KOS_POLL with nothing to read now: wait on u->event and call again.
    //   -KOS_ETIMEDOUT  `until` passed with no byte. One that has passed before the call: an own UART is tried once, and a
    //                   served one is not asked.
    //   -KOS_ENOTSUP    any other deadline than KOS_POLL, in a task that does not watch the UART: u->event is
    //                   all zero then, and nothing could end the wait.
    //   -KOS_EBADF      a closed handle, here and in the two calls below.
    //   -KOS_EINVAL     a null `u`.
    //   What kos_event_wait answers. On an own UART there is no other refusal.
    //
    // THE WAIT IS ON u->event, WHICH ONE THREAD AT A TIME WAITS FOR: a bit goes to one waiter, and it is the same for
    // received bytes and for room. A thread that waits for both directions uses KOS_POLL and waits itself.
    // On an own UART a read that waits also disarms the transmit interrupt a short write armed.
    // A service that dies wakes the call: it goes on with a service that is started again, which has its first setting,
    // and answers -KOS_ECONNREFUSED where none comes any more.
    //
    // A RETURN BELOW n SAYS THERE IS NOTHING MORE NOW, so a caller woken by an event reads until one
    // and then waits. On an own UART that holds unless the call dropped a byte (below). On a served
    // one the call sends as many requests as n takes, stops at the first the service answers short,
    // and also returns below n where a request was refused after others moved bytes. The next call answers a
    // refusal that lasts.
    //
    // On a served UART a refusal is what the service or kos_call answered: -KOS_EACCES without
    // `read`, -KOS_ECONNREFUSED for a service dead for good, -KOS_EPIPE for one that died with the request
    // in hand, which says nothing of what it did with it, -KOS_EIO for a reply that is not one of the
    // protocol's. A call that gives up at `until` takes no byte along: what the service had for it stays there for
    // the next read. Only through a relay from another node can they be lost. The service has read the receiver and
    // handled its errors already, so what follows is of an own UART.
    //
    // This is also the place the chip's receive-error latches are read and cleared, which is why it
    // must be called even by a consumer that discards the bytes: on several parts an uncleared
    // framing or overrun flag inhibits all further reception.
    //
    // A BYTE RECEIVED WITH A FRAMING OR PARITY ERROR IS DROPPED: counted in stats.rx_framing or
    // rx_parity, not delivered, not counted in rx_bytes, and the call returns no error for it.
    // A controller that does not tag the byte the error belongs to delivers it and counts the
    // error. Under KOS_POLL the call examines at most n received words, dropped ones included, SO 0 DOES NOT SAY THE
    // RECEIVER IS EMPTY: it is n words all dropped, with perhaps more behind them. Read again: only
    // -KOS_EAGAIN, or a return below n with nothing dropped by the call, says to wait.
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
    int32_t kos_uart_read(struct kos_uart* u, unsigned char* dst, uint32_t n, kos_monotonic_t until);

    // Hand n bytes to the transmitter, waiting for room to `until` at most, and return how many it took, or a
    // negative kos_errno where it took none: -KOS_EAGAIN under KOS_POLL when the transmit buffer or FIFO is
    // full, and else the refusals of kos_uart_read, with `write` for the right. An `n` of 0 returns 0.
    //
    // KOS_POLL takes what there is room for now. Any other deadline waits until all n are taken, and returns below n
    // at `until` or at a refusal. ON A SERVED UART A PIECE PAST THE COUNT MAY THEN HAVE BEEN TAKEN TOO, its answer
    // lost or late, -KOS_ETIMEDOUT and -KOS_EPIPE included: who sends the rest again may send those bytes twice.
    //
    // While it waits on an own UART, a byte received and not read wakes it again and again: where the line brings
    // bytes too, use KOS_POLL and serve both directions.
    //
    // UNDER KOS_POLL A RETURN BELOW n SAYS THERE IS NO MORE ROOM NOW. A served UART takes the bytes into its
    // service's queue, in as many requests as n takes, stopping at the first one taken short. One
    // refused after others moved bytes also returns below n, and the next call answers a refusal that lasts.
    //
    // ON AN OWN UART THIS CALL OWNS THE TX INTERRUPT. Under KOS_POLL a return below n arms the source, so the next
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
    int32_t kos_uart_write(struct kos_uart* u, unsigned char const* src, uint32_t n, kos_monotonic_t until);

    // Wait until every byte written has left, to `until` at most, on an own UART and on a served one alike:
    //
    //   0               the bytes have left.
    //   -KOS_ETIMEDOUT  `until` passed with bytes still in flight. They still leave: a flush takes none back.
    //   -KOS_EAGAIN     the same for KOS_POLL.
    //
    // KOS_POLL and a deadline already passed test once, and answer 0 too where the bytes have left.
    //
    // KOS_NEVER waits for good on a line that never moves.
    //
    // "LEFT" IS AS STRONG AS THE SILICON ALLOWS AND NO STRONGER. With a shifter or
    // frame-finished indication it means the last stop bit left the pin; with only FIFO
    // occupancy it means the FIFO emptied and a byte may still be shifting, so a consumer
    // that must not clip the final byte needs its own delay. Each backend states which it
    // is at its definition.
    //
    // ON AN OWN UART it covers the device's transmit path: a consumer holding bytes in a ring of its own
    // writes those first. No interrupt tells it, so the call looks once a character, and returns within one
    // of the last bit.
    //
    // ON A SERVED UART (KOS_UART_DRAIN) it covers every byte the service took before it, any client's, the
    // service's queue included, and is refused as a write is. A service holds only so many flushes and changes
    // of setting at once: a call it has no place for is sent again until `until`. The one test of KOS_POLL or of a
    // passed deadline is a round trip with no deadline: it does not wait for these bytes, but it does for a service
    // that answers nobody while the line holds up a plain send.
    // The USB console answers -KOS_EIO where the host never got a packet the flush waited for.
    int32_t kos_uart_flush(struct kos_uart* u, kos_monotonic_t until);

    // Quiesce the channel: transmit and receive off, every interrupt source this backend
    // armed disarmed. Returns 0, or a negative kos_errno. Idempotent: a closed handle returns 0 and
    // nothing is touched, a null `u` is -KOS_EINVAL, and a close that returns 0 closes the handle. A CLOSE THAT FAILS LEAVES
    // IT OPEN, so the caller can retry it.
    //
    // ON A SERVED UART IT CLOSES THE HANDLE ALONE, sends nothing and never fails: the UART is its
    // service's and runs on for the other clients.
    //
    // It takes a kos_uart that was opened or zero-initialised: one never opened and never zeroed
    // holds an indeterminate pointer, which a close calls through.
    //
    // RELEASES NOTHING: the device window is still held after this returns. A
    // block the open turned on stays on, except on the K64F, whose bus gates it per privilege:
    // there it is disabled again, and its registers fault until the next open. Flush FIRST,
    // because stopping the channel truncates a frame that is still shifting.
    int32_t kos_uart_close(struct kos_uart* u);

#ifdef __cplusplus
}
#endif

#endif
