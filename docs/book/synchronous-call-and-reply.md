<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# Synchronous call/reply: the reply address

> A device driver in a microkernel is an unprivileged server: a client asks it to do a
> transaction and waits for the result. The endpoint of [Chapter 8.3](endpoints-synchronous-ipc-by-rendezvous.md) gives one-way send and
> one-way receive; a request-then-await-response needs a second half. This chapter teaches
> that half -- the reply address -- as a minimal delta over the rendezvous, why
> it needs no new kernel object, why it must carry priority with it, and how a bus driver is
> built from it. It builds on [Chapter 8.3](endpoints-synchronous-ipc-by-rendezvous.md) (the endpoint it extends), [Chapter 8.1](handles-and-the-resolve-chokepoint.md) (what a
> handle is, and why this name is not one), [Chapter 2.3](priority-inheritance-lending-urgency.md) (the priority-donation vocabulary it reuses),
> and points into `../reference/ipc-call-reply.md` and `../reference/bus-service.md` for the
> exact contracts.

## Why one-way messages are not enough

The endpoint ([Chapter 8.3](endpoints-synchronous-ipc-by-rendezvous.md)) is deliberately one-way: a send meets a receive, one bounded
copy happens, both proceed. That is the right primitive for a byte stream -- a console
driver receives bytes a client sent and never "answers" a particular send.

A bus driver is different. A client asks an SPI driver to *clock these bytes and give me
back what came in*, and it cannot continue until it has the answer. This is remote
procedure call: request, block, response. Built from raw endpoints it is clumsy and
unsafe. The client would need its own endpoint for the driver to send the answer back on,
the driver would have to be told which endpoint to use, and nothing would stop a second
client from receiving the first client's answer. The pattern is common enough -- every
SPI, I2C, block, and network transaction is a call -- that it deserves a primitive.

*Further reading: the L4 microkernel family, whose call/reply "fastpath" this follows;
Liedtke, "Improving IPC by Kernel Design."*

## The options: a reply endpoint, a reply capability, or a reply address

**A reply endpoint per client.** Give every client a private endpoint the server sends the
answer on. It works, but it is heavy: an endpoint object per client, a way to tell the
server which one to use per request, and the server must be trusted to send to the right
one. The isolation you want -- this answer reaches exactly this caller and no one else --
is a convention, not a mechanism.

**A reply capability.** Observe what the kernel already knows at the moment a call is
delivered: the caller is *blocked*, waiting for exactly this answer. A blocked thread is
not running, so its control block -- where its buffer pointer, its capacity, its priority
all live -- is stable, kernel-visible state. The kernel can place in the server's handle table a
one-shot capability that names that blocked caller. No per-client endpoint, no trust. But the
table is finite, and a client's call now takes a slot of the *server's*. So there is a bound on
how many callers a server may hold, a refusal for the call that meets it, and an entry to
close on every path that does not reply.

**A reply address.** Look again at who is protected from whom. The danger is a server answering
somebody who never called it. The kernel can rule that out at the moment of the reply, from the
*caller's* side: is this thread blocked, waiting for a reply from this very task? Then the
name the server presents needs no protection of its own. It can be a plain number, handed over with the
request as a network packet carries its sender's address, and kept by the server wherever it likes.

## What KickOS chose: the parked caller IS the reply object

KickOS gives every received call a reply address, `kos_reply_t`, a 64-bit number naming the calling
thread and which of its calls this is. The caller's own blocked control block is the reply object;
the number is how the server says which one it means.

- **No object, no allocation, no slot.** The caller already exists and is already parked. A server
  may keep as many addresses as it has memory for and answer them in any order: a driver can keep a
  slow request and go on serving.
- **A made-up number is harmless.** The kernel answers only a thread that waits for a reply from the
  task that replies, in the call the number names. A server that invents numbers can at best answer
  one of its own callers.
- **Any thread of the server can answer.** One thread receives and gives the number to a worker, as it
  would give any other number, and the worker answers.
- **A late reply reaches nobody.** A caller may give up while the server still keeps its address, and
  call again. The number counts the calls, so the old one names a call that is over, and the reply is
  refused. The count goes on when a new thread takes a dead one's place, and it is wide enough never
  to come round.
- **Nothing to close.** To refuse a request, a server answers it with an error of its own protocol. A
  refusal is an answer like any other.

The caller does not park on a wait queue the way a plain sender does. Once its request has
been picked up it is blocked but *queue-less*, waiting for the server rather than on
the endpoint. Parking on no list at all is a general primitive rather than a special case
built for this path: a thread waiting for another to exit, or for a task to empty, is
queue-less in the same way. What they share is that the only thing able to find such a
thread again is its wait edge ([Chapter 2.2](the-blocking-substrate-one-wait-wake-primitive.md)), so the edge has to name a kind that some waker
actually sweeps for. "Blocked" therefore does not imply "on a queue" anywhere in this
kernel, and code that walks waiters must ask the edge rather than assume a list.

## Why the fast path is the isolation

The elegant part is what the blocked caller buys structurally. When the server is
already waiting to receive, a call is a direct handoff: under one critical section the
kernel copies the request into the server's buffer, tells it the reply address, and
switches straight to the server. The server runs the transaction -- touching its device
registers -- *under its own MMIO grant*, because it is an ordinary unprivileged thread
of a task whose memory-protection regions include that device window and no other device
([Chapter 7](memory-protection.md)). Then it replies, and the kernel switches straight back to the caller.

KickOS also has a register form of this handoff, on the architectures with no address
translation (Armv6-M, Armv7-M, RXv3 and RV32IMAC) and one kernel core: the whole call
completes inside the trap (`kickos_ipc_fastpath` in `kernel/syscall/syscall_ipc_fast.cc`).
It applies only when every condition holds: the call is untimed; the request and the
reply fit in the caller's argument registers; the endpoint is served on this core; a
server thread is already parked receiving, with interest in replying; and the caller does
not outrank it, since that would need the donation of the next section. Every test runs before the first write,
so a call that fails one falls through to the general path with nothing changed, and
that path gives the answer. `../reference/ipc-call-reply.md` has the exact contract.

So the request never passes through privileged code that "does the transaction on the
client's behalf." The driver is not a syscall; it is a peer in another protection domain,
reached by a message, doing the work under its own authority. The fast path and the
isolation are the same thing: the capability *is* the fast path ([Chapter 8.4](the-fast-path-is-the-capability-gpio-direct-mmio.md) makes the
same argument for a GPIO toggle). Nothing is gained by wrapping the driver in a kernel
service -- that would only re-pay the boundary crossing and dissolve the isolation.

## Why donation is required, and one funnel that keeps it honest

There is a trap in synchronous RPC that the endpoint chapter's "no priority inheritance"
note foreshadows. Suppose a high-priority client calls a low-priority driver. The driver
runs the transaction at *its own* low priority. Now a medium-priority thread becomes
ready. It preempts the driver -- which is, right now, doing the high-priority client's
urgent work -- and the transaction stalls for as long as the medium thread wants to run.
The high-priority client is blocked the whole time. This is priority inversion, and on a
bus doing cyclic real-time traffic it is fatal.

The fix is the same idea as the priority-inheritance mutex ([Chapter 2.3](priority-inheritance-lending-urgency.md)): while the driver
is serving a caller, it should run at the caller's priority. So a call *donates* the
caller's urgency to the server across the handoff, and if a caller has to queue because the
server is busy, it boosts the server the moment it enqueues -- not later. When the reply is
sent, the donation is withdrawn.

The danger with any such scheme is withdrawing wrongly. If you "restore the server to its
base priority" on reply, you clobber a boost it legitimately still holds -- from a mutex it
owns, or another caller queued behind this one. [Chapter 2.3](priority-inheritance-lending-urgency.md) already solved this for mutexes
with a single rule: never restore, always *recompute* the effective priority from all live
reasons to be boosted. KickOS extends that one function to also account for callers
waiting for a reply and queued callers, and routes the mutex path through it too. There is exactly
one place that computes a thread's effective priority, and it looks at every source at once:
the thread's base, the mutexes it holds that others wait on, the callers it has not answered
yet, and the callers queued on the endpoint it serves. A server that keeps several callers runs at the
highest of their priorities until that one is answered. The priority is lent to the thread that
received the call, even when a worker answers it: the kernel cannot know which worker will. So a
server with a pool gives its workers a priority that fits their callers. Withdraw a donation and the recompute simply stops
counting that source; anything else still boosting the thread survives. Two separate
recompute paths would eventually disagree and let a driver deflate below a donation it still
owes -- one funnel or the invariant rots.

## A client's mistake stays with the client

A call can go wrong at the client's end: its buffer is gone when the request is read or when the reply
lands, or the client itself is. The server did nothing wrong and can repair nothing, so it is not told as an
error. The client hears of its own bad buffer, and the server's receive goes on to the next message. A
server loop then has one rule: an error is its own, and it ends on it.

This is a matter of isolation and not of comfort. If a bad client made its server's receive fail, a loop
that leaves on every error would let one client take a shared service away from all the others.

## Calls it takes, and calls it never answers

Every receive takes calls, so a listener made for plain sends answers a call it did not expect with an
error of its own protocol. Dropped, that call would hold its caller until its deadline.

How many callers a server keeps is the server's own affair. When it has enough, it stops receiving:
the callers behind them wait in the kernel's queue, highest priority first, and nothing is refused.

Everything else is the death matrix in the Reference. When a thread ends, each caller
whose call it received, and that nobody has answered, wakes with a broken-pipe error. A caller that gave up is simply gone, and the late reply is
refused. The guarantee a client gets is narrower than "a call always returns", and the difference
matters.

What the kernel does not do is bound a server that stays alive and simply never
answers. Nothing in the call path arms a timer of its own, so a server stuck in a loop,
or one whose error path forgets to reply, leaves its caller parked with no bound at all.
The same is true of a cycle a client builds itself, calling itself or two servers calling
each other: there is no cycle detection on this path. The one bound over all of these is
the caller's own deadline, which is optional and which ends the wedge without ever naming
its cause. That is a deliberate division of labour rather than an omission (the kernel
cannot tell a slow transaction from a wedged one), but it puts a real obligation on both
sides: a client that cannot afford to wait forever passes a deadline, and a server replies
on every path. The next section states the server half again, because it is the rule most
often broken.

## The service model: a class, and a thread that speaks the wire

With the primitive in hand, a driver is built in two layers, and the split is the same
constructor-freedom boundary the driver model draws elsewhere ([Chapter 3.7](peripheral-isolation-and-the-hardware-ceiling.md)).

- **The class is the transaction engine.** Given a device register window and a request, it
  clocks the bytes: fill and drain the FIFO, assert and release chip-select, poll or wait
  on the completion IRQ. It is chip-specific, freestanding, and takes its register base as
  an explicit argument -- no constructor, no static state -- so the *same* engine code can
  run inside the privileged kernel or inside an unprivileged driver.
- **The service is a thread that owns one class instance and speaks a wire format.** Its
  whole life is a loop: receive a request, run it through the class under the MMIO grant,
  reply. One service thread per controller instance -- four SPI controllers are four
  threads, each with its own device window, its own endpoint, its own chip-select surface.
  This is the honest expression of "a grant is a security boundary": a fault in one
  controller's driver cannot reach another's window.

The wire format between client and service is a small request/reply struct -- a header, a
deadline, and inline payload bytes -- that describes a bus transaction without
naming any controller's registers. The exact layout, the payload (full-duplex for
SPI, addressed phases for I2C), and the chip-select policy live in
`../reference/bus-service.md`. The one discipline worth stating here because it is a
correctness rule, not a detail: **the service replies on every path, including the error
paths.** A request the service drops instead of answering is a client blocked
forever. The loop must answer it -- with a real result or with an error status -- every
time.

## How a driver reaches its client

One question remains: how does a client come to hold a capability on the driver's endpoint
in the first place? The answer ties straight back to the handle table and the resolve
chokepoint ([Chapter 8.1](handles-and-the-resolve-chokepoint.md)). Capabilities are given to a task when it is created. When init
brings up a bus service it creates the endpoint, then creates the driver's task with a
receive-only capability on it and hands clients a send-bearing capability on the same
endpoint by delegation -- each capability narrowed to exactly the rights that side needs
(the driver receives and does not re-delegate; the client sends and cannot receive). The
client never "looks up" the driver by a global name; it is *given* a handle, and every use
of that handle resolves through the one chokepoint that checks liveness, type, and rights.
A client that was not given the capability cannot manufacture one -- which is the whole
point of capability-based authority, applied to reaching a driver.

The board decides *which* services exist and how they are configured -- their register
base, window size, priority, chip-select choice, target clock -- and it says so as data: a
composition naming each driver and its instance, which the composed init walks at bring-up,
before the application's `main`. That keeps the routing space (which peripheral, which
pads, how many instances) where it belongs, with the product integrator, and out of the
kernel. The shape of that data surface is in `../reference/architecture.md` (service
publication) and `../reference/bus-service.md`.

## Where to go next

- The endpoint rendezvous this extends, and its deliberate one-way minimalism:
  [Chapter 8.3](endpoints-synchronous-ipc-by-rendezvous.md), *Endpoints: synchronous IPC by rendezvous*.
- The handles that name everything else, and the resolve chokepoint every use passes through:
  [Chapter 8.1](handles-and-the-resolve-chokepoint.md), *Naming a kernel object*.
- The priority-donation vocabulary and the recompute-not-restore rule the funnel unifies:
  [Chapter 2.3](priority-inheritance-lending-urgency.md), *Priority inheritance*.
- Why a driver's device access is direct MMIO under its own grant, not a kernel call:
  [Chapter 8.4](the-fast-path-is-the-capability-gpio-direct-mmio.md), *The fast path is the capability*.
- The exact numbers, error codes, donation contract, and limits:
  `../reference/ipc-call-reply.md`. The bus wire format and chip-select policy:
  `../reference/bus-service.md`.
