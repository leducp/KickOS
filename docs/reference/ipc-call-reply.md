<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# Synchronous call/reply IPC -- the reply address

The exact contract for the L4-style call/reply fastpath layered on the endpoint
rendezvous (`../book/endpoints-synchronous-ipc-by-rendezvous.md` narrates the endpoint;
`../book/synchronous-call-and-reply.md` narrates the why of this layer). Code source of
truth: `kernel/syscall/syscall_ipc.cc` (`endpoint_call` / `endpoint_reply` /
`endpoint_reply_recv` / `endpoint_recv_locked`),
`kernel/include/kickos/reply.h` (what the number holds), `kernel/syscall/cap.cc`
(`cap_teardown`, a server's death),
`kernel/sync/sync.cc` (`thread_effective_prio`), `kernel/thread/park.cc`
(`thread_abort_park`), `kernel/amp/ampwindow.cc` (the far reply's route),
`kernel/irq/irq.cc` (a line raising its notification), `kernel/notify/notify.cc` (the notification, its waits and its raises),
`user/include/kickos/sys/abi.h` (numbers + `struct kos_recv`),
`user/include/kickos/sys/call_lens.h` (the packed lengths), `user/include/kickos/sys.h` (the C stubs). If a page and the code disagree, the page is
the bug.

## The reply address (`kos_reply_t`)

A call parks the CALLER until a reply arrives. While parked it cannot run, so its TCB is stable
kernel-visible state and is itself the reply object. A received call carries its REPLY ADDRESS, a
64-bit number naming the caller and which of its calls this is. The server keeps it in its own
memory, as many as it likes, and answers in any order. It is no capability: no table slot holds
it, nothing is minted and nothing is to be closed. `KOS_REPLY_NONE` (0) names no call.

The number is opaque to a program. What the kernel puts in it (`kickos/reply.h`):

| | bits 0-7 | above |
|---|---|---|
| a call of this node | the caller's pool slot plus one, 1 to 254 | 56 bits: the calls that slot ever made |
| a call from another node | `REPLY_FAR` (255) | bits 8-15 the call's record among this node's, then 48 bits: how often that record died |

- **It is `Thread::call_id`**, moved on by each call before it is delivered
  (`REPLY_CALL_STEP`). The count belongs to the thread SLOT and not to the thread: `thread_create`
  clears the TCB and keeps it, so a thread that takes a dead one's slot makes calls of its own.
- **The count never comes round.** At one call each microsecond, 56 bits last more than two
  thousand years and 48 bits almost nine.
- **It tells the server how many calls that client's slot has made**, and which slot it is: a server
  that reads the number learns both.
- **A build where a pool slot does not fit the low byte does not compile** (`kickos/reply.h`, and
  `NODE_RECORDS` in `kernel/amp/ampwindow.cc` for the records).

**Resolving it (`reply_caller`, `syscall_ipc.cc`).** The number is the server's own, so nothing in it
is trusted. Under one `IrqLock`: the slot is in range, its `call_id` is exactly this number, and that
thread waits in `WAIT_EP_REPLY` on a thread of the task that replies. Anything else is `-KOS_ESRCH`
and touches nothing. A made-up number is harmless: a task can only answer a caller that waits on one
of its threads, and only in the call that caller is in.

**Any thread of the task that received a call can answer it**, with `kos_reply` or `kos_reply_recv`, so
one thread can receive and a pool of workers answer. The address is all a worker needs. Two
things stay with the thread that received the call, whoever answers:

- **The caller's priority.** It is lent to the thread that received, until the call is answered. The
  kernel cannot know which worker will answer, so a program gives its workers a priority that fits
  their callers.
- **The caller's fate.** When the thread that received a call ends, the caller gets `-KOS_EPIPE`, even if
  another thread kept the address.

A call is answered once. Of two threads that answer it at the same time, on two cores included, one gets 0 and
the other `-KOS_ESRCH`, and the caller is woken once.

**Every kept caller lends its priority until it is answered or gives up** (*Priority donation*
below), so a server that keeps many runs at the highest of theirs, and each reply looks through the
ones still kept to find what is left of it, with interrupts off. A thread waits in one call at a time,
so both the callers of this node a server can keep and that walk are bounded by the system's thread
slots, and by nothing smaller: a server that wants less bounds how many requests it keeps. The
simplest bound is to stop receiving; later
callers then wait in the kernel's queue, the highest priority first.

**To refuse a call, answer it** with an error of the service's own protocol. A request dropped with
no answer leaves its caller parked to its deadline, or under `KOS_NEVER` until the server dies.

## TCB call state

`Thread` carries, valid only while parked in a call:

- `call_rx_cap` -- reply capacity (the in-place buffer size).
- `call_state` -- `CALL_NONE` / `CALL_SEND_WAIT` (still parked on the endpoint's
  `send_waiters`) / `CALL_REPLY_WAIT` (waiting for the server that took the call, on its
  `reply_waiters`, or for a far node where the park is `WAIT_EP_FAR_REPLY`).

`call_id`, the reply address of the thread's latest call, outlives the call.

`call_state` is single-writer-clean at every park/unpark: `rendezvous_once` sets
`CALL_NONE` before parking a plain sender, and `rendezvous`, which a send and a call share, sets
it after `wq_confirm_resume` on EVERY return path. Without this an EPIPE-drained call would leave
`CALL_SEND_WAIT` set and a later plain `kos_send` would be misread as a call.

## `KOS_SYS_CALL = 46`

    kos_call(kos_cap_t ep, void* buf, size_t send_len, size_t recv_cap,
             kos_monotonic_t until) -> int32_t

One buffer carries the request out and receives the reply back (**in-place**): the
request is fully copied at rendezvous before the caller parks, so overwriting `buf` with
the reply is safe. A client wanting split tx/rx copies locally.

**The reply is in `buf` once `kos_call` returns, and is promised there no earlier.** The register form
brings a short reply back in the caller's registers, and only the caller, once it runs again, stores
it in `buf`; every other call has it there before the caller is woken. Which form a call took
depends on the lengths, the deadline, the two priorities, the processor and whether the server was
already waiting in its receive, so nothing may rely on it.
A thread that shares `buf`, the server included, may still read the request there after `kos_reply`
returned, and what it stores there before the call returns may be overwritten.

- Requires `CAP_SIGNAL` on `ep` (a `CAP_ENDPOINT` cap), the same right as `kos_send`.
- `send_len > KOS_EP_MSG_MAX` (256) -> `-KOS_EINVAL` (never clamped). `recv_cap` above the
  bound is clamped (harmless). Reply truncation into `recv_cap` follows datagram semantics
  (not an error).
- The caller is named by its thread-pool slot in the reply address, so any thread the
  pool seats may call, root included. Idle is the one TCB outside the pool and it issues no
  syscall at all.
- Returns reply bytes (`>= 0`), or a negative error:

| Return | Meaning |
|---|---|
| `>= 0` | reply byte count (post-truncation into `recv_cap`) |
| `-KOS_EINVAL` | `send_len` exceeds `KOS_EP_MSG_MAX`, or the shared window refused a far call's publication for a reason other than its ring |
| `-KOS_EFAULT` | `buf` not readable (`send_len`) or not writable (`recv_cap`) by the caller, at the call or since, or a server whose own buffer went away (see **A copy the boundary check cannot promise** below), on either node for a far call. Where the backend has the register form (armv6m, armv7m, rxv3, rv32imac), a call with `KOS_NEVER` and both lengths at most `KOS_CALL_REG_BYTES` (20) reads and writes `buf` in the stub, so a `buf` the caller cannot reach may fault the caller there instead |
| `-KOS_EBADF` | bad endpoint cap |
| `-KOS_EACCES` | missing `CAP_SIGNAL` |
| `-KOS_ECONNREFUSED` | the endpoint is dead for good, whatever the deadline, and nothing was sent: none holds `CAP_WAIT` (`recv_holders == 0`) and none holds `KOS_CAP_HANDOUT` (`handout_holders == 0`), so no receiver can come (`endpoint_servable`). A far call's is the serving node's answer (the far-call section) |
| `-KOS_EPIPE` | the thread that received the call ended before anyone answered it; for a far call, also a peer ring whose index this node cannot believe, or a reply slot a resynchronisation took back, or a node that stopped, at once and whatever the deadline (*A node that stops* below) |
| `-KOS_EAGAIN` | `KOS_POLL`, under which a call, always waiting for its reply, is refused; nothing was sent |
| `-KOS_ETIMEDOUT` | any other deadline passed; no reply was received and none can arrive later |
| `-KOS_ECANCELED` | the caller was cancelled while it waited; it dies at its next system call entry |

Both buffer bound-checks run up front, in caller context, once. Two paths:

- **Fastpath** (a receiver is already parked in recv): under one `IrqLock`, copy the request into the
  receiver's buffer and write the OUT half of its `struct kos_recv` with the reply address, THEN pop it,
  so a caller whose own buffer is refused leaves it parked. Repurpose the caller's `ipc` to the reply
  target, park the caller queue-less in `CALL_REPLY_WAIT`, donate (D1), and wake the server (switches to
  it now).
- **Slowpath** (no receiver parked in recv, and the endpoint can still be served): park on
  `send_waiters` in `CALL_SEND_WAIT`; the transfer + donation happen later in server
  context inside `endpoint_recv_locked`. Boost the conventional server now (D2) if this caller
  outranks it. **A call is a RENDEZVOUS (ruled 2026-11-25)**: an endpoint with no receiver at
  all, its server dead and restartable or not yet started, parks the caller exactly as a busy one
  does, under the caller's own deadline, so long as a holder of `CAP_WAIT` or `KOS_CAP_HANDOUT`
  remains. Where no server thread exists, `Endpoint::server` is null and D2 has no target: the
  caller parks undonated, and the first receive on the endpoint makes its receiver the server
  every queued caller lends to, whether that receive pops it or not. A receiver that is
  dying, or one of a published console whose task ended, takes nothing; the caller parks for the
  next one.
- **Dead for good** (no `CAP_WAIT` and no `KOS_CAP_HANDOUT` holder left): refused at once with
  `-KOS_ECONNREFUSED`, parking nowhere. The drop that leaves neither holder refuses every caller
  and sender already parked there (`endpoint_rights_dropped`, `refuse_senders`).

**The deadline.** `until` is an absolute deadline on the monotonic clock, `KOS_NEVER` for none
and `KOS_POLL` for a try. It crosses the trap as one 64-bit limit word in two argument slots, low
half then high (`kos_limit_word`, all ones for no limit).

- **The lengths share one argument slot.** The trap frame carries five argument slots, and the
  deadline takes two of them, so the stub packs `send_len` and `recv_cap` into a single slot
  (`kos_call_lens_pack` of `<kickos/sys/call_lens.h>`, nine bits each, both bounded by
  `KOS_EP_MSG_MAX`) and the dispatch arm unpacks. No program packs: the calls take plain lengths. A `kos_call` of no deadline whose two lengths both fit `KOS_CALL_REG_BYTES` (20) tries the
  register form, `KOS_SYS_CALL_REG`, first, and reissues here where that is refused;
  `kos_call_generic` is the same call issued straight to this trap.
- The pack SATURATES each field at 511 rather than masking it. The kernel remains the sole
  validator, and a masked `512` would arrive as `0` and become a silent zero-length call; a
  saturated `511` is still above `KOS_EP_MSG_MAX`, so the `-KOS_EINVAL` still fires.
- **ONE deadline spans BOTH phases**, the wait on `send_waiters` and the wait for the reply.
  It is armed once, at the call, and survives the handoff between the two: that transition
  moves the caller through `link` while the timer delta list uses `tnext`, and the cancel
  lives in `sched::wake`, which a park-to-park migration never reaches.
- **A timeout is not an abort.** If a server already took the request, it keeps the address; its
  later `kos_reply` gets `-KOS_ESRCH`, and reaches no later call of that thread. The caller stops
  lending its priority at the timeout.

## The reply alone: `KOS_SYS_REPLY_RECV` with no `struct kos_recv`

    kos_reply(kos_reply_t reply_to, void const* buf, size_t len) -> int

Completes a call: hand the reply to the parked caller and wake it. The stub issues
`KOS_SYS_REPLY_RECV` with the address in two argument slots, its low word in the first and its high
word in the fifth, the packed lengths carrying `len` and a receive capacity of 0, and a null struct. The
dispatch answers a null struct with the reply alone, at the top of the arm and before any of the
receive's validation, so it receives nothing and never parks. An address answers once.

| Return | Meaning |
|---|---|
| `0` | the reply is on its way and the caller woken; the bytes are in its buffer once its `kos_call` returns, and may never be if it is cancelled or killed before that |
| `-KOS_EINVAL` | `len` above `KOS_EP_MSG_MAX`. Nothing is done: the call can still be answered |
| `-KOS_EFAULT` | `buf` not readable by the server for `len`. The caller is answered `-KOS_EFAULT` too |
| `-KOS_ESRCH` | no call of that address waits for this task: it was answered, timed out, was cancelled, was received by another task, or the number never was an address. Nothing is touched |

`ESRCH` is POSIX's answer for an identifier that names nobody, and it is the one answer for every
address that reaches no caller, `KOS_REPLY_NONE` included: the kernel cannot tell a number a server
made up from one whose caller has gone.

A caller whose OWN buffer cannot take the reply is answered `-KOS_EFAULT` and `kos_reply` answers 0: the
call is over, and nothing is wrong with the server. A far caller's buffer is refused on its own node, so
the server does not hear of it there either.

## `KOS_SYS_REPLY_RECV = 68`

    kos_reply_recv(kos_reply_t reply_to, void* buf, size_t reply_len, size_t recv_cap,
                   struct kos_recv* r) -> int
    kos_recv(void* buf, size_t recv_cap, struct kos_recv* r) -> int     // the same with nobody to answer

A `kos_reply` and the receive that follows it, under ONE kernel entry: one trap, one `IrqLock`, one
`sched::current()` and one buffer validate where the pair pays two of each. There is no other receive
system call: one entry serves a server loop, its first pass and a listener that answers nobody.

- `buf` is ONE buffer used IN PLACE: the reply goes out of it and the next request comes back
  into it. Safe for the reason `kos_call`'s in-place buffer is: the reply is fully copied into
  the caller before this body parks, so nothing in flight reads `buf` afterwards.
- A length above `KOS_EP_MSG_MAX` is refused `-KOS_EINVAL`, by the stub before the trap. Nothing is cut,
  and nothing is done.
- `reply_to == KOS_REPLY_NONE` is the first pass of a loop, or one after a message that asked for no
  answer: receive only.
- `r == NULL` is the reply alone, `kos_reply` (above): nothing is received.

**`struct kos_recv`**, 48 bytes in two halves:

    struct kos_recv {
        // IN
        kos_monotonic_t until;  //  0  the receive's deadline, KOS_NEVER for none
        kos_cap_t ep;           //  8  endpoint to receive on (CAP_WAIT)
        struct kos_event event; // 12  the bits accepted with the message, and their notification (CAP_WAIT)
        uint32_t rsv0;          // 20  0
        // OUT
        kos_reply_t reply_to;   // 24  the call to answer, or KOS_REPLY_NONE
        uint32_t badge;         // 32  the sender's badge
        uint32_t bits;          // 36  the accepted bits this call took
        uint32_t len;           // 40  the bytes received
        uint32_t message;       // 44  1 where a message came
    };

Every 64-bit field sits at a multiple of 8, so the layout is one on every target, RX's aligning to 4.

- **The kernel never writes the IN half.** A server fills it once, before its loop. An `event` with no
  bit accepts none, and its notification is not read.
- **The IN half is read once**, whole, at the entry. A thread that writes it while the receive waits
  changes nothing.
- **The OUT half is written whole at every return** but two: `-KOS_EINVAL`, and the `-KOS_EFAULT` of a
  struct the caller cannot read and write. So a server reads no field of an earlier pass. A message
  writes it as it is delivered, by the sender where the receiver was parked; a return with no message
  writes it as it leaves, `reply_to` `KOS_REPLY_NONE` and the rest 0 but for `bits`.
- The trap carries five words: the reply address in the first and the fifth, `buf`, both lengths in one
  word, and `r`.

**The endpoint has to be passed, and that is not redundant.** A reply address names the CALLER
and not the endpoint, so the receive half has no way to derive where to listen from it.

| Return | Meaning |
|---|---|
| `0` | a message, accepted bits, or both came: `r->message` and `r->bits` say which |
| `-KOS_EINVAL` | `r` misaligned, `r->rsv0` not 0, or a length above `KOS_EP_MSG_MAX`. Nothing is done |
| `-KOS_EFAULT` | the SERVER's own `r` or `buf` is out of its reach, at the entry or since |
| `-KOS_EBADF` / `-KOS_EACCES` | bad endpoint cap, or missing `CAP_WAIT`; the same for `r->event.notification` where `r->event.bits` is not zero. `-KOS_EBADF` also ends a parked receive once the last capability to wait on one of the two goes |
| `-KOS_EPERM` | above one kernel core, `r->event` accepts a line and the caller's core mask is not exactly the line's claim core (see **The notification** below); nothing has happened |
| `-KOS_EAGAIN` | `KOS_POLL`, and nothing to receive, or a client refused for its own buffer: the next one is for the next poll |
| `-KOS_ETIMEDOUT` | any other deadline, `r->until`, passed |
| `-KOS_ECANCELED` | the caller was cancelled before or during the park |

**`message` says whether a message came, and `len` does not.** A message of 0 bytes is a message: it has a
badge, and a call of 0 bytes waits for its answer.

**A MESSAGE AND NOTIFICATION BITS CAN COME BACK TOGETHER.** A bit raised after a message was handed to a
parked server and before that server runs is taken by the same return, so a server looks at `r->bits` and at
the message too.

**A bit that is not reported stays pending.** The kernel takes a bit only once it is written in `r->bits`.
An error reports none and takes none, so a killed server leaves its bits for the server after it. One error
gives way to a bit: a deadline that passed as an accepted bit was raised answers 0 with the bit. Where a
message came and the bits beside it cannot be written, the message is answered, `r->bits` reads 0 and the
bits stay.

**NO CLIENT ENDS A SERVER'S RECEIVE.** What goes wrong at a client is told to that client, and the receive goes
on:

| what the client did | the client reads | the server |
|---|---|---|
| gave up, or died, before the reply | what ended its call | receives; a server that has to know answers with `kos_reply` |
| its buffer cannot take the reply | `-KOS_EFAULT` | receives |
| its request, or its send, cannot be read, before the server came to receive | `-KOS_EFAULT` | takes the next one |
| the same, sent to a server that waits already | `-KOS_EFAULT` | waits on |
| it names the memory the server receives in | `-KOS_EFAULT` | takes the next one, or waits on |
| its map holds the server's memory read-only, where that binds the kernel too (PMSAv8) | waits for the server | takes the message under its own map |
| its far call lost its slot to a resynchronisation while it was landed | an empty answer | receives again |

So a server loop ends on any error, and `-KOS_ETIMEDOUT` is the only one a loop with a deadline of its own
goes on after. What stays the server's is its own memory: a `buf` it cannot read for `reply_len` or write
for `recv_cap` answers `-KOS_EFAULT`, the caller `reply_to` names is answered `-KOS_EFAULT` as `kos_reply`
does, and nothing is received.

A refused `r`, or an `event` whose notification the server cannot wait on, is answered before the reply half
runs, and the call stays open.

**CONSUMING A NOTIFICATION REARMS ITS LINE, and that is not bookkeeping.** The first-level ISR
masks the line, and only a `needs_rearm` flag set in thread context lets a later `kos_irq_ack`,
or the next accepting wait's own entry, lift that mask. So this call does both of the things
`kos_notify_wait` does around a line: on ENTRY it rearms every SIGNALLER CHAINED ON THAT
NOTIFICATION whose badge the accept mask covers, which is what keeps `kos_irq_ack` OPTIONAL, and on
consuming a bit it flags that signaller so a later ack can lift the mask early. Without the
second, a driver takes exactly ONE interrupt per line and then goes silent with no error on any
path.

**THE WAKE IS DEFERRED, and a green suite does not say whether it was.** `sched::wake` reaches
`resched_after_wake` and then `pick_and_seat`, and on arm64, rv64, x86_64, the LX6 and the sim
`arch_switch` swaps INLINE. A fused body that woke the answered caller eagerly would therefore
switch away BEFORE reaching its own park on those backends, the caller would find no receiver
parked, and its next call would take the slowpath. The reply half uses `wake_no_resched` and
hands the woken thread to the receive half's own deferred-wake bookkeeping, so the one
reschedule is the park's. **The park's reschedule has to be TOLD which thread**, because the
server goes BLOCKED and the switch that follows stores nothing and announces nothing: a caller
placeable only on a peer core is owed an ask that no later pass re-derives.
No bench stage counts it. `tests/unit/fusedwake` checks the hand-over on the host: the park's
pass is fed the highest woken thread, and a woken thread placeable only on a peer core is
announced there.

## The notification, and which waits admit one

An interrupt is delivered as ONE BIT of a NOTIFICATION OBJECT (`kickos/notify.h`) the serving
thread waits on. The object is first-class: nothing about it is an IRQ concept, and one with
no line attached is a complete notification.

- **The badge belongs to the CAPABILITY and is set at the copy.** `kos_notify_badge(src, bit,
  &out)` mints a second name for the same object carrying `bit` and the source's rights; the
  source must itself be UNBADGED, which is what makes an unbadged capability the unconfined
  name and a badged one reach its own bit and no other. It cannot be re-seated: a holder able
  to mint from its own badged copy reaches every bit and the confinement is vacuous. The badge
  is `CapEntry::badge`, stored as `bit + 1`, the field an endpoint capability keeps its own
  badge in (*The sender's badge* below).
- **A line is one signaller among others.** `kos_watch(KOS_WATCH_IRQ, KOS_IRQ_FIRED, irq_cap,
  notify_cap, 0, NULL)` attaches the line, copying that capability's badge INTO the binding, because ISR context may resolve
  no capability, walk no pool and allocate nothing. The capability needs `CAP_WAIT` beside
  `CAP_SIGNAL`: a line wakes the waiters at its own rate and ties their waits to one core, which a
  holder of a signal copy may not impose. No call detaches it: the
  attachment ends with the line, or once nobody can wait on the notification any more. The line is
  then masked, and a task that still holds it, a creator that restarts its driver for one, attaches it
  again or hands it on to the next. A pin keeps its trigger, and the edges since. The binding holds a reference on the
  object for as long, which is what makes its raw pointer sound. A holder of a
  `CAP_SIGNAL` copy calling `kos_notify` is another signaller, and it touches no controller.
- **Above one kernel core, a notification's lines share ONE claim core.** A line is routed to
  the core that claimed it, so the watch refuses `-KOS_EPERM` a line claimed on a core other than
  the one the object's attached lines were. A released line leaves the object's chain, so a
  re-claim elsewhere is a new binding that binds afresh. A thread handling a line does not
  migrate: the claim refuses `-KOS_EPERM` a claimer not pinned to the core it runs on, and the
  wait, the fused receive's wait over the object, `kos_irq_ack` and `kos_irq_discard` refuse
  `-KOS_EPERM` a caller whose OWN core mask is not exactly that claim core, a mask merely
  containing it included, even where its task's grant reaches it. The mask is never clamped or
  rewritten: the thread pins itself with `kos_thread_self` and `kos_thread_affinity`, or is
  spawned pinned.
- **The wait names its notification.** `kos_notify_wait(notify_cap, mask, until, &bits)` needs
  `KOS_CAP_WAIT` on the capability, and refuses `-KOS_EBADF` for one that names no notification and
  `-KOS_EACCES` for one without the right. A driver's lines are claimed by the task's CREATOR, which
  needs `KOS_AUTH_IRQ`, so the driver holds the line and the notification as capabilities it is given.
- **Several threads may wait on one notification.** A raised bit goes to ONE of them: the
  highest-priority thread whose mask accepts it, the first come among equals. That thread is woken
  with the bit in hand, and no other thread can take it. So wait only for your own bits: a thread
  that waits with a wide mask can take the bit that a driver call waits for in another thread. This is
  advice, the kernel does not check it.
- **A bit nobody waits for LATCHES IN THE OBJECT**, and the next wait that accepts it takes it. That
  is what keeps a doorbell rung before the server's first wait from being dropped.
- **A bit given to a thread that ends before it runs again goes back**: to the next waiter that
  accepts it, or to pending. So a server that dies loses no bit for the server after it.
- **The last capability to wait ends every wait.** Once the last one with `KOS_CAP_WAIT` is closed or
  narrowed, each thread parked on the notification answers `-KOS_EBADF`. A wait holds no reference of
  its own.
- **A raise onto a bit already pending answers 0.** The bit stays pending and carries no count, so
  the next wait takes it once for both raises.
- **A pending cancel answers `-KOS_ECANCELED` first**: a cancelled thread is owed that code from every
  later wait.
- **A `kos_notify_wait` under `KOS_POLL` with no bit of its mask pending answers
  `-KOS_EAGAIN`**; any other deadline already passed answers `-KOS_ETIMEDOUT`.
- **Which waits ACCEPT a notification**: `KOS_SYS_NOTIFY_WAIT`, for the bits its mask names, and
  `KOS_SYS_REPLY_RECV`, for the bits its `event` names. Nothing else. A bit set on a
  thread parked in a mutex, a plain word wait or a call's reply wait is NOT a wake: those parks
  have no result channel for it, and the bits are collected by the thread's next accepting wait.
- **`KOS_CAP_WAIT` says who may take a bit, and the mask which ones it takes now.** A holder of the
  right may accept any bit of the object. The mask is what this wait is willing to be woken for, and
  the BADGE on a signaller's capability is what confines a signaller to one bit.
- **A message and a notification are additive, not alternative.** `r->bits` is non-zero
  iff at least one accepted bit fired and was taken by this wait, and `r->message` says
  separately whether a message arrived.

The resulting server loop:

    struct kos_recv r = {};
    r.until = KOS_NEVER;
    r.ep = ep;
    r.event = my_lines;
    kos_reply_t client = KOS_REPLY_NONE;
    size_t answer = 0;
    while (true)
    {
        int const rc = kos_reply_recv(client, buf, answer, sizeof(buf), &r);
        if (rc != 0)
        {
            return rc;
        }
        if (r.bits != 0)
        {
            service_lines(r.bits);
        }
        client = r.reply_to;
        answer = 0;
        if (client != KOS_REPLY_NONE)
        {
            answer = serve(buf, r.len);
        }
    }

### The library of a server

`<kickos/sys/server.h>` is that loop's bookkeeping, for a program that serves a path of its composition. It is a
library over the calls above: a program may use them directly instead.

- `kos_server_open(&s, path)` finds the endpoint of `path`, with no deadline and no event.
- `kos_server_next(&s, msg, size)` answers `s.client` with `s.answer` bytes of `msg` and receives the next message into
  it. It returns with a message, with bits of `s.in.event`, or past `s.in.until`. `s.in.ep`, `s.in.until` and
  `s.in.event` are the program's to change between two turns, and they stay as it leaves them.
- **A refused receive ends the program**, with the errno as its status, and so does a path the task does not
  serve. A cancelled thread ends alone. That is the library's policy: a server that cannot receive has nothing left to do, and its composition
  says whether it starts again.
- The loop, the buffer, the format of the messages and the checks of a client's rights are the program's.
- `kos_request_deadline(at, max_ms, &until)` reads a deadline out of a request. It refuses one further out than
  the service allows, `KOS_NEVER` included, with `-KOS_EINVAL`, and one that has passed with `-KOS_ETIMEDOUT`.

`<kickos/sys/request.h>` has one form for the answers, for the service and for its clients: an `int32_t` result as a
system call has it, 0 or more, or a negative `-KOS_E*`, then the data. A service writes it with `kos_answer_put`, and a client
gets it from `kos_request_call`, which gives the error of the call itself in the same way. The bus
services answer so ([bus-service.md](bus-service.md)).

**WITNESSED AT ONE KERNEL CORE ONLY, and that is a coverage statement and not a caveat about
the mechanism.** Both arms that exercise the notification, the one whose bits are already
standing and the one that wakes a server parked in the wait, rest on one thread's progress
against another's and so carry `TAP_SKIP_ONE_CORE_ORDER()`. A multicore image therefore ships
this path with no multicore run behind it. What IS witnessed above one core is that the word
costs nothing there: the binding, the wait and the raise all compile and link on every preset,
and the rest of the IPC suite is green on four cores.

## What a message brings

- `badge` is the badge of the capability the sender sent or called through, and
  `KOS_BADGE_NONE` (0) for an unbadged one (*The sender's badge* below).
- A plain `kos_send` arrival delivers `reply_to == KOS_REPLY_NONE`.
- A `kos_call` arrival delivers the call's reply address, which the receiver answers with
  `kos_reply` or its next `kos_reply_recv`.

**Every receive takes calls.** A service made for plain sends that meets a call answers it with an error of
its own protocol, or with 0 bytes: dropped, it would leave the caller parked to its deadline and its
priority lent to the server. The console serves framed calls from every task's standard output and tells what
each caller may do by the rights its badge carries, one holding `write` alone (`console.md`, *The two
protocols a published console endpoint carries*).

## The sender's badge

A server tells its clients apart by the badge on the capability each one sends through, which
the party that handed the capability out chose.

- **`kos_endpoint_badge(src, badge, &out)`** (`KOS_SYS_ENDPOINT_BADGE`, `endpoint_badge` in
  `kernel/syscall/syscall_ipc.cc`) mints a copy of an endpoint capability carrying a 32-bit
  `badge`, with the source's `SIGNAL` and `TRANSFER` and no other right. The source must hold
  `SIGNAL` and `HANDOUT`, or the mint is `-KOS_EACCES`: only the endpoint's provider hands out a
  badge, and a badged copy, holding no `HANDOUT`, cannot mint itself another client's. `KOS_BADGE_NONE`
  (0) is refused with `-KOS_EINVAL`, being what an unbadged capability delivers.
- **The badge is stored at the width it is delivered at**, `CapEntry::badge`, and travels with
  every copy of the capability: a task's create copies a delegated grant's badge whole
  (`task_caps_give`, `kernel/syscall/syscall_thread.cc`).
- **Every delivery writes it into `kos_recv.badge`**: a send or a call meeting a parked
  receiver, a receive meeting a parked sender or caller (`Thread::ipc.badge`, which holds it while
  the sender is parked), the register fastpath, and a far call, whose ring slot carries it
  (`amp::Slot::badge`) into the record its receiver lands (`amp::Inbound::badge`). A reply
  carries none. A far badge is the sending kernel's word, which a node trusts and does not
  validate (`kernel/include/kickos/ampwindow.h`).
- **A badge names a client's reach and its rights** (`<kickos/sys/rights.h>`): the low
  `KOS_BADGE_SELECT_BITS` (16) are the chip selects a bus client may name, the next
  `KOS_BADGE_CLIENT_BITS` (8) its number among the clients of that path, and each bit above is one right
  over the service's protocol, `KOS_RIGHT_WRITE`, `READ`, `CONTROL`, `CONFIG` and `TRANSFER`. A
  service checks the right an op needs with `kos_badge_grants` before it acts on the op.
- The init mints each badge a composition declares (`bus-service.md`, *What a client may name*). The kernel badges every task's standard output with
  `KOS_RIGHT_WRITE` alone, the one badge it mints itself.

## A copy the boundary check cannot promise

Both buffer bound-checks run at the syscall boundary, once. The COPY happens later -- for a
receiver, arbitrarily later, because it parked in between -- and two things can refuse it
then. `access_copy` reaches every granule through its own `arch_aspace_acquire`, which takes
the access, read or write, and answers null for a page that is no longer mapped, for a leaf that
maps a device, and for a write to a leaf that does not grant the user write. So a sibling holding
`CAP_FRAME` + `CAP_ASPACE` can `KOS_SYS_FRAME_UNMAP` the page under a thread
parked in a receive, and the late copy is refused. And
`ep_copy` refuses a copy whose two ends are the same memory under one owner, the primitive
under it being the ascending-only `kmemcpy`; two threads of ONE task share a space, so one
static array is one address for both ends of a rendezvous, and that route needs no
capability at all.

**The end whose memory it is hears `-KOS_EFAULT`, and neither is a panic.** `ep_copy` says which of the two
could not be reached (`CopyRefused`):

- **The sender's or the caller's**: it alone is answered. A parked receiver has not left `recv_waiters`,
  the copy coming before the pop, and stays there. A receive that met it among the parked senders goes
  round again for the next one, the lock given up between two (`RECV_AGAIN`), so a queue of such clients
  holds the kernel no longer than one does. It looks at its deadline before each next one, so a receive lasts
  no longer than its deadline plus one refused client, and under `KOS_POLL` the first refused client ends it
  with `-KOS_EAGAIN`. The pairing at a console's serve, and on the endpoint a hand-over leaves, refuses one
  sender for each receiver that waits, in one hold of the lock, and each receiver meets the rest in its own
  receive.
- **The receiver's**, its buffer or the OUT half of its struct: it is woken with `-KOS_EFAULT` where it was
  parked. The message has nowhere to go, so its sender or caller is answered `-KOS_EFAULT` too, and one
  message at most is lost so. The senders behind it are not touched. The receiver was told no address, and
  nothing is kept for it.
- **Two ends that are the same memory** count as the client's: it named a buffer that is not its own to
  send from while the server waits in it.
- **In a reply**, the caller is answered `-KOS_EFAULT` whichever end it was, and the server hears of its
  own buffer alone.

**A refusal is not a no-op.** The copy stops at the first granule refused, so a prefix has
already landed: a buffer the kernel answers `EFAULT` about holds a head of the new bytes over
a tail of what it held, bounded by `KOS_EP_MSG_MAX`. A client whose buffer ends early leaves such a
prefix in the buffer of a server that waits on, where the next message is written over it: only the
first `r->len` bytes of a buffer say anything, and none where `r->message` is 0. As with a timed call's timeout (`KOS_SYS_CALL` above), the
promise is that no party is told a transfer succeeded over a buffer in that state, not that
the transaction was undone (`invariants.md`, `syscall-return-abi`).

The receive's own input words are outside this: the IN half of `struct kos_recv` is read
in one copy of 4-aligned words before anything is committed, so a refusal there is a plain
`-KOS_EFAULT` with nothing moved and nothing to unwind.

On a board that describes regions instead of translating, `access_copy` is a bare `kmemcpy`
and cannot fail -- the unmap route does not exist there, the frame syscalls being
`KICKOS_HAVE_ASPACE`-only. The overlap refusal is reachable on every board.

**Where a read-only region binds the kernel too (PMSAv8), the map loaded decides a store**
(`kstore_admitted`). A client that holds the server's buffer or struct read-only runs while the server is
parked, so a delivery there would be refused with nothing wrong at either end. The client parks on
`send_waiters` and every receiver parked on the endpoint is woken to receive again (`RECV_AGAIN`): the first
to run takes the message under its own map, and the others park again. All of them are woken because one that
stayed parked would not hear of the client if the first left without taking, killed or at its deadline. A call
lends to the highest of them. A client under `KOS_POLL` is answered `-KOS_EAGAIN` and the receivers stay
parked.

**Which is why `kernel/syscall/syscall_ipc_fast.cc` discards its `write_recv_out` answer.** That
file compiles under `KICKOS_ARCH_HAS_IPC_FASTPATH` alone, which the armv6m, armv7m, rxv3 and rv32imac
arch stanzas select in `arch/Kconfig` and no translating arch does, the two capability families being
exclusive. So `write_recv_out` there reduces to that `kmemcpy`, its store admitted ahead of the commit, and
cannot refuse.

## Priority donation

Without donation a high-priority client is served at the driver's static priority and any
medium thread preempts the transaction indefinitely (the classic inversion; the KickCAT
cyclic exchange is the named victim). The contract, all through `sched::set_prio` (the
sole effective-priority writer):

- **D1 -- donate on handoff.** At the fastpath handoff and the slowpath pop, the server's
  effective priority is raised to `max(server->prio, caller->prio)`. With `sched::wake`'s
  trailing `reschedule()` the CPU goes straight to the server.
- **D2 -- boost on enqueue.** A caller parking on `send_waiters` while the server is busy
  boosts `Endpoint::server` NOW (not at the next recv), so the driver does not serve a
  low-priority transaction at low priority while a high-priority caller queues. A server that
  itself waits, on a mutex or in a call of its own, passes the boost on to that mutex's holder or
  that call's server, along the whole chain (`pi_raise`). A receive that
  changes `Endpoint::server` recomputes both threads (`endpoint_recv_locked`): the callers still
  queued lend to the new server from there on, and the server before keeps nothing of theirs.
- **D3 -- revert by recompute, through ONE funnel.** On reply, and when a caller stops waiting, the kernel
  recomputes the priority of the thread that received the call (`thread_effective_prio`). It never restores
  the base priority. When another thread of the task answers, that one keeps its own priority; the receiver's
  new one counts at once wherever it runs, and passes on along the same chain
  (`pi_settle`), as a change of a caller's own priority by `kos_thread_set_priority` does. `mutex_unlock`'s revert is rebased onto the SAME funnel -- two live
  recomputes would let a driver that unlocks a mutex mid-transaction deflate below its call
  donation.
- **D4 -- the return handoff.** `kos_reply` deflates (D3) then wakes the caller; the caller
  is `>=` the server's recomputed priority whenever it donated, so the switch back is
  immediate. Symmetric with D1.

A donation that is never reverted changes no return code, so the revert is invisible to
any arm that only reads results: dropping the `sched::set_prio` in `thread_abort_park`
leaves the whole timed-call family green. What holds it is a scheduling ORDER --
`call_timeout_revert` in `user/apps/common/selftest/main.cc` runs a medium-priority
spoiler against a boosted server and requires it to run between the expiry and the
server's next log entry. It is the only arm that fails when that line goes.

**The single funnel (`thread_effective_prio(t)`).**

    effective(t) = max( t->base_prio,
                        highest waiter across t's held mutexes,               // PI mutex term
                        prio of each caller waiting for a reply from t,
                        highest parked CALL_SEND_WAIT caller on each endpoint
                          where ep->server == t )

Neither term scans the handle table. The callers waiting for a reply come from
`Thread::reply_waiters`, one entry per call `t` keeps unanswered, and the endpoint-server term from the chain
through `Endpoint::next_served` -- both O(donors) rather than O(table), and
`thread_effective_prio` may not walk a table: a task's is shared by all its threads and says
nothing of which one serves. Nothing here scans an object
pool either: the
same cheap-scan philosophy as the mutex held-list walk. `Endpoint::server` is a raw
`Thread*` set at every recv and CLEARED when the server's task drops a `WAIT` cap on the endpoint,
when no `WAIT` cap is left, and when the server ends (waker-cleared discipline, like every wait
edge).

## A FAR call -- the receiver is in another kernel

Present only where `KICKOS_AMP_NODE`, and reached through the SAME `kos_call` /
`kos_send`: locality never reaches the API. What decides it is the endpoint object, whose
`far_node` (biased by one, so 0 is local) and `far_port` are the whole answer and
have no flag beside them to disagree with. `endpoint_is_far` folds to a constant
`false` below the AMP posture, so every arm below compiles out there.

**Where a far endpoint comes from.** The PARTITION states it: `CONFIG_KICKOS_AMP_PORTS` names
every crossing once for the whole partition, and the kernel seats this node's derived set into
root before root's first instruction. An entry's position in that
list is its capability handle, `KOS_CAP_FIRST_DYNAMIC + i`, and `<kickos/amp.h>` is how an app
spells it: `kos_amp_port(node, port)` answers the handle, or `KOS_CAP_NONE` for a crossing the
partition does not name. No syscall is involved and nothing is minted at run time.

**All the nodes of a partition are built from one version of KickOS.** The shared window's layout, and
the words its slots carry, belong to that version. They hold no version number, and at run time no node
checks another's.

**The window is cached or uncached for the whole partition, and the chip file decides.** Where the nodes'
cores are not coherent, every node maps all of it non-cacheable, the kernels' part and the tasks'
share (`docs/reference/porting.md`, *Data-cache maintenance*). `KOS_AMP_SHARE_UNCACHED` and the two flag macros of
`<kickos/amp.h>` say which to a program. Between nodes the window carries plain loads, stores and
fences: no compare-and-swap and no atomic addition, in the kernel or in a task.

**A node that serves must not return from `main`.** Root returning ends that node's kernel
(`<kickos/sys/init.h>`). The other nodes run on, and every call to it fails with `-KOS_EPIPE` until
the chip resets (*A node that stops* below). A node that only calls may return as any app does.

**Which capability a node gets is its own reading of the same entry.** An entry naming this node
is a LOCAL endpoint carrying `CAP_WAIT | CAP_SIGNAL`, with the port bound to it, so a call
arriving on that port reaches a thread parked in an ordinary receive. An entry naming another
node is a FAR endpoint carrying `CAP_SIGNAL` and no `CAP_WAIT`, which is what refuses it at that
receive's resolve with no branch of `endpoint_recv_locked` having to learn about locality. Each
seated entry also carries `CAP_TRANSFER`, so root, the init, delegates it to the task a
composition's crossing names (`../design-m10-composition.md`, *Names*), narrowed to WAIT for its
server and SIGNAL for a user.

**A pooled slot keeps its last occupant's fields**, so a far endpoint that is closed would
leave its route standing for whatever local endpoint lands on that slot next. Both fields
are reset through the ONE slot claim in `kernel/syscall/syscall_ipc.cc` that every endpoint
allocation goes through, which resets the whole aggregate; each caller then applies only the
mode fields it owns. There is deliberately no per-caller list of fields to forget, a list
being incomplete the moment a field is added.

**Placement is load-bearing.** In `rendezvous_once`, which a send and a call share, the
locality decision is taken immediately after the capability resolve and AHEAD of the
dead-for-good test. A far endpoint carries no local receiver: its capability is minted with
neither `CAP_WAIT` nor `KOS_CAP_HANDOUT`, and that test taken first would answer
`-KOS_ECONNREFUSED` to every far send and every far call. **A far send is a rendezvous, as a far
call is (ruled 2026-11-25)**: a passed deadline answers before anything is published, `KOS_POLL`
`-KOS_EAGAIN` and any other `-KOS_ETIMEDOUT`, so a far send under `KOS_POLL` is always refused
`-KOS_EAGAIN` while that node runs, a cross-node rendezvous being one that cannot complete without waiting; a thread
that must not wait on another node hands the send to a thread of its own. Past that, the
endpoint's port's lane of the peer ring is read before anything is published: a full one parks
the caller until a slot of it frees (below). Both then go through one path, `far_rendezvous`:
publish, and park `WAIT_EP_FAR_REPLY` until the serving node answers. `far_publish` answers
`-KOS_EFAULT` for a buffer it cannot read, and maps the window's refusals: `-KOS_EPIPE` for a far
index this node cannot believe, and `-KOS_EINVAL`.

**The reply token.** `amp::ReplyTag` is two words carried across the shared window and
handed straight back to the taker; nothing in `kernel/amp/ampwindow.cc` spends either,
which is the whole of why an unvalidated one may cross.

The two words are the halves of the caller's own `call_id` (`amp::reply_tag`), the number a local
server would hold as its reply address:

- `tag.thread` -- the low half: the caller's pool slot, and the low bits of its count of calls.
- `tag.seq` -- the high half of that count, but for its top bit.
- `amp::REPLY_SEND` -- that top bit: the route of a SEND. It is the calling node's own writing, read
  by the serving node's landing alone, which then discloses no reply address and answers the record
  with the count its receiver took. A malformed peer flipping it costs its own caller alone: a call
  read as a send is answered a count and no bytes, a send read as a call hands its receiver a reply
  whose answer reaches a sender that copies nothing.

`endpoint_send` and `endpoint_call` both decide the next `call_id`, build the tag from it, the send
marking it `REPLY_SEND`, publish, and COMMIT the number only once the publication is taken, so
a refused request, and one still waiting for a slot, leaves the caller exactly as it found it.

**The answer to a far send is the smallest one the call's reply path already carries**: an
empty-payload `PORT_REPLY` whose length word is the count the receiver took (`amp::send` with a
null payload publishes the length alone), `KOS_BADGE_NONE` in its badge word, published by the
receiver's landing (`far_call_land`) through the same `amp::inbound_reply` every far answer
takes, so the record, the slot's release and a refused publication's deferral are the call's.
The sender seats its own length as the most an answer may claim (`call_rx_cap`), takes the
count as its result, and gives the reply slot back WITHOUT copying (`rendezvous`): its buffer
was validated readable only. A landing whose copy or OUT write is refused answers
`REPLY_FAULTED`, `-KOS_EFAULT`, as a local send whose copy is refused; a receiver killed before its
landing answers zero, no byte having been taken; a send whose port's endpoint is dead for good is
answered `REPLY_REFUSED`, `-KOS_ECONNREFUSED`; a send whose sender gives up is withdrawn exactly
as a call is. **A withdrawal does not undo a take.** It reaches the serving node at its next
doorbell, receive or take, so a send a receiver there took first stays taken: its sender reads
`-KOS_ETIMEDOUT`, or `-KOS_ECANCELED`, for bytes that crossed, as a local caller whose request a
server took reads `-KOS_ETIMEDOUT`.

**Delivering it (`endpoint_far_reply_deliver`).** The window's `PORT_REPLY` route runs it
from inside the doorbell service body, so this core's interrupts are masked and that mask
is the exclusion; no `IrqLock` is taken. Any failed clause counts
`KOS_AMP_COUNT_REPLY_DROP` and the service releases the reply's slot itself, nobody landing it:

- **The slot is in range.** A node whose `ThreadPool` is zeroed has `next == 0` and refuses every tag
  here, which is what makes the same call inert on a peer that runs no kernel of its own.
- **The tag is exactly that thread's `call_id`**, `REPLY_SEND` left out: a late answer names a
  call its caller has left, whoever holds the slot by now.
- **The thread waits for an answer of the node whose RING the reply arrived on**
  (`WAIT_EP_FAR_REPLY`, `ipc.far_node`). A caller parked in a LOCAL call is refused here, and
  without the node test node 2 could complete a call node 0 made to node 1.

On success NOTHING IS COPIED: the caller is handed the reply's slot as a hold
(`Thread::far_hold`), the length clamped into `call_rx_cap` as its `wait_result`, or the errno
the reply's badge word stands for (below), then
`call_state = CALL_NONE`, `clear_wait_edge()` and `sched::wake`. The slot is TAKEN AND NOT
RELEASED. The caller snapshots the reply in its own `kos_call` (`far_reply_land`), out of the slot it
holds, with interrupts open, checks the hold before and after that snapshot, and copies from the
private snapshot to its buffer. It releases the slot under the lock afterwards. A refused copy is not
asserted: it answers that call `-KOS_EFAULT`, and the slot is released all the same. That landing
runs on every return of the call, and a caller that never returns into it, a killed one's exit and every
`exit_current`, gives the hold back in `cap_teardown`. A resynchronisation invalidates the hold
before it frees the slot; a caller that lost its hold receives `-KOS_EPIPE` and does not copy a
later reply's bytes. The peer may still overwrite a live held slot outside the protocol.

**The reply ring is reclaimed as the call ring is**, by a released mask with the tail advanced over
the leading released run, so callers may land OUT OF ORDER while reclamation stays in order. A
starved caller holding the oldest slot delays the tail and nothing else: the serving node reads
that tail in its admission test and answers RESERVE to further calls from this node until the
caller runs, which is bounded by `KOS_AMP_RING_SLOTS` (4) replies. The credit raise the admission test
depends on is owed by every ADVANCE of the tail, a release, a dropped slot or a
resynchronisation, and never by the take, which moves nothing.

**The register fastpath is what the landing relies on, twice.** A far endpoint falls through it to
`endpoint_call`, whose far arm parks the caller WITH a continuation to land in; and the fastpath's
own park, which has none, parks only a local caller, so the last clause refuses any far reply naming
it.

**The park.** `WAIT_EP_FAR_REPLY`, no `wait_obj`, queue-less on no list at all, `ipc.far_node`,
`ipc.far_lane` and `ipc.far_at` naming the slot its call took. Nothing pins the far `Endpoint`: a
console publish may drop a far standard output while a writer waits for its answer.
`thread_abort_park` unwinds it with no donor list to unlink and no server to deflate, withdraws
the call (the serving-side step 2 below). A reply still in flight is refused by the cleared wait
until the caller's next call, and by that call's own number from then on.

**A call ring is split into one lane per port of its receiving node, and each port fills its own
lane alone.** The ports are those the partition names the receiving node (`amp::call_ports`); each
owns an equal run of `amp::lane_slots` slots, the largest power of two that fits
`KOS_AMP_RING_SLOTS` once per port, with a head and a tail of its own, and the build refuses a node
serving more ports than the ring has slots. At 4 slots, one port owns 4, two ports own 2 each, and
three or four own 1 each. A node serving no port has no call lane. Reclamation
stays in order WITHIN a lane, so a port whose receiver holds every slot of its lane, sends held
for a task that never receives or calls a slow server has not answered, stops that port alone:
every other port to the same node publishes into its own lane. A send or call to a port whose lane
is full waits for a slot of that lane. A slot published on a lane its port does not own is dropped
and counted as a `PORT` refusal. The reply ring stays one lane of every slot.

**Back-pressure acts in BOTH directions, and toward the caller it is a wait, as it is locally.** A
local caller parks on `send_waiters` until a receiver takes its request; a far caller whose port's
lane is full parks until a slot of it frees (`WAIT_EP_FAR_SEND`, queue-less on no list,
`ipc.far_node` and `ipc.far_lane` naming the lane and no `wait_obj`: nothing pins the far
`Endpoint` while it waits,
and the woken caller resolves its capability again), then publishes again, with nothing published
and no call id committed while it waits. A deadline bounds that wait: one already passed
answers before the lane is read, as a local call does, `KOS_POLL` `-KOS_EAGAIN` and any other
`-KOS_ETIMEDOUT`, and one that passes during the wait `-KOS_ETIMEDOUT`. A far send waits the same
way. With no deadline the wait lasts for as long as the lane stays full.
Every release of a call slot that moves its lane's tail rings the node that published it, once per
service pass or answer however many slots it gives back, and that node's doorbell service wakes,
for each lane whose tail moved, no more of that lane's waiters than the slots given back and still
free, the highest priority first and in park order among equals (`endpoint_far_send_wake`); a
doorbell that moved no waited lane's tail scans no thread. A lane whose ring this node cannot
believe wakes every one of its waiters in one pass over the threads. A woken sender that leaves without
publishing, refused, cancelled or killed, hands its slot to the next waiter
(`endpoint_far_send_relay`). No timer and no count bound the retry: a woken sender that finds the
slot taken again waits for the next release. A cancel, a kill or a deadline unwinds the wait with
nothing to give back. The rest of the window's refusals map to `-KOS_EPIPE` (a far index this node
cannot believe) and `-KOS_EINVAL`.

**Back-pressure also exists on the RECEIVING side, and it is not an errno and not a loss.**  A
serving node admits a call only where the reply ring toward that sender has room for one more
reply than it already owes that sender. A peer that has not
drained its replies therefore has its calls left UNREAD rather than taken and answered into a
ring with no slot: nothing is published, the consumer's cursor does not move, and the call is
taken by the service pass THE PEER'S OWN DRAIN RAISES. That raise is what makes the refusal a
delay rather than a strand: a take that advances a reply ring's tail rings the node whose answers
that slot belonged to, because a credit return is not a publication anybody rescans. The caller sees only the latency; the refusal is
the serving node's own, the take's `amp::Verdict::RESERVE`, counted in
`KOS_AMP_COUNT_REPLY_RESERVE` apart from the producer-side `KOS_AMP_COUNT_SEND_REFUSED` so that a take declined
and a publication refused are never read as one number.

**AND WHAT IT OWES IS NOT DERIVED FROM THE HELD RUN ALONE.** A CALL-ring resynchronisation sets
`taken = tail = head` with the released mask clear, so a run of length zero can still owe a reply
slot: the record the clause left pending (`amp::Inbound::PENDING_GONE`) is counted beside the run
rather than out of it. The masked slot cannot say which is which -- an abandoned record and a
later wrap's call share one -- so the record carries the fact. Counting the run alone admits one
call too many per such record, and the answer to each of those is a publication the reply ring
then refuses, which is how a GENERIC malformed peer reaches the full-ring state above rather than
only a targeted one. `PENDING_GONE` also decides that such a record's slot is never spent as a
release again: `release_call` masks its index against the run that stands NOW, so releasing it
would hand the peer back a slot this node is still being served on.

**AN ANSWER THE REPLY RING REFUSES ANYWAY LOSES ITS BYTES AND NOT AT ONCE ITS CALLER**, and the two
halves of that are separate mechanisms. It is reachable only where a peer regressed a tail under a
reservation it had already granted. The BYTES are gone: the reply address was spent to reach the
publication, so nothing holds what would remake them, and `KOS_AMP_COUNT_REPLY_UNSENT` counts one,
readable from userspace as `kos_amp_count(node, KOS_AMP_COUNT_REPLY_UNSENT, &out)`. That count is
the only signal outside the kernel that an answer was lost, which is why the counter and its read
land together: the exceptional loss would otherwise be invisible exactly where it would be
diagnosed.
The OBLIGATION is not: the record is left pending with its call slot still held, and a later
service pass publishes an empty `PORT_REPLY` carrying its tag, or the refusal where that was the
answer, once that ring is believable again
(`amp::inbound_reply` defers, `amp::node_service` discharges, between the reply drain and the call
drain). **THE SLOT IS HELD BACK ON PURPOSE, AND THAT COSTS A BOUNDED DELAY OF THE RUN BEHIND IT
RATHER THAN A DEAD CALL RING**: what it buys is that no later call lands on a slot whose caller is
still owed an answer, which releasing it at the refusal gave up.

**AND THE OBLIGATION CARRIES A BOUND OF ITS OWN, `amp::DEFER_PASSES` (4) SERVICE PASSES, BECAUSE THE
PRODUCER'S STRIKE BOUND CANNOT REACH THE STATE THAT NEEDS ONE.** An EXACTLY FULL reply ring is an
outstanding count of `KOS_AMP_RING_SLOTS`, which is what a well-formed consumer presents while it
has read nothing, so `tail_believed` believes it and no strike accrues -- deliberately, since
resynchronising a legitimately full ring would destroy a slow peer's unread answers, which is data
loss where there was none. A node holding an answer for such a ring owns neither index and can
publish nothing, so an unbounded obligation there is the whole held run behind it pinned for the
life of the image, every later call meeting a masked slot the standing record refuses, and
`KOS_AMP_COUNT_SEND_REFUSED` climbing once per doorbell any other peer raises. At the bound the call slot goes
back and the record dies UNANSWERED: no far index is written, the peer's own unread answers stand,
and what is given up is this answer's wire refusal alone -- which is the state that held before
the slot was ever held back. **The bound is PER RECORD**, so a peer that drains at the last pass
keeps every obligation behind the one that expired, and the run is back within
`RING_SLOTS * DEFER_PASSES` passes at worst, 16. A pass is any doorbell this node takes: on a
partition wider than two nodes an unrelated peer's traffic spends the budget too, which is the
price of measuring in passes rather than in a time this path has no clock for.

**AND THE PAYLOAD IS DELIBERATELY NOT RETAINED.** A staging buffer per record would make the kernel
the keeper of an answer's staleness, which is the workload's property and nobody else's; an empty reply carries no such policy, saying "no answer", which is
as true a tick later as it was at the refusal. And in the case that motivates the retry at all, a
peer that regressed or restarted that tail, the caller the payload would be delivered to may no
longer exist, and the tag then resolves to nothing at the far end.
The obligation-only shape is correct in both sub-cases and costs one byte per record.

**THE PRODUCER HAS THE SAME STRIKE BOUND THE CONSUMER HAS, AND IT IS THE REPLY RING'S ALONE.** A
far tail whose outstanding count exceeds the ring's depth cannot come from a well-formed consumer
at all: that tail only advances, and this node publishes nothing past `KOS_AMP_RING_SLOTS` beyond
the tail it last read. After `amp::DEPTH_STRIKES` (4) consecutive such readings on one reply ring the
index THIS NODE OWNS is resynchronised to the far tail, the publication that reached the bound is
taken rather than refused once more, and `KOS_AMP_COUNT_TAIL_RESET` counts one
(`KOS_AMP_COUNT_TAIL_RESET`, the producer's counterpart of `KOS_AMP_COUNT_DEPTH_RESET`). What it abandons is
this node's own answers the peer's regression had already declared it would not read, and the far
index it adopts is still spent modulo the ring's depth alone. Both readers of that tail run it: the
publication in `amp::send` and the admission test in `take_call`, the second being what makes the
recovery reachable on a node whose every take is refused and which therefore has nothing of its own
to publish. It introduces nothing on the wire: the strike count is this node's private state, so no
epoch and no second index sits beside the ring's own release point.

**THE CALL RING HAS NO SUCH BOUND, AND THAT ASYMMETRY IS THE ARGUMENT AND NOT AN OMISSION.** A
refused CALL is answered to an application that can act on it, so a call ring this node has stopped
believing costs no caller its answer, only its own sends. Discarding an outstanding call would
strand a caller already parked on that publication, and nothing on this node could then answer it.
The recovery a regressed call-ring tail needs is a coordinated restart, which is a mechanism this
layer does not have.

**A REPLY CARRIES WHY IT IS NO ANSWER, AND A ZERO-LENGTH ANSWER CARRIES NOTHING.**
A reply's `amp::Slot::badge` word is `KOS_BADGE_NONE` for an answer, or one of these, which the
caller reads as the errno the local rendezvous answers for the same cause:

| word | cause on the serving node | the caller reads |
|---|---|---|
| `amp::REPLY_REFUSED` | the port is bound to nothing, or its endpoint is dead for good, now or while the request was held | `-KOS_ECONNREFUSED` |
| `amp::REPLY_FAULTED` | a copy was refused: the receiver's landing of the request, or the server's reply buffer read by `kos_reply` | `-KOS_EFAULT` |

Every other word reads as an answer. A deferred answer keeps its word (`amp::Inbound::word`). A
zero-length answer is still a genuine empty answer, a call its receiver died holding, a caller
whose route a resynchronisation stopped believing, or a deferred answer whose bytes were lost, and
a caller cannot tell those apart.

*Why the reason rides the badge word and not the tag.* The whole of why an unvalidated tag may cross
is that the serving node spends neither field and hands both back exactly as they arrived; writing
one would make the SERVING node an author of the CALLING node's own route word. The badge word of a reply
was always the serving node's own writing, and the calling node spends it through one comparison: a
malformed peer can forge a refusal there as it can forge an empty answer, which costs its own caller
nothing more.

*Where the other distinctions live.* At the node that caused them, as a count: the
resynchronisation's answers and the deferred ones each count `KOS_AMP_COUNT_REPLY_UNSENT`
(read with `kos_amp_count`), where a call refused past its take counts
nothing of the kind, and the producer's recovery counts `KOS_AMP_COUNT_TAIL_RESET`.

*And the thread whose own buffer refused a copy is told on its own node.* A far reply's landing
(`far_reply_land`) runs in the caller's own `kos_call` and answers a refused `kaccess_to_user` as
that call's `-KOS_EFAULT`; a far request's receiver is answered the same way by its landing
(`far_call_land`) in its own `kos_reply_recv`, a refused payload copy and a refused
`write_recv_out` alike. Only the OTHER end, the far caller or sender, learns of it through the
wire, as `REPLY_FAULTED`.

*The count is held apart from `KOS_AMP_COUNT_REPLY_UNSENT`, and holding it apart is the point of both.*
`KOS_AMP_COUNT_DELIVER_FAULT` counts an arrival this node could not put
into a local thread's buffer, once per arrival however many of its copies were refused. Folding it
into `KOS_AMP_COUNT_REPLY_UNSENT` was refused: a non-zero row there must keep naming a malformed or regressed
PEER, where a refused copy is this node's own buffer fault on a message that arrived intact.
`KOS_AMP_COUNT_REPLY_DROP` is not its home either, that count naming a reply the tag validation turned away,
which is a reply that reached no caller at all -- where this one resolved a live parked caller, woke
it, and could not fill its buffer.

**AND A RESYNCHRONISATION ANSWERS THE CALLERS IT ABANDONS.** The depth clause on a CALL ring
abandons a sender's whole held run at once, which is what makes it memory-safe (`amp::Inbound`'s
generation), and every live record in that run names a far caller parked on an answer. Each is
published an empty `PORT_REPLY` carrying its own tag before its record dies, read out of the record
while it can still be named; each counts `KOS_AMP_COUNT_REPLY_UNSENT`. A server that still keeps the address of such a call finds
its record dead: its reply is `-KOS_ESRCH`, and reaches no call that took the slot since. A publication refused there defers exactly as
`amp::inbound_reply`'s does.

**Donation does not cross.** There is no thread on the far side to raise and no seam by
which this node's priority reaches a peer's scheduler, so D1 and D2 have no far arm and D3
has nothing to recompute. This is stated and not solved, and it is deliberately NOT an
errno: refusing a far call because it cannot donate would be locality reaching the API,
which the first paragraph of this section rules out. The sharper half is that the two priority scales are
unrelated number lines, so meeting a deadline across nodes is a system-integration act
across two configurations and neither kernel can check the result.

**The CALLING node keeps nothing but the wait.** Its whole route is the tag, and the caller is on no
`reply_waiters` list on this side; what makes the delivery one-shot is the wake, which ends the wait
every clause above asks for. **The SERVING node's receiver holds an ordinary reply address**, with
`REPLY_FAR` in its low byte, that names the call's record (`amp::inbound_take`) and carries the
record's own count of deaths, moved on by every answer, withdrawal and resynchronisation. The record
remembers which thread took it, and any thread of that one's task may answer it
(`amp::inbound_of`): a thread of another task, or a number naming a dead record, reads `-KOS_ESRCH`. The index in the number is the record's among this
node's own, so no number names another node's.

**A server that never answers a far call keeps a record of the shared window in use.** The record is
the call's slot in its port's lane, and the caller giving up does not free it: only an answer, the
server's death or a resynchronisation does. With as many such calls as the lane has slots, that port
takes no further send or call from that node until one of them is answered. So a server of a far port
answers every call it takes, one whose caller may have gone included. The serving node does not learn
that a caller whose call it took gave up: that reply answers 0, and the calling node drops it.

**A node that stops.** A node whose kernel ends says so to every peer: a kernel panic, a fault the
kernel does not survive, an ordered shutdown, and a reset that did not take. A peer then, in its
next doorbell service:

- lands every reply the stopped node published before its notice, and gives it to its caller;
- ends every other call and send parked on that node with `-KOS_EPIPE`, deadline or not: one that waits
  for an answer, and one that waits for a slot of the ring;
- refuses every later call and send to it with `-KOS_EPIPE`, `KOS_POLL` included;
- drops the calls of the stopped node that no receiver has taken: nobody is left to take the answer. One a
  receiver has taken is that receiver's to answer, and its reply answers 0;
- keeps the sends of the stopped node that no receiver has taken. A later receive takes them, in their
  order: a last print line or a last sensor value is still of use, and its bytes are in the window, not in
  the dead node's memory. A send its sender had withdrawn before the stop is not delivered. Where the
  endpoint dies first, the send goes with it. A blocked send between two threads of one node still dies
  with its sender;
- raises the bit of each task that watches that node (*Watching a node* below);
- prints `KickOS: node <n> stopped` on its kernel's console, once (`console.md`, *An AMP node's console*).

`-KOS_EPIPE` does not say whether the stopped node had taken the request. Nothing else changes for the
peer, and only a chip reset brings the node back.

The notice is one word, `amp::NODE_STOPPED`, in the head line of the reply ring from the stopped node to
each peer (`amp::stop_tell`), and then a doorbell. It takes no ring slot, so a full ring does not hold it
back. It stays there, so a peer that was masked or had not booted finds it at its next service or in
`amp::window_init`. The stopping node writes it with its interrupts masked for good, takes no lock and
waits for nothing. The peer reads the word before it drains the replies. A chip that stops another node
itself, as the ESP32-C6's HP node does, calls `kickos_amp_node_stopped` instead (`arch.h`). The same rules
hold: the window is in the HP SRAM, which the stop leaves as it was, and a slot counts only once the head
index past it is written, so a node stopped in the middle of a publication has published nothing.

**A node that was never loaded.** Node 0 looks for the image of every other node before it starts any of them.
One whose slice holds none is not started, and counts as stopped from the start, on every node: each call and
send to it answers `-KOS_EPIPE` at once, and a task that watches it is told as its watch starts. Node 0 prints
`KickOS: node <n> has no image, its core stays off`, once, and nobody prints that it stopped. The chip says so
with `kickos_amp_node_absent` (`porting.md`, *Starting the other nodes*), whose notice, `amp::NODE_ABSENT`,
is the same word as above with another value.

An answer to a stopped node, a refusal or the count of a send, is written while its reply ring has room,
and nobody reads it. Past that it is dropped, so the call slot always comes back and every send left in
the ring is taken in.

Three limits:

- A node that hangs without a panic says nothing. A deadline on the call, or a watchdog, is the answer.
- A task that waits on a word of the partition's shared memory is not told, unless it watches the node.
- Every node can write the whole window. A kernel gone wild can so write another node's notice, and that
  node is then refused for good by the peer that reads it. Any value but the notice's own is ignored.

**Watching a node.** A task names the node in its composition, and the bit comes through the one wait beside
everything else it watches:

```yaml
watches: [/amp/node1]
```

```c
struct kos_event gone;
kos_find_event("/amp/node1", &gone);
kos_event_wait(gone, KOS_NEVER, NULL);
```

The bit is raised once, in the same doorbell service that ends the calls parked on that node. Where the node
stopped before the task started, or before a restart of it, the bit is there at its first wait. The task needs
no port of the node. `kos_task_status` answers `-KOS_ENOTSUP` for this entry, which is no task.

In the kernel it is a watch of kind `KOS_WATCH_NODE` (`kos_watch`), its source the node's index. It asks no
authority: it tells what the console prints, and only on a notification the caller may already signal. It is
kept in the notification (`Notification::node_bits`) and ends with it. A capability arms and disarms its own bit
alone, so a task given a badged signal on another one's notification cannot take its watch away. `-KOS_ENOENT` is a
node the partition does not have, or a build that is no AMP node, `-KOS_EINVAL` this node itself, and
`-KOS_ENOTSUP` a partition whose nodes share one image: the others run no kernel, and none would tell.

**The serving side (`endpoint_far_call_deliver`, `kernel/syscall/syscall_ipc.cc`).** The doorbell
service takes one CALL and HOLDS its ring slot: that slot IS this node's record of the far caller
until the reply is published, which is what bounds outstanding inbound calls from one peer at
`KOS_AMP_RING_SLOTS`. **The reply slot is reserved UP FRONT**: the
take is admitted only where the reply ring toward that sender has room for the answer, and the
answer consumes that reserve whether the receiver SERVED the call or the take was refused past it
-- an empty reply is a reply. So a caller waiting for a slot and `RESERVE` at the taker are the two
ends of ONE bound and not two unrelated refusals: the caller meets a full lane toward the serving
node, and the taker declines because the reply ring back toward that caller is full. Then,
in order:

1. the port's bound endpoint is resolved BY INDEX (`amp::port_endpoint`), the bind itself holding
   a second endpoint reference so the slot cannot be freed under a `g_port_ep1` entry that still
   names it. A port bound to nothing, or an endpoint dead for good, refuses here. No call is taken
   before the serving node has bound its ports at boot (`amp::calls_open`): one published earlier
   stays unread in its lane, its caller parked as on a busy server, so a port bound to nothing is
   never one whose node is still booting.
2. a send or a call finding no receiver parked is held, as a local one waits for a receiver: its
   record is seated and keeps the slot (`endpoint_far_hold`), the endpoint's next receive takes
   the oldest held one without parking and lands it as below, a call as a call and a send as a
   send, and the drop that leaves the endpoint dead for good refuses and gives back every one held
   for it (`endpoint_far_held_refuse`, `amp::inbound_refuse`), after which a send or call to that
   port is refused on the spot. While a `CAP_WAIT` or `KOS_CAP_HANDOUT` holder remains, a server
   that died and may be restarted included, a held request waits under its sender's deadline.
   On a composed node the init keeps the `CAP_WAIT` copy the kernel seats for a port only until
   the port's server runs. It then drops `CAP_WAIT` from that copy, keeping `KOS_CAP_HANDOUT`
   while the server has a restart left, and drops `KOS_CAP_HANDOUT` too once none is left, so the
   port is then dead for good.
   A held call whose caller leaves (deadline, cancel, kill) is withdrawn, as a local caller
   leaving `send_waiters` withdraws its request: the caller's park unwind marks its still
   outstanding slot (`amp::call_withdraw`, `amp::Slot::withdrawn`) and rings the serving node,
   whose doorbell (`endpoint_far_held_withdrawn`), next receive or take gives the slot back
   unanswered. A call already handed to a receiver stays taken, as a local one does.
   A call is never taken onto a slot whose record still stands (a resynchronisation's
   `PENDING_GONE`): it is left unread until that record dies, holding up that port's lane alone
   (`amp::Verdict::STANDING`), so a hold cannot fail for want of a record and a served port is
   never refused for it. "Served" is the local send's own test, `endpoint_servable`.
   A full lane makes the sender wait for a slot, so a busy receiver, or one not receiving yet,
   loses nothing; a port whose serving task never receives holds the sends and calls made to it,
   and its lane's slots, for good, and no other port's.
3. a record is seated for the held slot (`amp::inbound_seat`) BEFORE any receiver is popped, so a
   seat that fails refuses the call on the spot and leaves the receiver parked. Every popped
   receiver's call is therefore a record.
4. `wq_pop_highest(e->recv_waiters)` takes the receiver, which carries the record on its TCB
   (`Thread::far_hold`) and is woken with the payload length truncated to its `ipc.len`, as any
   datagram is. **NOTHING IS COPIED IN THE SERVICE**: the doorbell body runs with this core's
   interrupts masked, and at `KOS_EP_MSG_MAX` one copy is the ISR-latency cost M8's P6 priced.
   Once popped the receiver is COMPLETED whatever follows: it is off its queue, so an early return
   would park it on nothing.

**The receiver lands the call in its own `kos_reply_recv`** (`far_call_land`), out of the call
slot its record holds. It snapshots the payload with interrupts open, checks the record on both
sides of that copy, then copies the private snapshot to its buffer. The record is settled under the
lock afterwards. The OUT half carries the badge the call's slot carried, which its record keeps
(`amp::Inbound::badge`), beside the record's reply address
**only where the bytes landed**: an address is disclosed only beside the bytes it answers for. Where
none reaches the receiver, for a send, a refused copy or a refused OUT write, the landing ANSWERS THE RECORD itself
(a `PORT_REPLY` carrying the tag, the count taken for a send landed, which releases the slot).
**A refused copy and a refused OUT write are ONE fault with ONE answer**: the receiver is told `-KOS_EFAULT` with `reply_to`
reading `KOS_REPLY_NONE`, and the record is answered `REPLY_FAULTED` (`amp::inbound_fault`). A receiver that never
lands, a killed one's exit and every `exit_current` included, gives the record back in `cap_teardown`,
which answers it the same way. A resynchronisation that frees the record before or during the
snapshot has already answered its caller, so the landing copies no
later call's bytes, discloses no address, and the receive goes on (`RECV_AGAIN`). If it runs while the private snapshot is
copied to the user, those bytes still belong to the old call; the final record check refuses the
address and the receive goes on too. A peer can still overwrite a live held slot outside the
protocol; the validation does not defend against a hostile peer.

The receiver then answers with an ordinary `kos_reply`. The record routes it to
`amp::inbound_reply`, which publishes it on the sender's `amp::PORT_REPLY` with the tag verbatim,
releases the held call slot, and frees the record. Reclamation of the call ring is by a released
mask, so replies may complete OUT OF ORDER while the tail still advances in order.

**EVERY REFUSAL PAST THE TAKE PUBLISHES A `PORT_REPLY` CARRYING THE TAG**: a far caller under
`KOS_NEVER` has no deadline, so a refusal that answered nothing would leave that thread parked for
the life of the image. Two sites answer, one on each side of the seat, and never one per arm: a call
nothing delivered or held reaches the one bool whose single caller publishes `amp::REPLY_REFUSED`
and releases the slot (`dispatch_call`, `kernel/amp/ampwindow.cc`), and every refusal past the seat
is an answer to the record, whoever holds it. An answer written per arm would be a new leak for each
arm added. The window layer answers no port with a payload of its
own: every answer carrying bytes is a thread's reply.

**The register fastpath refuses a far endpoint** as a fall-through returning null, never an
errno, so `endpoint_call` produces the answer and parks the caller with the continuation its
landing needs. The RP2350 partition nodes link the fastpath and are AMP nodes, so on them the
refusal is live and not folded.

## Lifecycle / death matrix

A caller is answered exactly once per park:

| Event | Mechanism | Caller outcome |
|---|---|---|
| `kos_reply` success | copy reply, wake | woken, reply bytes |
| `kos_reply` with the address of a call that is over, whoever its caller waits on now | refused by the number or the wait, `-KOS_ESRCH` to server | untouched |
| `kos_call` deadline expires in `CALL_SEND_WAIT` | timer unwinds `send_waiters`, reverts D2 | woken, `-KOS_ETIMEDOUT`, never taken |
| `kos_call` deadline expires in `CALL_REPLY_WAIT` | timer unwinds the donor list, reverts D3 | woken, `-KOS_ETIMEDOUT`; the server still keeps the address |
| the thread that received the calls ends with some unanswered (fault -> exit) | `cap_teardown` answers each one on `reply_waiters`, and each far record it took | every one woken, `-KOS_EPIPE`; a far one, an empty answer |
| the far server's node stops | its notice in the window, the doorbell service (`endpoint_far_stopped_abort`) | woken, `-KOS_EPIPE`, unless its reply was already in the ring |
| the far server's node was never loaded | node 0 looks for its image at boot (`kickos_amp_node_absent`) | refused at once, `-KOS_EPIPE` |
| server dies while caller still in `CALL_SEND_WAIT`, a `CAP_WAIT` or `KOS_CAP_HANDOUT` holder remaining, its own task included | nothing: the endpoint can still be served | stays parked under its deadline |
| the last `CAP_WAIT` and `KOS_CAP_HANDOUT` holder goes while caller still in `CALL_SEND_WAIT` | the drop drains `send_waiters` | woken, `-KOS_ECONNREFUSED` |
| endpoint destroyed while a reply is outstanding | nothing -- the address names the CALLER, not the endpoint | server can still reply; woken normally |
| its own buffer is refused as its request is taken | the caller alone is answered, and the receive goes on | `-KOS_EFAULT` |
| a thread of the server's task closes or narrows away a `WAIT` cap while `ep->server` is set | the drop clears `ep->server` and recomputes the server's priority | any lingering D2 donation dropped |

A receiver waits on the endpoint, not on the capability it came through: another thread of its task
may close that one while it waits. The drop of the last `CAP_WAIT` capability, in any task, by a
close, a narrow or a task's end, wakes every receiver parked there with `-KOS_EBADF`. While another
holds one, the receiver goes on waiting and takes the next message. One exception: a receive that goes round
again (`RECV_AGAIN`), as it does past a client refused for its own buffer, looks its capability up again, and
answers `-KOS_EBADF` where that one was closed meanwhile.

A server may keep any number of callers, so its death answers them `KCAP_TEARDOWN_CHUNK` (4) to one
hold of the lock, after it has stopped serving its endpoints. A teardown wake runs with
the closer `dying` and still `RUNNING`: `EXITED` is set only after `cap_teardown` returns.
`sched::wake` defers the switch for a woken caller that does not outrank the closer and ADMITS one
that does, so what makes this safe is that the sweep is RESUMABLE, not that it is uninterrupted. The
caller is off `reply_waiters` with its wait edge cleared before the wake, so a peer that runs there
walks a shorter chain and never a torn one.

## Documented limits

- **A cycle keeps its highest priority.** Threads that wait for each other in a ring, by calls or
  by calls and mutexes, share the highest priority lent to any of them. Lowering one of them with
  `kos_thread_set_priority` counts only once one of the waits ends.
- **An UNTIMED call still parks indefinitely.** A `kos_call` of `KOS_NEVER` has no
  deadline, and an endpoint that can still be served keeps it parked, whether or not a server
  ever comes back; a finite timeout is the bounded form, and its deadline covers both phases (the wait on `send_waiters` and
  the wait for the reply). A timeout does not abort the transaction: a request a server has
  already taken stays taken, and that server still keeps its reply address.
- **A caller may be root, and an UNTIMED root park is terminal for the whole system.** A pool
  caller holding a valid `CAP_SIGNAL` on an endpoint whose receiver never takes the request is
  parked forever, and
  root is a pool thread like any other. Only a cancel by another thread of the init ends that park,
  and it ends the system with it: `kernel().live` never reaches 0 while root is
  parked, so shutdown never fires.
  Where a worker's park costs one thread, root's costs the image. A timed call is the
  answer, and root is exactly where it is worth paying for.
- **Root holding a mutex the service takes is an undetected deadlock.** Root locks a mutex,
  calls a service, and the service locks the same mutex: `mutex_lock`'s cycle-detection pass
  walks the `WAIT_MUTEX` wait edge (`Thread::wait_mutex()`), which only `mutex_lock` ever
  seats, and a call park tags `WAIT_EP_*` instead, so the accessor answers `nullptr` there.
  The walk therefore ends at root, reports no `-KOS_EDEADLK`, and both threads wedge. LATENT:
  no in-tree service takes a mutex mid-transaction. A
  timed call would bound that wedge, not detect it: the cycle stays invisible, the caller
  learns only that time ran out, and the service stays blocked until the caller releases the
  mutex of its own accord.
- **The console's held records answer a lost buffer with `-KOS_EFAULT` too.** A kernel fault
  record held for a published console reaches its driver through `cap_console_deliver`, to a
  receiver already parked, or through the held arm of the driver's own receive. Either one that
  cannot copy into the driver's buffer answers it `-KOS_EFAULT`, and the record is taken all the
  same: left held, every receive into that buffer would refuse it again.
- **No cross-call state hold.** A reply address answers exactly one transaction; there is
  no session that spans multiple calls in the kernel. A server that wants one keeps it itself, as the `spi`
  program holds its bus for one client on a second endpoint (`bus-service.md`).
- **The far call's checks stop a broken peer, not a hostile one.** Each node validates what it reads from
  the shared window. On a part whose bus enforces no boundary between nodes, a compromised kernel can still
  write the other node's memory directly.
- **Two servers on two nodes that call each other can wait for ever.** Neither scheduler sees the cycle,
  and priority does not cross. A deadline bounds it.
- **Call-cycle (A<->B) and self-call** (a caller holding the only `WAIT` cap) park forever
  under an untimed `kos_call`: there is no cycle detection. A timeout bounds the park without
  detecting the cycle.

## Cross-references

- The endpoint rendezvous this layers on: `../book/endpoints-synchronous-ipc-by-rendezvous.md`,
  `architecture.md` ("Object model, capabilities & IPC").
- The wait/wake substrate + the `wq_confirm_resume` barrier a parked call depends on:
  `../book/the-blocking-substrate-one-wait-wake-primitive.md`.
- The PI-mutex donation vocabulary the funnel unifies:
  `../book/priority-inheritance-lending-urgency.md`.
- The first consumer -- the SPI/I2C bus service: `bus-service.md`.
