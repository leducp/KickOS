<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# Synchronous call/reply IPC -- the reply capability

The exact contract for the L4-style call/reply fastpath layered on the endpoint
rendezvous (`../book/endpoints-synchronous-ipc-by-rendezvous.md` narrates the endpoint;
`../book/synchronous-call-and-reply.md` narrates the why of this layer). Code source of
truth: `kernel/syscall/syscall_ipc.cc` (`endpoint_call` / `endpoint_reply` /
`endpoint_reply_recv` / `endpoint_recv_locked`),
`kernel/syscall/cap.cc` (the `CAP_REPLY` arm + `cap_reply_thread` / `cap_reply_caller`),
`kernel/sync/sync.cc` (`thread_effective_prio`), `kernel/thread/park.cc`
(`thread_abort_park`), `kernel/amp/ampwindow.cc` (the far reply's route),
`kernel/irq/irq.cc` (the notification word, its bind and its post),
`user/include/kickos/sys/abi.h` (numbers + `kos_recv_info` + `kos_reply_recv_opts`),
`user/include/kickos/sys.h` (the C stubs). If a page and the code disagree, the page is
the bug.

## The reply capability (`CAP_REPLY`)

A call parks the CALLER until a reply arrives. While parked it cannot run, so its TCB
(ipc descriptor, priority, generation) is stable kernel-visible state. The design
exploits this: **there is no reply-object pool.** A `CAP_REPLY` entry in the SERVER's
handle table names the parked caller by generational thread handle; the caller's own
parked TCB is the reply object.

- **`CapType::CAP_REPLY`** (`kernel/include/kickos/cap.h`) -- one arm beside `CAP_ENDPOINT` /
  `CAP_IRQ` / `CAP_NOTIFY`.
- **`CapEntry.obj` packing** (in the frozen 16-byte `CapEntry`): `obj` holds
  `ThreadPool::handle_for(caller)` WHOLE and UNSHIFTED, all 32 bits of it
  (`gen:16 | index:16`, since `ThreadPool::INDEX_BITS` is 16) -- read it back with
  `cap_reply_handle`. The caller's 8-bit `call_seq` low byte is NOT in `obj`: it is split
  across the two spare bitfields beside the type and the rights -- `seq_lo`
  (`KCAP_REPLY_SEQ_LO_BITS` = 4, beside `CapType`'s 4) and `seq_hi`
  (`KCAP_REPLY_SEQ_HI_BITS` = 4, beside `CapRights`' 4) -- seated by `cap_reply_seq_seat`
  and read by `cap_reply_seq`. The entry's `badge` field is not the sequence's: it is
  `KCAP_BADGE_NONE` on a reply capability. Giving `obj` to the whole handle is what makes it impossible
  for any width of the thread index to truncate the thread generation.
- **Decode the handle with UNSIGNED shifts** (`cap_reply_caller`): a fully aged thread
  generation sets bit 31, so `obj` is routinely negative and an arithmetic shift would
  corrupt the generation. The high bits are compared in FULL, not truncated to the
  generation's storage width, so a handle carrying anything above the field fails to
  resolve rather than aliasing a live slot.
- **`CapEntry.rights = 0`** -- no `WAIT` / `SIGNAL` / `TRANSFER`. A reply cap is not
  delegable, not dupable, and usable only by the reply half of `KOS_SYS_REPLY_RECV` and by
  `KOS_SYS_HANDLE_CLOSE`.
- **No `ThreadPool` refcount.** The cap does NOT pin the caller's thread slot; staleness
  is generation-guarded (mirrors how thread handles already behave). `obj_ref_inc` /
  `obj_ref_drop` are no-ops for `CAP_REPLY`.
- **One-shot.** The cap is consumed exactly once (entry emptied + slot cap-gen bumped) on
  EVERY exit from the in-flight state (see the death matrix). A second `kos_reply` on the
  same handle fails resolve.

**Stale-resolve (`cap_reply_thread`, `cap.cc`).** Decoding the obj word to a live caller
requires, under one `IrqLock`: index in range, thread-slot gen match, `state == BLOCKED`,
`call_state == CALL_REPLY_WAIT`, and `((call_seq ^ seq) & seq_mask) == 0`. ANY mismatch resolves
to `nullptr` (a stale caller). This is the late-reply ABA guard (see limits).
**`seq_mask` is the width the CALLING ARM's own storage carries and not a policy knob**: a
`CAP_REPLY` entry holds `KCAP_REPLY_SEQ_BITS` of the sequence in its spare bitfields and asks for
those 8 bits, a far node's reply tag carries `call_seq` whole and asks for all 16
(`amp::REPLY_SEQ_MASK`). An arm comparing more bits than its storage carries would refuse every
live call, so the width travels with the arm and the body does not branch on it. A mask of zero
drops the clause, which is what an arm asserting that an EARLIER clause refused wants.
`cap_reply_caller` is that body over what a `CAP_REPLY` entry carries; the far-call section
below runs the SAME body over a peer node's reply token, which is why the clauses have one
home and not two.

## TCB call state

`Thread` carries, valid only while parked in a call:

- `call_rx_cap` -- reply capacity (the in-place buffer size).
- `call_seq` (`uint16_t`) -- bumped per call BEFORE the reply cap is packed; its low byte
  rides the entry's `seq_lo` / `seq_hi` spare bits.
- `call_state` -- `CALL_NONE` / `CALL_SEND_WAIT` (still parked on the endpoint's
  `send_waiters`) / `CALL_REPLY_WAIT` (queue-less, bound to the reply cap, or to a far
  node's reply token where the park is `WAIT_EP_FAR_REPLY`).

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
- The caller is named by its thread-pool slot handle in the reply cap, so any thread the
  pool seats may call, root included. Idle is the one TCB outside the pool and it issues no
  syscall at all.
- Returns reply bytes (`>= 0`), or a negative error:

| Return | Meaning |
|---|---|
| `>= 0` | reply byte count (post-truncation into `recv_cap`) |
| `-KOS_EINVAL` | `send_len` exceeds `KOS_EP_MSG_MAX`, or the shared window refused a far call's publication for a reason other than its ring |
| `-KOS_EFAULT` | `buf` not readable (`send_len`) or not writable (`recv_cap`) by the caller, or the rendezvous copy was refused (see **A copy the boundary check cannot promise** below), on either node for a far call. Where the backend has the register form (armv6m, armv7m, rxv3, rv32imac), a call with `KOS_NEVER` and both lengths at most `KOS_CALL_REG_BYTES` (20) reads and writes `buf` in the stub, so a `buf` the caller cannot reach may fault the caller there instead |
| `-KOS_EBADF` | bad endpoint cap |
| `-KOS_EACCES` | missing `CAP_SIGNAL` |
| `-KOS_ECONNREFUSED` | the endpoint is dead for good, whatever the deadline, and nothing was sent: none holds `CAP_WAIT` (`recv_holders == 0`) and none holds `KOS_CAP_HANDOUT` (`handout_holders == 0`), so no receiver can come (`endpoint_servable`). A far call's is the serving node's answer (the far-call section) |
| `-KOS_EPIPE` | the server died holding the request, mid-transaction; for a far call, also a peer ring whose index this node cannot believe, or a reply slot a resynchronisation took back |
| `-KOS_EMFILE` | the server cannot take a reply cap: its handle table has no free slot, or it already holds `KICKOS_CAP_REPLY_MAX` live ones (1, `cmake/cap_geometry.cmake`) |
| `-KOS_ENOTSUP` | the receiver took an info-less recv and cannot host a call |
| `-KOS_EAGAIN` | `KOS_POLL`, under which a call, always waiting for its reply, is refused; nothing was sent |
| `-KOS_ETIMEDOUT` | any other deadline passed; no reply was received and none can arrive later |
| `-KOS_ECANCELED` | the caller was killed while it waited; it dies at its next system call entry |

Both buffer bound-checks run up front, in caller context, once. Two paths:

- **Fastpath** (a receiver is already parked in recv): under one `IrqLock`, PROBE before
  popping: reject an info-less receiver (`ipc.badge_out == 0` -> `ENOTSUP`) or a full
  receiver table (`EMFILE`) with NO side effects, THEN pop, copy the request into the
  receiver's buffer, mint the reply cap into the receiver's table, deliver its
  `kos_recv_info`, repurpose the caller's `ipc` to the reply target, park the caller
  queue-less in `CALL_REPLY_WAIT`, donate (D1), and wake the server (switches to it now).
- **Slowpath** (no receiver parked in recv, and the endpoint can still be served): park on
  `send_waiters` in `CALL_SEND_WAIT`; the mint + transfer + donation happen later in server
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
  (`kos_call_lens_pack`, nine bits each, both bounded by `KOS_EP_MSG_MAX`) and the dispatch arm
  unpacks. A `kos_call` of no deadline whose two lengths both fit `KOS_CALL_REG_BYTES` (20) tries the
  register form, `KOS_SYS_CALL_REG`, first, and reissues here where that is refused;
  `kos_call_generic` is the same call issued straight to this trap.
- The pack SATURATES each field at 511 rather than masking it. The kernel remains the sole
  validator, and a masked `512` would arrive as `0` and become a silent zero-length call; a
  saturated `511` is still above `KOS_EP_MSG_MAX`, so the `-KOS_EINVAL` still fires.
- **ONE deadline spans BOTH phases**, the wait on `send_waiters` and the wait for the reply.
  It is armed once, at the call, and survives the handoff between the two: that transition
  moves the caller through `link` while the timer delta list uses `tnext`, and the cancel
  lives in `sched::wake`, which a park-to-park migration never reaches.
- **A timeout is not an abort.** If a server already took the request, it keeps its reply
  cap; its later `kos_reply` gets `-KOS_ESRCH` and consumes the cap. Reclaiming that entry
  would reach across a containment boundary, so it is left alone; the residue is bounded by
  `KICKOS_CAP_REPLY_MAX` against `Thread::cap_reply_live`. That bound is 1, so a server holding
  an abandoned cap takes no further call until it replies to it or closes it: a call meeting it
  is answered `-KOS_EMFILE`. A server loop that replies before it receives spends the cap first.

## The reply alone: `KOS_SYS_REPLY_RECV` with no options

    kos_reply(kos_cap_t reply_cap, void const* buf, size_t len) -> int

Completes a call: hand the reply to the parked caller and wake it. The stub issues
`KOS_SYS_REPLY_RECV` with `lens` packing `len` and a receive capacity of 0, and `opts` null. The
dispatch answers a null `opts` with the reply alone, at the top of the arm and before any of the
receive's validation, so it receives nothing and never parks. The cap is consumed on EVERY exit
(one-shot). `len > KOS_EP_MSG_MAX` is clamped (the caller's `call_rx_cap` clamps it anyway).

| Return | Meaning |
|---|---|
| `0` | the reply is on its way and the caller woken; the bytes are in its buffer once its `kos_call` returns, and may never be if it is killed before that |
| `-KOS_EBADF` | the handle is not a live `CAP_REPLY` cap |
| `-KOS_EFAULT` | `buf` not readable by the server for `len`, or the reply copy was refused (see below). The cap is consumed either way |
| `-KOS_ESRCH` | the caller is gone/aborted/reused (stale resolve); the cap is still consumed |

`ESRCH` is REACHABLE by every route that ends a caller's reply wait before the reply: a
`kos_call` deadline, and a kill or slay of the parked caller (`thread_abort_park`, its
`WAIT_EP_REPLY` arm). The caller is unwound out of `CALL_REPLY_WAIT` and left `CALL_NONE`,
while the server keeps the reply cap it was minted; the server's eventual
`kos_reply` then resolves the cap, finds no caller in `CALL_REPLY_WAIT`, consumes the cap and
answers `-KOS_ESRCH`. The full
stale-resolve in `cap_reply_caller` is what makes that safe: it rejects on four independent
grounds (index out of pool range, thread-slot generation mismatch, the `CALL_REPLY_WAIT`
test, and a rolled `call_seq`) before anything is consumed.

## `KOS_SYS_REPLY_RECV = 68`

    kos_reply_recv(kos_cap_t reply_cap, void* buf, uintptr_t lens,
                   struct kos_reply_recv_opts* opts)
        -> int32_t

A `kos_reply` and the receive that follows it, under ONE kernel entry. Nine server loops in
the tree open-code that adjacency; the fused form pays one trap, one `IrqLock`, one
`sched::current()` and one buffer validate where the pair pays two of each.

- `lens` is `kos_call_lens_pack(reply_len, recv_cap)`, the nine-bits-each pack
  `KOS_SYS_CALL` established. Both halves CLAMP to `KOS_EP_MSG_MAX` rather than being
  refused, which is what the two syscalls this one replaced did: an over-length reply was
  clamped by the parked caller's own capacity anyway, and an over-length receive capacity was
  harmless. The pack SATURATES at 511 rather than masking, so a wild argument arrives above
  the bound and clamps there instead of wrapping to a silent zero.
- `buf` is ONE buffer used IN PLACE: the reply goes out of it and the next request comes back
  into it. Safe for the reason `kos_call`'s in-place buffer is: the reply is fully copied into
  the caller before this body parks, so nothing in flight reads `buf` afterwards.
- `reply_cap == KOS_CAP_NONE` is the first pass of a loop, and the notify-only pass: nothing to
  answer, receive only.
- `opts == NULL` is the reply alone, `kos_reply` (above): nothing is received.

**`struct kos_reply_recv_opts`**, 32 bytes with the nested info at offset 24:

    struct kos_reply_recv_opts {
        kos_monotonic_t until;     // IN:  the receive's deadline, KOS_NEVER for none
        kos_cap_t ep;              // IN:  endpoint to receive on (CAP_WAIT)
        uint32_t  flags;           // IN:  KOS_RECV_NO_INFO, or 0
        uint32_t  notify;          // IN:  the notification bits this wait accepts
                                   // OUT: the bits it consumed
        uint32_t  rsv0;            // IN:  0, else -KOS_EINVAL
        struct kos_recv_info info; // OUT: the arrival, whole-struct
    };

The deadline leads, so the layout is one on every target, RX's 64-bit integer aligning to 4.

It is IN-OUT, so it is checked readable AND writable, and it NESTS `kos_recv_info` rather than
widening it: a caller then has no input field to leave uninitialised, and the kernel's
write-back stays a whole-struct copy at
`opts + offsetof(..., info)`, so `write_recv_info` is unchanged. `notify` sits OUTSIDE that
nesting because only this syscall reads or writes it.

**`notify` is IN-OUT, and the input half is the WHOLE opt-in**: there is no flag beside it, and
a zero mask accepts nothing. The call takes an endpoint and no IRQ capability, so with an
OUT-only field nothing at the call site would say the wait can be ended by a line at all, the
link being the per-thread bind and nothing else. The input mask puts the link where the call is
written, and it lets a thread bound to several lines wait on one of them. **A bit the caller did
not accept is LEFT STANDING** for a later wait, never consumed and dropped.

**The endpoint has to be passed, and that is not redundant.** A `CAP_REPLY` names the CALLER
and not the endpoint (see the death matrix: an endpoint destroyed under an outstanding reply
changes nothing), so the receive half has no way to derive where to listen from the reply
capability.

**THE REPLY HALF'S FAILURES ARE NOT SYMMETRIC, and this is the one place the fused form is not
the concatenation of its two halves.**

| reply-half return | the receive half |
|---|---|
| `-KOS_EBADF` | does NOT run: the server's own argument is wrong, and receiving on top of it would hide the fault behind a park |
| `-KOS_EFAULT` | does NOT run, but for a DIFFERENT reason: the code has to reach the server, and a receive on top of it would overwrite the code with its own. The cap is consumed either way |
| `-KOS_ESRCH` | DOES run: the transaction the cap named is already over, which says nothing about this server's ability to receive and nothing a caller has to be told |

A refused `opts` (misaligned, not accessible, an undefined flag, or an entry write to
`opts->notify` refused) is answered before the reply half runs, and the cap stays live. A `buf`
the server cannot read for `reply_len` or write for `recv_cap` is a reply-half `-KOS_EFAULT`: the
cap is consumed and the caller is answered `-KOS_EFAULT`, as `kos_reply` does for a `buf` it
cannot read.

**A REPLY-HALF `-KOS_EFAULT` NAMES THE CLIENT AND NOT THE SERVER**, so it ends a transaction
and not a service. A loop over its own valid buffer is never refused `buf`, which leaves the
caller's side of the reply copy as the only one that can still be gone. A loop that leaves on any negative result therefore lets one client take a
shared service away from every other client, and that is what
`<kickos/kos.h>`'s `kos::serve_transaction_failed` exists to refuse: `-KOS_EFAULT` drops the
transaction and receives again, and every other code ends the loop. `-KOS_ETIMEDOUT` is
deliberately not on that list, a deadline being the server's own policy rather than anything a
client did.

Receive-half returns, the whole set a receive can answer:

| Return | Meaning |
|---|---|
| `>= 0` | received byte count |
| `-KOS_ENOTIFY` | no message; an accepted notification ended the wait and `opts->notify` carries its bits. NOT spelled EAGAIN: a code reading as "try again" invites a loop that never services the device |
| `-KOS_EINVAL` | `opts` misaligned, or an undefined `flags` bit. NOT a length: both halves of `lens` clamp |
| `-KOS_EFAULT` | `opts` or `buf` not accessible, or a copy was refused |
| `-KOS_EBADF` / `-KOS_EACCES` | bad endpoint cap, or missing `CAP_WAIT` |
| `-KOS_EPERM` | above one kernel core, `opts->notify` accepts a line and the caller's core mask is not exactly the line's claim core (see **The notification** below); nothing has happened |
| `-KOS_EAGAIN` | `KOS_POLL`, and nothing to receive |
| `-KOS_ETIMEDOUT` | any other deadline, `opts->until`, passed |
| `-KOS_ECANCELED` | the caller was cancelled before or during the park |

**`opts->notify` READS WHAT THE CALL CONSUMED ON EVERY EXIT.** IN is the mask the caller
ACCEPTS and OUT is the mask this call CONSUMED. Where a line is accepted, the kernel writes 0
to the field before it replies or receives; if that write is refused the call answers
`-KOS_EFAULT` and nothing has happened. The leave then writes the consumed bits over that 0 and
takes a bit only once it is written. If that write is refused mid-call, no bit is taken, every
bit stays pending and the field still reads 0, which is true; a received message is still
answered with its byte count, and any other outcome answers `-KOS_EFAULT`. So a caller never
reads its own accepted mask back as consumed bits, and must re-seat the mask before each call
because the return overwrites it. Only the exits that refuse `opts` itself, the null or
misaligned pointer and the inaccessible struct, leave the field alone.

Where the caller accepted no line it wrote 0 in, and the field is left alone, which leaves the
true count. **THE ENTRY WRITE IS WHAT MAKES EVERY EXIT TRUE**, not a write-back each exit must
remember: an exit added anywhere after it leaves 0 or the consumed bits, never the input mask.

**CONSUMING A NOTIFICATION REARMS ITS LINE, and that is not bookkeeping.** The first-level ISR
masks the line, and only a `needs_rearm` flag set in thread context lets a later `kos_irq_ack`,
or the next accepting wait's own entry, lift that mask. So this call does both of the things
`kos_notify_wait` does around a line: on ENTRY it rearms every SIGNALLER CHAINED ON THE BOUND
OBJECT whose badge the accept mask covers, which is what keeps `kos_irq_ack` OPTIONAL, and on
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
thread is bound to. The object is first-class: nothing about it is an IRQ concept, and one with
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
  no capability, walk no pool and allocate nothing. It is ONE-WAY: nothing detaches a live
  binding, which is what makes the binding's raw pointer to the object sound. A holder of a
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
- **The bind is explicit and it is the WAITER's.** `kos_notify_bind(notify_cap)` says "this
  thread is this object's one waiter". It cannot be done at the claim: a driver's lines are
  claimed by the SPAWNER, which needs `KOS_AUTH_IRQ`, delegated into the threads it spawns, and
  then closed, so the claiming thread is neither the waiter nor a holder afterwards.
- **It returns NOTHING.** A waiter cannot learn its signallers' badges, so the honest accept-all
  mask is an ordinary argument of the wait rather than a value the bind could pretend to know.
- **A second thread binding the same object is refused `-KOS_EBUSY`**, and so is a thread
  already bound to a different one: the TCB names exactly one.
- **A raise arriving before any bind LATCHES IN THE OBJECT** and the next wait takes it. That is
  what keeps a doorbell rung before the server's first wait from being dropped, which is the
  startup race the doorbell exists to win. It needs no transfer: the bits were never in a TCB.
- **A raise onto a bit already set answers `-KOS_EALREADY`.** The raise is absorbed, as it must
  be, one bit carrying no count; the code says the doorbell is working and the consumer has not
  drained it yet, never that the ring was lost. A signaller that treats it as a failure and
  retries is reading it backwards.
- **A raise the server never consumed STAYS pending when its bind ends**, which is the same
  startup race read from the other end, and it is the whole of a driver handover. The object
  outlives the server because the BIND held a reference of its own: leaning on the binder's
  capability would hand a stranger the object the moment that capability closed.
- **`kos_notify_wait` takes no capability: it waits on the notification the caller is bound to**,
  the bind being its authority, and refuses `-KOS_EPERM` from a thread bound to none, there
  being no wait edge for an object to deliver along. A pending cancel still answers
  `-KOS_ECANCELED` first: a killed thread is owed that code from every later wait.
- **A `kos_notify_wait` under `KOS_POLL` with no bit of its mask pending answers
  `-KOS_EAGAIN`**; any other deadline already passed answers `-KOS_ETIMEDOUT`.
- **Which waits ACCEPT a notification**: `KOS_SYS_NOTIFY_WAIT`, for the bits its mask names, and
  `KOS_SYS_REPLY_RECV`, for the bits its `notify` mask names. Nothing else. A bit set on a
  thread parked in a mutex, a plain word wait or a call's reply wait is NOT a wake: those parks
  have no result channel for it, and the bits are collected by the thread's next accepting wait.
- **The mask is not an authority test.** Every bit of the object belongs to its bound waiter, so
  a mask is what that waiter is willing to be woken for and nothing else; the BADGE on a
  signaller's capability is what confines a signaller to one bit.
- **A message and a notification are additive, not alternative.** `opts->notify` is non-zero
  iff at least one accepted bit fired and was consumed by this wait, and the return value says
  separately whether a message arrived. A notification-only return is `-KOS_ENOTIFY`, which
  keeps a zero-length arrival meaning a zero-length arrival.

The resulting server loop:

    while (true)
    {
        opts.notify = my_lines; // IN, and overwritten by the OUT on return
        long n = kos_reply_recv(reply_cap, buf, lens, &opts);
        // BEFORE the return code is classified. Every exit that could have consumed a bit
        // writes the bits it really took, zero included, so a negative code carries no stale
        // accepted mask. The two exits that leave the field alone refuse `opts` itself, which
        // the address of a real struct cannot provoke.
        if (opts.notify != 0)
        {
            service_lines(opts.notify);
        }
        if (n == -KOS_ENOTIFY)
        {
            reply_cap = KOS_CAP_NONE;
            continue;
        }
        if (n < 0)
        {
            if (kos::serve_transaction_failed(n)) // <kickos/kos.h>
            {
                reply_cap = KOS_CAP_NONE;
                continue;
            }
            break;
        }
        reply_cap = serve(buf, n, opts.info.reply_cap);
    }

**WITNESSED AT ONE KERNEL CORE ONLY, and that is a coverage statement and not a caveat about
the mechanism.** Both arms that exercise the notification, the one whose bits are already
standing and the one that wakes a server parked in the wait, rest on one thread's progress
against another's and so carry `TAP_SKIP_ONE_CORE_ORDER()`. A multicore image therefore ships
this path with no multicore run behind it. What IS witnessed above one core is that the word
costs nothing there: the binding, the bind and the post all compile and link on every preset,
and the rest of the IPC suite is green on four cores.

**The notification bound and the reply bound do not interact.** `cap_can_take_reply` gates on a
free dynamic slot and on `cap_reply_live(c) < KICKOS_CAP_REPLY_MAX`. A raise is not a capability
and consumes no slot, so a wait that returns one alone mints nothing and leaves the table as it
found it.

## The receive out-struct

**There is no plain receive syscall.** A receive is `KOS_SYS_REPLY_RECV` with nothing to reply
to. The split forms, plain and timed, are gone rather than kept beside it: one entry serves a
server loop, a first pass and a pure listener alike, and keeping the split pair would have left
them a call frame slower than the fused form for no reason but that they existed. The
out-struct they carried survives, nested in `kos_reply_recv_opts`:

    struct kos_recv_info { uint32_t badge; kos_cap_t reply_cap; };   // 8 bytes, 4-aligned

- `badge` is the badge of the capability the sender sent or called through, and
  `KOS_BADGE_NONE` (0) for an unbadged one (*The sender's badge* below).
- A plain `kos_send` arrival delivers `reply_cap == KOS_CAP_NONE`.
- A `kos_call` arrival delivers a real one-shot `CAP_REPLY` handle in the receiver's
  table; the receiver must eventually `kos_reply` it or `kos_handle_close` it. Test it
  against `KOS_CAP_NONE`: a handle fills all 32 bits, so no sign test works.
- **Info-less receive** (`KOS_RECV_NO_INFO`): the receiver is NOT minted a reply cap and
  REJECTS calls, so the caller's `kos_call` fails `-KOS_ENOTSUP`. Plain sends are unaffected.
  It is a FLAG and not a null out-pointer because an opts struct always has an address, so
  without one the info-less posture and every other thing that struct carries would be
  mutually exclusive.

This is a deliberate DoS closure: a service that must not have its handle table filled by
untrusted callers receives info-less, so hostile `kos_call`s bounce with `ENOTSUP` instead of
burning cap slots and pinning the server's priority. The console does not: it serves framed calls
from every task's standard output and tells what each caller may do by the rights its badge carries,
one holding `write` alone (`console.md`, *The two protocols a published console endpoint
carries*).

**`kos_recv_info` never grew an input field, and the nesting is what keeps it that way.** A
timeout member on it would have put an *input* inside the struct every receive loop declares,
so a stack-garbage deadline would have been one line away and the rule against it would have
been a comment anyone could violate. Nested, the kernel's write-back stays a WHOLE-struct copy
at `opts + offsetof(struct kos_reply_recv_opts, info)`, with no uninitialised tail to leak and
no input word to preserve, and the input words above it survive every call.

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
  every copy of the capability: a spawn stages a delegated grant's badge whole
  (`thread_create_call`, `kernel/syscall/syscall_thread.cc`).
- **Every delivery writes it into `kos_recv_info.badge`**: a send or a call meeting a parked
  receiver, a receive meeting a parked sender or caller (`Thread::ipc.badge`, which holds it while
  the sender is parked), the register fastpath, and a far call, whose ring slot carries it
  (`amp::Slot::badge`) into the record its receiver lands (`amp::Inbound::badge`). A reply
  carries none. A far badge is the sending kernel's word, which a node trusts and does not
  validate (`kernel/include/kickos/ampwindow.h`).
- **A badge names a client's reach and its rights** (`<kickos/sys/rights.h>`): the low
  `KOS_BADGE_SELECT_BITS` (16) are the chip selects a bus client may name, the next
  `KOS_BADGE_CLIENT_BITS` (8) its number on that bus, and each bit above is one right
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
`AUTH_MEMORY` + `CAP_FRAME` + `CAP_ASPACE` can `KOS_SYS_FRAME_UNMAP` the page under a thread
parked in a receive, and the late copy is refused. And
`ep_copy` refuses a copy whose two ends are the same memory under one owner, the primitive
under it being the ascending-only `kmemcpy`; two threads of ONE task share a space, so one
static array is one address for both ends of a rendezvous, and that route needs no
capability at all.

**Both ends are answered `-KOS_EFAULT`, and neither is a panic.** The rendezvous is the unit:
a sender whose copy into a parked receiver is refused answers `-KOS_EFAULT`, and that
receiver is WOKEN with `-KOS_EFAULT` rather than a byte count, because it is already off
`recv_waiters` and nothing else would ever wake it. The same holds in the other direction
(a receiver's scan over parked senders), for the fastpath call, and for `kos_reply`, whose
cap is consumed regardless. `endpoint_recv_locked`'s scan STOPS at the refusal instead of
continuing to the next sender, unlike the `ENOTSUP`/`EMFILE` bounces: a bool does not say
which end went away, so a scan that continued could pop and fault every queued sender on the
receiver's own lost buffer.

**A refused `kos_recv_info` write RETRACTS the reply capability it was about to disclose.** A call
arm mints the one-shot `CAP_REPLY` into the receiver's table and only then writes the handle out,
so a refused `write_recv_info` would leave a capability installed whose holder was never told the
number of it: nothing can ever spend it, and the caller it names parks to its deadline or, untimed,
forever. `message_move`, the one transfer of a call whichever end runs it, undoes the mint
with `cap_uninstall_reply`, and its caller answers both ends `-KOS_EFAULT`. That retraction is SILENT,
unlike `handle_close`'s `CAP_REPLY` arm, which answers the parked caller as a
close-instead-of-reply: here the minter is itself the one answering that caller, and a second
answer would be a second wake. The scan stops here as it stops at a refused copy, and with less
ambiguity than there: the out-pointer is the RECEIVER's own, so every sender queued behind this one
would meet the same fault.

An info-less receive has nothing to retract. `write_recv_info` answers true for `out == 0` and
moves no byte, and `endpoint_recv_locked` bounces a `CALL_SEND_WAIT` sender `-KOS_ENOTSUP` ahead of
any
mint, so the retraction above is reached only where a real out-pointer was named.

**A refusal is not a no-op.** The copy stops at the first granule refused, so a prefix has
already landed: a buffer the kernel answers `EFAULT` about holds a head of the new bytes over
a tail of what it held, bounded by `KOS_EP_MSG_MAX`. That is why `0` is the wrong answer for
a receiver -- `n == 0` is a valid zero-length signal, and it would describe an indeterminate
buffer as an empty arrival. As with a timed call's timeout (`KOS_SYS_CALL` above), the
promise is that no party is told a transfer succeeded over a buffer in that state, not that
the transaction was undone (`invariants.md`, `syscall-return-abi`).

The receive's own input words are outside this: the IN prefix of `kos_reply_recv_opts` is read
in one copy of 4-aligned words before anything is committed, so a refusal there is a plain
`-KOS_EFAULT` with nothing moved and nothing to unwind.

On a board that describes regions instead of translating, `access_copy` is a bare `kmemcpy`
and cannot fail -- the unmap route does not exist there, the frame syscalls being
`KICKOS_HAVE_ASPACE`-only. The overlap refusal is reachable on every board.

**Which is why `kernel/syscall/syscall_ipc_fast.cc` discards its `write_recv_info` answer, and is
not a second undisclosed mint.** A reader counting the sites that mint a local caller's reply cap and
then disclose its handle finds two, and only `message_move` carries the retraction above. That file compiles under
`KICKOS_ARCH_HAS_IPC_FASTPATH` alone, which the armv6m, armv7m, rxv3 and rv32imac arch
stanzas select in `arch/Kconfig` and no translating arch does, the two capability families being
exclusive. So `write_recv_info` there reduces to that `kmemcpy` and cannot refuse, and a retraction arm
beside it would be code no board can enter.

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
  low-priority transaction at low priority while a high-priority caller queues. A server parked
  on a mutex passes the boost on to its holder, along the whole chain (`pi_raise`). A receive that
  changes `Endpoint::server` recomputes both threads (`endpoint_recv_locked`): the callers still
  queued lend to the new server from there on, and the server before keeps nothing of theirs.
- **D3 -- revert by recompute, through ONE funnel.** On reply (and on reply-cap
  close/teardown) the server's priority is recomputed by `thread_effective_prio`, never
  restored-to-base. `mutex_unlock`'s revert is rebased onto the SAME funnel -- two live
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
                        prio of the caller behind each live CAP_REPLY in t's table,
                        highest parked CALL_SEND_WAIT caller on each endpoint
                          where ep->server == t )

Neither term scans the handle table. The `CAP_REPLY` donors come from `Thread::reply_waiters`,
one entry per live reply capability `t` holds, and the endpoint-server term from the chain
through `Endpoint::next_served` -- both O(donors) rather than O(table), and
`kernel/include/kickos/thread.h` forbids a table walk here in as many words. A capacity-bounded
scan would in any case be wrong now that width is per task: the init's width is ROOT's,
and a scan of `t`'s table is bounded by `thread_cap_capacity(t)`. Nothing here scans an object
pool either: the
same cheap-scan philosophy as the mutex held-list walk. `Endpoint::server` is a raw
`Thread*` set at every recv and CLEARED in the endpoint close/teardown arm when the server
drops its `WAIT` cap (waker-cleared discipline, like every wait edge).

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

**A NODE THAT SERVES MUST NOT RETURN FROM `main`.** Root returning ends the system
(`<kickos/sys/init.h>`), and the nodes of an AMP partition share one machine, so a serving
node's main taking the exit halts its callers too. It is the same rule any persisting init
already lives by and not a new burden the partition invents; what the partition adds is that
somebody else is affected by breaking it. A node that only CALLS may return as any app does.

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
`-KOS_EAGAIN`, a cross-node rendezvous being one that cannot complete without waiting; a thread
that must not wait on another node hands the send to a thread of its own. Past that, the
endpoint's port's lane of the peer ring is read before anything is published: a full one parks
the caller until a slot of it frees (below). Both then go through one path, `far_rendezvous`:
publish, and park `WAIT_EP_FAR_REPLY` until the serving node answers. `far_publish` answers
`-KOS_EFAULT` for a buffer it cannot read, and maps the window's refusals: `-KOS_EPIPE` for a far
index this node cannot believe, and `-KOS_EINVAL`.

**The reply token.** `amp::ReplyTag` is two words carried across the shared window and
handed straight back to the taker; nothing in `kernel/amp/ampwindow.cc` spends either,
which is the whole of why an unvalidated one may cross.

- `tag.thread` -- the caller's generational thread handle, `ThreadPool::handle_for`,
  whole and unshifted, exactly as a `CAP_REPLY` entry's `obj` carries it.
- `tag.seq` -- the caller's `call_seq` WHOLE, all 16 bits of it, through `amp::reply_seq`, the
  ONE conversion to the wire width (`amp::REPLY_SEQ_MASK`). The same late-reply ABA guard as the
  local arm's, over the whole field rather than a byte of it, so no retry count aliases a live
  call: the sequence comes round only once the caller has wrapped its own field.
- `amp::REPLY_SEND` -- bit 16 of `tag.seq`, outside the 16 bits `reply_seq` carries: the route
  of a SEND. It is the calling node's own writing, read by the serving node's landing alone, which
  then installs no reply capability and answers the record with the count its receiver took.
  A malformed peer flipping it costs its own caller alone: a call read as a send is answered a
  count and no bytes, a send read as a call hands its receiver a reply whose answer reaches a
  sender that copies nothing.

`endpoint_send` and `endpoint_call` both decide `call_seq + 1`, build the tag from it, the send
marking it `REPLY_SEND`, publish, and COMMIT the sequence only once the publication is taken, so
a refused request, and one still waiting for a slot, leaves the caller exactly as it found it.

**The answer to a far send is the smallest one the call's reply path already carries**: an
empty-payload `PORT_REPLY` whose length word is the count the receiver took (`amp::send` with a
null payload publishes the length alone), `KOS_BADGE_NONE` in its badge word, published by the
receiver's landing (`far_call_land`) through the same `amp::inbound_reply` every far answer
takes, so the record, the slot's release and a refused publication's deferral are the call's.
The sender seats its own length as the most an answer may claim (`call_rx_cap`), takes the
count as its result, and gives the reply slot back WITHOUT copying (`rendezvous`): its buffer
was validated readable only. A landing whose copy or info write is refused answers
`REPLY_FAULTED`, `-KOS_EFAULT`, as a local send whose copy is refused; a receiver slain before its
landing answers zero, no byte having been taken; a send whose port's endpoint is dead for good is
answered `REPLY_REFUSED`, `-KOS_ECONNREFUSED`; a send whose sender gives up is withdrawn exactly
as a call is. **A withdrawal does not undo a take.** It reaches the serving node at its next
doorbell, receive or take, so a send a receiver there took first stays taken: its sender reads
`-KOS_ETIMEDOUT`, or `-KOS_ECANCELED`, for bytes that crossed, as a local caller whose request a
server took reads `-KOS_ETIMEDOUT`.

**Delivering it (`endpoint_far_reply_deliver`).** The window's `PORT_REPLY` route runs it
from inside the doorbell service body, so this core's interrupts are masked and that mask
is the exclusion; no `IrqLock` is taken. FIVE clauses, and any failure counts
`KOS_AMP_COUNT_REPLY_DROP` and the service releases the reply's slot itself, nobody landing it:

- **Clauses 1 to 4**: `cap_reply_thread(tag.thread, amp::reply_seq(tag.seq),
  amp::REPLY_SEQ_MASK)`, the same body `cap_reply_caller` runs over a `CAP_REPLY` entry: index
  in range, thread-slot gen match, `state == BLOCKED` with `call_state == CALL_REPLY_WAIT`, and
  the sequence match under the mask this arm's storage carries (all 16 bits here, the 8 a
  `CAP_REPLY` entry can hold there). One body, so there is one answer to whether a reply may
  land. A node whose `ThreadPool` is zeroed has `next == 0` and refuses every index at the
  first clause, which is what makes the same call inert on a peer that runs no kernel of its
  own.
- **Clause 5, the cross-node clause**, which the four above cannot carry: the resolved caller
  must be parked for an answer of the node whose RING the reply arrived on
  (`caller->ipc.far_node`, `WAIT_EP_FAR_REPLY`). The four above are satisfied by any
  caller parked in a call, a LOCAL one included, so without this node 2 can complete a call
  node 0 made to node 1.

On success NOTHING IS COPIED: the caller is handed the reply's slot as a hold
(`Thread::far_hold`), the length clamped into `call_rx_cap` as its `wait_result`, or the errno
the reply's badge word stands for (below), then
`call_state = CALL_NONE`, `clear_wait_edge()` and `sched::wake`. The slot is TAKEN AND NOT
RELEASED. The caller snapshots the reply in its own `kos_call` (`far_reply_land`), out of the slot it
holds, with interrupts open, checks the hold before and after that snapshot, and copies from the
private snapshot to its buffer. It releases the slot under the lock afterwards. A refused copy is not
asserted: it answers that call `-KOS_EFAULT`, and the slot is released all the same. That landing
runs on every return of the call, and a caller that never returns into it, the slay exit and every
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
own park, which has none, parks only a local caller, so clause 5 refuses any far reply naming it.

**The park.** `WAIT_EP_FAR_REPLY`, no `wait_obj`, queue-less on no list at all, `ipc.far_node`,
`ipc.far_lane` and `ipc.far_at` naming the slot its call took. Nothing pins the far `Endpoint`: a
console publish may drop a far standard output while a writer waits for its answer.
`thread_abort_park` unwinds it with no donor list to unlink and no server to deflate, withdraws
the call (the serving-side step 2 below). `call_seq` stays: `CALL_NONE` refuses a reply still in
flight until the caller's next call, whose own number refuses it from then on.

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
and no sequence committed while it waits. A deadline bounds that wait: one already passed
answers before the lane is read, as a local call does, `KOS_POLL` `-KOS_EAGAIN` and any other
`-KOS_ETIMEDOUT`, and one that passes during the wait `-KOS_ETIMEDOUT`. A far send waits the same
way. With no deadline the wait lasts for as long as the lane stays full.
Every release of a call slot that moves its lane's tail rings the node that published it, once per
service pass or answer however many slots it gives back, and that node's doorbell service wakes,
for each lane whose tail moved, no more of that lane's waiters than the slots given back and still
free, the highest priority first and in park order among equals (`endpoint_far_send_wake`); a
doorbell that moved no waited lane's tail scans no thread. A lane whose ring this node cannot
believe wakes every one of its waiters in one pass over the threads. A woken sender that leaves without
publishing, refused, cancelled or slain, hands its slot to the next waiter
(`endpoint_far_send_relay`). No timer and no count bound the retry: a woken sender that finds the
slot taken again waits for the next release. A cancel, a slay or a deadline unwinds the wait with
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
reservation it had already granted. The BYTES are gone: the reply capability was spent to reach the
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
longer exist: the tag then resolves to nothing at the far end, or past a 65536 wrap to a stranger.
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
| `amp::REPLY_NO_ROOM` | the receiver the call met can take no reply capability: its table is full, or it holds `KICKOS_CAP_REPLY_MAX` | `-KOS_EMFILE` |
| `amp::REPLY_NO_CALLS` | the receiver the call met takes no metadata | `-KOS_ENOTSUP` |

Every other word reads as an answer. A deferred answer keeps its word (`amp::Inbound::word`). A
zero-length answer is still a genuine empty answer, a call its receiver died holding, a caller
whose route a resynchronisation stopped believing, or a deferred answer whose bytes were lost, and
a caller cannot tell those apart.

*Why the reason rides the badge word and not the tag.* `ReplyTag::seq` has a spare half, and it
stays spare: writing it would make the SERVING node an author of the CALLING node's own route word,
and the whole of why an unvalidated tag may cross is that the serving node spends neither field and
hands both back exactly as they arrived. The badge word of a reply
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
`write_recv_info` alike. Only the OTHER end, the far caller or sender, learns of it through the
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
while it can still be named; each counts `KOS_AMP_COUNT_REPLY_UNSENT`, the service holding that
capability being about to find its token dead. A publication refused there defers exactly as
`amp::inbound_reply`'s does.

**Donation does not cross.** There is no thread on the far side to raise and no seam by
which this node's priority reaches a peer's scheduler, so D1 and D2 have no far arm and D3
has nothing to recompute. This is stated and not solved, and it is deliberately NOT an
errno: refusing a far call because it cannot donate would be locality reaching the API,
which the first paragraph of this section rules out. The sharper half is that the two priority scales are
unrelated number lines, so meeting a deadline across nodes is a system-integration act
across two configurations and neither kernel can check the result.

**The CALLING node holds no reply capability.** Its whole route is the tag, so there is no
one-shot cap to consume and no `reply_waiters` membership on this side; what makes the delivery
one-shot is `call_state`, the wake setting `CALL_NONE` so that clause 3 refuses every later reply
carrying the same tag. **The SERVING node's receiver holds an ordinary `CAP_REPLY`.** What is
forbidden is naming a far kernel's own handle table, and nothing here does: the record lives in the
SERVING node's table (`amp::inbound_seat`), and the capability `cap_install_far_reply` seats into
the receiver's own run carries a handle in the thread pool's RESERVED BAND
(`ThreadPool::far_reply_handle`) rather than a thread handle. That band is how a far reply
capability exists without a far table being named, and `cap_reply_thread`'s first clause is what
keeps a band handle from resolving to a local thread -- the pool's `next` never reaches
`FAR_REPLY_BASE`, asserted at compile time. So `kos_reply` IS on this path, on the serving side.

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
   A held call whose caller leaves (deadline, cancel, slay) is withdrawn, as a local caller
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
4. a call whose receiver can answer none, taking no metadata or at its reply-capability bound, is
   refused through that record (`far_call_refusal`, `amp::inbound_refuse`), the receiver still
   parked, as a local call is before its pop. A receive that meets a held call it cannot answer
   refuses it the same way and goes on to the next request held. A send asks for no capability and
   is always taken.
5. `wq_pop_highest(e->recv_waiters)` takes the receiver, which carries the record on its TCB
   (`Thread::far_hold`) and is woken with the payload length truncated to its `ipc.len`, as any
   datagram is. **NOTHING IS COPIED IN THE SERVICE**: the doorbell body runs with this core's
   interrupts masked, and at `KOS_EP_MSG_MAX` one copy is the ISR-latency cost M8's P6 priced.
   Once popped the receiver is COMPLETED whatever follows: it is off its queue, so an early return
   would park it on nothing.

**The receiver lands the call in its own `kos_reply_recv`** (`far_call_land`), out of the call
slot its record holds. It snapshots the payload with interrupts open, checks the record on both
sides of that copy, then copies the private snapshot to its buffer. The record is settled under the
lock afterwards. `kos_recv_info` carries the badge the call's slot carried, which its record keeps
(`amp::Inbound::badge`), beside a `CAP_REPLY` installed for the record (`cap_install_far_reply`)
**only where the bytes landed**: a capability is disclosed only beside the bytes it answers for, which is the rule
the local rendezvous keeps by minting only after its own copy. Where no capability reaches the
receiver, for a send, a refused copy or a refused info write, the landing ANSWERS THE RECORD itself
(a `PORT_REPLY` carrying the tag, the count taken for a send landed, which releases the slot).
**A refused copy and a refused info write are ONE fault with ONE answer**: the receiver is told `-KOS_EFAULT` with `reply_cap`
reading `KOS_CAP_NONE`, a capability already installed is undone (`cap_uninstall_far_reply`), and
the record is answered `REPLY_FAULTED` (`amp::inbound_fault`). A receiver that never
lands, the slay exit and every `exit_current` included, gives the record back in `cap_teardown`,
which answers it the same way. A resynchronisation that frees the record before or during the
snapshot has already answered its caller, so the landing returns `-KOS_EPIPE` without copying a
later call's bytes or disclosing a reply capability. If it runs while the private snapshot is
copied to the user, those bytes still belong to the old call; the final record check refuses the
reply capability and returns `-KOS_EPIPE`. A peer can still overwrite a live held slot outside the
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

The cap is consumed exactly once per unpark:

| Event | Mechanism | Caller outcome |
|---|---|---|
| `kos_reply` success | consume, copy reply, wake | woken, reply bytes |
| `kos_reply` to a stale caller | consume anyway, `-KOS_ESRCH` to server | n/a (already timed out) |
| `kos_reply` on an abandoned cap whose caller is mid-call elsewhere | consume; the reply-waiter unlink misses, so complete as if gone | untouched: its live call is another server's |
| `kos_call` deadline expires in `CALL_SEND_WAIT` | timer unwinds `send_waiters`, reverts D2 | woken, `-KOS_ETIMEDOUT`, never taken |
| `kos_call` deadline expires in `CALL_REPLY_WAIT` | timer unwinds the donor list, reverts D3 | woken, `-KOS_ETIMEDOUT`; server keeps the cap |
| second `kos_reply` / bad handle | resolve fails at lookup | unaffected |
| server `handle_close`s the reply cap | `CAP_REPLY` close arm: EPIPE-wake caller, consume | woken, `-KOS_EPIPE` |
| server dies mid-transaction (fault -> exit) | `cap_teardown` hits the same close arm | woken, `-KOS_EPIPE` |
| server dies while caller still in `CALL_SEND_WAIT`, a `CAP_WAIT` or `KOS_CAP_HANDOUT` holder remaining | nothing: the endpoint can still be served | stays parked under its deadline |
| the last `CAP_WAIT` and `KOS_CAP_HANDOUT` holder goes while caller still in `CALL_SEND_WAIT` | the drop drains `send_waiters` | woken, `-KOS_ECONNREFUSED` |
| endpoint destroyed while a reply is outstanding | nothing -- the cap names the CALLER, not the endpoint | server can still reply; woken normally |
| mint fails, fastpath | fail the call `-KOS_EMFILE` BEFORE any side effect | error return, no state change |
| mint fails, slowpath (pop at recv) | wake the popped caller `-KOS_EMFILE`, recv retries | woken, `-KOS_EMFILE` |
| info-less receiver hit at recv (slowpath) | wake the popped caller `-KOS_ENOTSUP`, recv keeps scanning | woken, `-KOS_ENOTSUP` |
| server closes / loses its `WAIT` cap while `ep->server == it` | close arm clears `ep->server` + recomputes | any lingering D2 donation dropped |

The `CAP_REPLY` close arm runs the SAME full stale-resolve as `kos_reply` before waking,
which is load-bearing because a timed call can leave a stale cap behind. A teardown wake runs with
the closer `dying` and still `RUNNING`: `EXITED` is set only after `cap_teardown` returns.
`sched::wake` defers the switch for a woken caller that does not outrank the closer and ADMITS one
that does, so what makes this safe is that the sweep is RESUMABLE, not that it is uninterrupted. The
caller is off `reply_waiters` with its wait edge cleared before the wake, so a peer that runs there
walks a shorter chain and never a torn one.

## Documented limits

- **Single-level donation only.** A nested call (service A `kos_call`s service B while
  serving C) does NOT propagate C's boost through A to B. The chain walk follows the
  `WAIT_MUTEX` edge only; a `WAIT_EP_REPLY` park names its server but no walk consumes that
  edge yet. No current consumer nests calls (SPI/I2C services call no one). The revert when a
  mutex waiter stops waiting (expiry or cancel) walks the same edges and stops at the same
  place, so a mutex owner parked in a call does not lower the server it donates to until that
  server's own next recompute.
- **An UNTIMED call still parks indefinitely.** A `kos_call` of `KOS_NEVER` has no
  deadline, and an endpoint that can still be served keeps it parked, whether or not a server
  ever comes back; a finite timeout is the bounded form, and its deadline covers both phases (the wait on `send_waiters` and
  the wait for the reply). A timeout does not abort the transaction: a request a server has
  already taken stays taken, and that server still holds the reply cap.
- **A caller may be root, and an UNTIMED root park is terminal for the whole system.** A pool
  caller holding a valid `CAP_SIGNAL` on an endpoint whose receiver never takes the request is
  parked forever, and
  root is a pool thread like any other. Nothing else ends that park: root leaves
  `spawner_tag` at `KILL_TAG_NONE` so `kos_thread_cancel` refuses it `-KOS_EPERM`
  (`kernel/syscall/syscall_thread.cc`), and `kernel().live` never reaches 0 while root is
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
- **No cross-call state hold.** A reply cap lives across exactly one transaction; there is
  no bus-claim/session that spans multiple calls (a coherent multi-phase transaction is
  expressed as one call with multiple segments -- see `bus-service.md`).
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
