<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# Endpoints: synchronous IPC by rendezvous

> In a microkernel the interesting work -- drivers, filesystems, networking -- lives in
> unprivileged userspace servers, and the only way an isolated client reaches a server
> is a kernel-mediated message. This chapter teaches KickOS's IPC primitive: the
> endpoint, a synchronous rendezvous with a kernel-copied bounded payload. It builds on
> [Chapter 2.2](the-blocking-substrate-one-wait-wake-primitive.md) (the wait/wake substrate an endpoint parks on), [Chapter 8.1](handles-and-the-resolve-chokepoint.md) (the
> capability that names it), and [Chapter 8.2](adding-a-kernel-object-type-the-additive-recipe.md) (the additive object recipe it follows).
> It points into `../reference/architecture.md` ("Object model, capabilities & IPC")
> for the exact contract and `../reference/porting.md` for the cross-domain-write
> porting requirement.

## Why IPC is the whole point

A monolithic kernel puts the disk driver, the TCP stack, and the filesystem *inside*
the trusted kernel, where they call each other as ordinary functions. A microkernel
does not: those services are unprivileged tasks in their own protection domains
([Chapter 7](memory-protection.md)), and a client in a different domain cannot call them directly -- the whole
point of the isolation is that it *cannot*. So the client and the server need a
channel that crosses the domain boundary, and the only party both of them trust to
carry a message across is the kernel.

That channel is inter-process communication, IPC, and in a microkernel it is not a
peripheral feature -- it is *the* feature. Every `open`, `read`, `socket` that a
monolithic kernel answers with a function call, a microkernel answers with a message
to a server. If IPC is slow, the whole system is slow; if IPC is unsafe, the isolation
is theater. So the primitive has to be small, fast, and airtight.

*Further reading: Tanenbaum, Modern Operating Systems, ch.2 (message passing) and the
seL4 IPC design, whose synchronous-endpoint shape this follows.*

## The options: buffered channel vs synchronous rendezvous

**Buffered channel.** The kernel holds a queue of messages per channel. A sender can
deposit a message and move on whether or not a receiver is ready, up to the buffer's
capacity; a receiver takes from the queue. This decouples the two sides, but it makes
the kernel a message *store*: it must allocate per-channel buffer memory, decide a
backpressure policy for when the buffer fills, and account for messages in flight.
That is real kernel state and real kernel storage, per channel, for a feature whose
job is to stay minimal.

**Synchronous rendezvous.** There is no kernel-side message storage at all. A send and
a receive must *meet*: whoever arrives first parks ([Chapter 2.2](the-blocking-substrate-one-wait-wake-primitive.md)), and when the second
arrives, the message is copied directly between the two threads' own buffers and both
proceed. The kernel holds only "who is waiting," never the message itself. This is the
seL4 endpoint shape.

## KickOS's choice: synchronous rendezvous

KickOS uses the synchronous rendezvous, for one decisive reason: **the parked side's
own buffer is the storage.** A blocked thread is not running, so its message buffer does
not change, and its memory cannot be taken away underneath the copy either. That second
half rests on a property of the region set worth stating exactly ([Chapter 7](memory-protection.md)). The
regions belong to the thread's **task**, so while one thread is parked, a sibling may run and
change them. But it can only add to them. As long as the task has a thread that can still run
user code, its set only ever **grows**: no call takes RAM away from it, and its device windows
close only when every one of its threads is ending. A parked thread is one that can still run, so a
buffer that was inside the set when the park began is inside it when the copy runs. Its own stack,
the other place a buffer can lie, is there as long as the thread is. (Where memory is translated, a
sibling can unmap a page. There the copy looks up each page as it goes, and answers an error for one
that is gone.) The kernel needs no message memory of its own; it needs only two wait queues and a small count. That matches the
minimalism of the two-object synchronization surface ([Chapter 2.3](priority-inheritance-lending-urgency.md)) and reuses the
blocking substrate wholesale.

The object is correspondingly tiny:

```
struct Endpoint
{
    List     send_waiters;   // senders parked waiting for a receiver
    List     recv_waiters;   // receivers parked waiting for a sender
    uint8_t  recv_holders;   // live capabilities that carry the receive right
    uint16_t next_served;    // intrusive link in that server's served-endpoint chain
    Thread*  server;         // the conventional single receiver, re-set at every recv
};
```

Two wait queues, and one count whose job appears below. The last two fields do not
belong to the rendezvous at all and are worth naming so their absence from the rest of
this chapter is not read as a claim: they record *who last received here*, which is the
handle the call/reply layer of [Chapter 8.5](synchronous-call-and-reply.md) needs to find a server from the outside. The
link is intrusive so that finding every endpoint one thread serves costs a chain walk
rather than a sweep of the endpoint pool with interrupts masked. There is a structural
invariant worth stating: **the two queues are never both non-empty.** If a receiver is
parked, an arriving sender hands off to it immediately rather than parking -- and vice
versa -- so at most one side ever waits. A waiting sender means "no receiver was
here"; a waiting receiver means "no sender was here"; they cannot both be true.

## The rendezvous: the arriving thread copies, under the lock

Here is the load-bearing invariant of the whole design:

> **The arriving (running) thread performs the copy, under one `IrqLock`.**

When a sender arrives to find a receiver already parked, *the sender* copies its data
into the receiver's buffer. When a receiver arrives to find a parked sender, *the
receiver* copies out of the sender's buffer. It is the same copy, opposite direction,
and it is done by whichever thread is currently running.

Why this is safe is the elegant part. At the moment of copy, both buffers are stable:

- The **running** thread's buffer is stable because it is the one running -- nothing
  else can touch it.
- The **parked** thread's buffer is stable because that thread is `BLOCKED` (it is not
  running, so it does not mutate the buffer), and because its siblings can add regions to
  their task's set but never remove one, so the memory cannot go away underneath the copy.

There is no time-of-check-to-time-of-use gap, either, and the reason is the lock rather
than any promise about who may end a park. A park *can* be ended from outside: a deadline
expires, a cancellation arrives, or a forcible kill condemns the thread, and each of those
unwinds the park, unlinks the thread from this endpoint's queue, and wakes it with a
failure status. What makes that harmless here is that every one of those unwinds runs
under the same `IrqLock` as the copy, and so does the resolve, the peer check, and the
copy-or-park. The running thread that finds a peer on a queue holds the lock from the
moment it looks until the moment the copy is done. There is no instant in between for an
unwind to remove the peer it is copying to.

The copy is a bounded `memcpy` between the two user buffers. The size is `n = min(sender
length, receiver capacity)`: a receiver with a smaller buffer *truncates* the message
(datagram semantics -- both sides simply learn `n` bytes moved), which is not an error.
A zero-length send is a legitimate `n == 0` signal, not a failure. So the sender's return splits by
sign, a byte count or a negated `errno`, and the receiver is told apart from the length whether a
message came at all.

The parked side leaves behind exactly what the waker needs -- a small descriptor in its
own thread control block:

```
struct IpcDesc
{
    uintptr_t buf;       // the parked thread's own (already bound-checked) buffer
    size_t    len;       // sender: bytes to send; receiver: buffer capacity
    union
    {
        uintptr_t recv_out;  // receiver: where to say what came (the badge among it)
        uint32_t badge;      // sender: the badge of the capability it sends through
    };
};
```

This descriptor is the endpoint's "step 2" in the three-step wake protocol
([Chapter 2.2](the-blocking-substrate-one-wait-wake-primitive.md)): the arriving thread reads the parked peer's `IpcDesc`, does the copy,
writes the outcome into the peer's `wait_result`, and wakes it. A sender's outcome is the byte count; a
receiver's is 0, the length and the badge written in its own struct. On resume the parked
thread reads only `wait_result` (after the confirm-resume barrier -- [Chapter 2.2](the-blocking-substrate-one-wait-wake-primitive.md)); it
never re-reads its own descriptor.

Sketch of the send path (the receive path is its mirror):

```
send(cap, buf, len, deadline):                       // deadline may be "never"
    if len > KOS_EP_MSG_MAX:            return -EINVAL  // reject oversize; do not clamp
    if not user_readable_ok(buf, len):  return -EFAULT  // sender's own buffer, checked once
    {
        IrqLock lock
        e = cap_resolve(current, cap, CAP_ENDPOINT, CAP_SIGNAL)   // need the send right
        if e == nullptr:            return -EBADF / -EPERM
        if not servable(e):         return -ECONNREFUSED // dead for good (below)
        w = wq_peek_highest(e->recv_waiters)
        if w != nullptr:                             // a receiver is parked -> deliver now
            n = min(len, w->ipc.len)
            copy buf -> w->ipc.buf, n bytes          // running sender copies into parked receiver
            if the sender's buffer is gone: return -EFAULT   // the receiver is still parked
            tell what came at w->ipc.recv_out
            wq_pop_highest(e->recv_waiters)
            w->wait_result = 0
            sched::wake(w)
            return n                                  // did not block: no clock read at all
        if deadline is a poll:      return -EAGAIN   // no receiver parked, and no wait asked
        if deadline has passed:     return -ETIMEDOUT
        current->ipc = { buf, len, ... }             // no receiver -> park
        if deadline is not never:  arm it on current
        sample epoch; wq_block(e->send_waiters, WAIT_EP_SEND, e)
    }
    wq_confirm_resume(current, epoch)                // Chapter 2.2 barrier
    return current->wait_result                      // n (>= 0), -ECONNREFUSED, or -ETIMEDOUT
```

Two details in that sketch carry more weight than they look. The deadline is armed only on
the path that actually parks, so a rendezvous that completes immediately never reads the
clock and never touches the timer's data structures -- the cost of the feature is one
comparison for everyone who does not use it. And the park states *what* it is waiting for
(`WAIT_EP_SEND`) and *which object* owns the list it is on. That tag is not decoration: when
a deadline expires, the timer knows only that this thread's time is up, and the tag is the
only thing that says which queue to unlink it from and which donation to unwind. A wait that
cannot be named cannot be undone from outside.

The bound-checks run **up front, in the caller's context**, before the lock -- each
buffer checked against what *its own owner* reaches: the sender's buffer for read, the
receiver's buffer and struct for write. An unchecked receive buffer
would be a privileged-write oracle; the check is what closes it. (This is the
syscall-argument validation floor -- [Chapter 7.1](alignment-across-the-syscall-boundary.md) and the Reference's "Syscall-argument
validation".)

## Three counts, three jobs: refs, recv_holders and handout_holders

An endpoint follows the additive object recipe ([Chapter 8.2](adding-a-kernel-object-type-the-additive-recipe.md)), so it has the usual
`endpoint_refs[]` refcount that governs *object lifetime* -- how many capabilities name
it, freed at zero. But it *also* carries two holder counts, and conflating any of the three
is the mistake to avoid.

`recv_holders` counts only the live capabilities that carry the **receive right**
(`CAP_WAIT`). It answers a different question than the refcount: not "does anything
still name this endpoint?" but "is there a receiver?" `handout_holders` counts the ones
carrying the **handout right** (`CAP_HANDOUT`), the one right a delegation may turn into
another: its holder can seat a receiver by granting `CAP_WAIT` it does not itself hold. That
is what an init restarting a server needs: it holds the endpoint across the restart without
being counted as its receiver. Together the two counts answer the one question a sender
asks: can anyone still serve this endpoint? They drive two behaviours a plain refcount
cannot:

- **The no-receiver answer.** A sender that finds no receiver waiting **waits for one**, as
  it would for a busy server, as long as the endpoint can still be served: some capability
  still carries `CAP_WAIT` or `CAP_HANDOUT`. A server between its death and its restart is
  the common case: the init holds the handout right, so the endpoint is not dead, and the
  sender waits under its own deadline (`-ETIMEDOUT` when it passes; a `KOS_POLL` sender is
  answered `-EAGAIN`). Only an endpoint **dead for good**, with neither count above zero,
  refuses a sender at once with `-ECONNREFUSED`, whatever its deadline. One endpoint is
  the exception: the published console counts as servable, even with no holder, until its task
  has ended and the kernel has the device back. A send-only client closing its own capability drops `endpoint_refs`
  but neither holder count, so it must *not* trigger this; that is exactly why the counts
  are separate.
- **The parked senders.** When the drop of a right leaves the endpoint dead for good -- the
  last `CAP_WAIT` and the last `CAP_HANDOUT` gone, by a close, a narrow, or the end of
  the holder's task -- any senders already parked would otherwise wait forever. So the close protocol
  ([Chapter 8.2](adding-a-kernel-object-type-the-additive-recipe.md)) for an endpoint wakes
  every parked sender with the same answer a new sender would get, `-ECONNREFUSED`. A writer
  parked on the console through its standard output is the exception: it is woken to write to
  the kernel console:

```
case CAP_ENDPOINT:   // endpoint_rights_dropped: runs on close, narrow AND a task's end
    ep = resolve(e.obj)
    servable = endpoint_servable(ep)   // a holder left, or the live published console
    if dropped has CAP_HANDOUT and ep->handout_holders > 0:  ep->handout_holders--
    if dropped has CAP_WAIT and ep->recv_holders > 0:        ep->recv_holders--
    if ep->recv_holders == 0:                     // nobody can receive here any more
        while ((r = wq_pop_highest(ep->recv_waiters)) != nullptr):
            r->wait_result = -EBADF
            sched::wake(r)
    if servable and not endpoint_servable(ep):    // this drop left it dead for good
        if ep is the published console:
            standard output names the kernel console again
            each s in ep->send_waiters that came by standard output: wake it with 0 bytes taken
        while ((s = wq_pop_highest(ep->send_waiters)) != nullptr):
            s->wait_result = -ECONNREFUSED
            sched::wake(s)
    return 0     // a close is never refused
```

The parked receivers are woken too. The threads of a task share its capabilities, so one of
them may close the capability a sibling is receiving through. Once no capability to receive is
left on the endpoint, no message can be taken there, and each receiver gets `-EBADF`.

`-EPIPE` keeps one meaning: the server died holding the request, which the reply
capability's own close arm answers (`reference/ipc-call-reply.md`).

The no-receiver answer and the parked senders' wake are gap-free with respect to each other
precisely because both run under the one `IrqLock`: a sender either parks while the
endpoint can still be served (and is later taken by a receiver, or woken by the drop that
leaves it dead for good) or finds it dead and is answered at once. There is no window in
between.

Note the contrast with the mutex. A mutex has no capability and no rights at all: it is a
word in user memory, and any thread that can write the word can take the lock
([Chapter 2.3](priority-inheritance-lending-urgency.md)). For an endpoint the split is
real and deniable: `CAP_SIGNAL` gates send, `CAP_WAIT` gates receive, and a server can
hand a client a send-only capability. Rights are only ever interpreted through a type's
own syscalls, so the same bits mean different things per type -- which is fine, as long
as it is a decision and not an accident.

## The minimal set, and what it deliberately omits

The endpoint is intentionally the smallest thing that is a real IPC primitive. Three
omissions are deliberate, not unfinished:

- **No priority inheritance.** A thread parked in a plain send names an endpoint and nobody who owes
  it an answer, so the PI chain walk ([Chapter 2.3](priority-inheritance-lending-urgency.md)) correctly stops at it -- a
  high-priority sender does *not* lend its urgency to a low-priority receiver. An endpoint
  is a rendezvous, not a lock: a plain send is owed nothing, so there is no transaction on
  whose behalf urgency could be lent. The mitigation is configuration: a server that must
  be responsive should out-rank its clients, so it is scheduled promptly when a client
  sends. Donation does exist for the *call/reply* layer built on top of this primitive,
  where a transaction genuinely has a server to lend to, and that is what the `server`
  field above is for: a caller parked in the send half of a call donates to it, while a
  plain sender parked on the very same queue does not. The distinction is the caller's own
  state, not the queue it is on.
- **No call/reply in the primitive itself.** Send and receive are one-way, and neither
  carries the notion of a reply owed. Request-then-await-response is a *separate* layer
  with its own syscalls and its own reply address ([Chapter 8.5](synchronous-call-and-reply.md)); what the endpoint
  omits is any awareness of it, which is what keeps a plain send/receive pair free of
  transaction state it would never use.
- **No mutual exclusion, and no ordering beyond the rendezvous.** An endpoint moves one
  message between two threads; it is not a lock, not a queue, and not a broadcast. Anything
  richer is built above it.

There are also three honest lifecycle asymmetries in the minimal set, each safe in the
intended client/server topology but worth naming:

- **No sender-side broken pipe.** If the last *send*-capable capability disappears
  while a receiver is parked, that receiver waits forever. It cannot happen in the
  intended topology (a server keeps receive rights and hands clients send rights), and
  a symmetric `send_holders` count would fix it, but the minimal set does not carry it.
- **Self-send.** The sole holder of the receive right calling `send` parks forever --
  its own receive capability keeps `recv_holders >= 1`, so the dead-endpoint gate
  passes and no broken-pipe wake ever fires. Unlike the mutex's self-deadlock there is
  no cheap detection, because `recv_holders` counts capabilities, not threads.
- **A park is unbounded unless the caller bounds it.** Send and receive both take an
  optional deadline, and a caller that supplies one gets `-ETIMEDOUT` instead of an
  indefinite park. A poll (`KOS_POLL`) that finds no peer answers `-EAGAIN` and never
  parks. A caller that does not is choosing to wait forever, which is the right
  default for a server's receive loop and the wrong one for a bring-up probe.

## The porting contract: a cross-domain privileged write

One property of the rendezvous reaches down into the arch layer and must be stated as a
porting requirement. When the arriving thread copies into a *parked* peer's buffer, it
writes memory belonging to a **different protection domain** -- the peer's -- while the
regions loaded in the MPU are the *running* thread's, not the peer's. This is the first
and only place the kernel writes user memory outside the current domain (a syscall
normally touches only the caller's own memory).

It works because every MPU backend KickOS targets grants the privileged kernel
background access to all of RAM regardless of which thread's user regions are loaded
(ARM `PRIVDEFENA`, the K64F SYSMPU supervisor background region, RISC-V's M-mode
exemption for unlocked PMP entries, and so on). So the copy, running privileged under
the lock, reaches the parked peer's buffer.

The requirement this creates: **a future memory-protection backend that does not grant
the kernel privileged background access to a parked peer's memory must arrange
equivalent access before this pattern is sound.** A cross-domain rendezvous test, run
under enforcement, is the guard that a new backend has not silently broken it. (See
`../reference/porting.md` and [Chapter 3.7](peripheral-isolation-and-the-hardware-ceiling.md), *Peripheral isolation & the hardware
ceiling*, for where protection backends differ.)

## Where to go next

- The park/wake substrate an endpoint blocks on, and the confirm-resume barrier its
  return value depends on: [Chapter 2.2](the-blocking-substrate-one-wait-wake-primitive.md), *The blocking substrate*.
- The capability that names an endpoint, and the send/receive rights split:
  [Chapter 8.1](handles-and-the-resolve-chokepoint.md), *Naming a kernel object*.
- The additive recipe the endpoint follows, and the close-protocol hook its broken-pipe
  wake rides on: [Chapter 8.2](adding-a-kernel-object-type-the-additive-recipe.md), *Adding a kernel object type*.
- The service-publication story an endpoint is one half of (endpoint control + shared
  memory data, naming/discovery, badged endpoints for authenticating callers):
  `../reference/architecture.md` ("Object model, capabilities & IPC", "Service
  publication").
