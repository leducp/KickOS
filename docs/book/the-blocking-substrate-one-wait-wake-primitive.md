<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# The blocking substrate: one wait/wake primitive

> The concept behind every blocking syscall in KickOS. A semaphore wait with no unit, a contended mutex
> lock, an endpoint receive -- all three park a thread and later wake it, and all
> three do it through the *same* primitive. This chapter teaches that primitive and
> the one subtle hazard it hides on a deferred-switch architecture. Points into
> `../reference/invariants.md` (the deferred-switch and switch-frame contracts) and
> the sync code (`kernel/sync/sync.cc`, `kernel/sched/sched.cc`) for the exact
> contract; [Chapter 2](kernel-model.md) (kernel model) for `IrqLock` and the scheduler, and
> [Chapter 3.5](context-switching-and-the-silicon-contract.md) for why the switch behaves differently across ISAs.

## What "blocking" actually is

A thread that waits on an empty semaphore does not spin and it does not
return. It *parks*: the kernel records that the thread is waiting, takes it off the
run queue, and switches to someone else. Later, some other thread (or an interrupt)
does the thing the parked thread was waiting for -- posts the semaphore, unlocks the
mutex, sends the message -- and the parked thread is put back on the run queue and
eventually resumes, right after the call that blocked it, as if the call had simply
taken a long time.

Every blocking operation in a kernel is this same shape: *park now, be woken later.*
The question this chapter answers is whether each blocking object should implement
that shape itself, or whether there should be one implementation they all share.

*Further reading: Tanenbaum, Modern Operating Systems, ch.2 (sleep/wakeup and the
lost-wakeup problem).*

## Why it matters: the lost wakeup

The classic bug in any park/wake code is the **lost wakeup**. A thread checks a
condition ("is the count zero?"), decides to block, and -- in the window between the
check and actually parking -- another thread changes the condition and signals. If
the signal fires before the first thread is on the wait queue, the wakeup lands on
nobody, and the first thread parks forever waiting for an event that already
happened.

The fix is always the same: the *predicate that decides to block* and the *act of
parking* must be one atomic step with respect to the waker. On a single-core kernel
that atomic step is a critical section -- one continuous `IrqLock` ([Chapter 2](kernel-model.md))
spanning both the check and the park, so no waker can run in between.

That fix is easy to state and easy to get subtly wrong, and there is one such fix per
blocking object. If a semaphore, a mutex, and an endpoint each roll their own park/wake
loop, you get three chances to introduce a lost-wakeup bug, and three places to audit
when you suspect one. That is the argument for a single primitive.

## The options

**Option A -- each object owns its blocking logic.** A semaphore has its own wait
queue and its own block/wake; a mutex has its own; an endpoint has its own. Maximum
flexibility per object, but the lost-wakeup discipline is duplicated N times and
drifts.

**Option B -- one shared primitive; every object reduces to it.** There is exactly
one way to park a thread and one normative protocol to wake it. Each object adds only
the part that is genuinely its own (what it hands the woken thread), and inherits the
tricky park/wake correctness for free.

KickOS takes Option B. The insight that makes it cheap is that a wait queue is not a
new data structure at all.

## KickOS's choice: the waitq

**A wait queue IS a list of blocked threads.** It is the same intrusive `List`
([Chapter 2](kernel-model.md)) the scheduler already uses, whose members happen to be threads in the
`BLOCKED` state. No new struct. The primitive is a *pair of operations* plus a
*normative wake protocol*.

```
namespace kickos
{
    // Park current on q and switch away. Returns when a waker has popped this
    // thread from q and readied it. Thread context only (parking from an ISR
    // has no thread identity to park). `kind` and `obj` are the wait edge: the
    // record of WHICH list this park is on, for wakers that do not hold q.
    void wq_block(List& q, WaitKind kind, void* obj);

    // Remove and return the highest-priority waiter (FIFO among equals), or
    // nullptr if q is empty. Unlinks and clears the popped thread's wait edge;
    // changes nothing else and does not schedule. Thread OR interrupt context.
    Thread* wq_pop_highest(List& q);
}
```

`wq_block` is the parking half: set the current thread's state to `BLOCKED`, detach it
from the run queue, remember which queue it is on, push it onto that queue, and call
`sched::reschedule()` to switch away. Those first two steps are in that order on
purpose. The removal reads `state` to tell a park from a priority re-seat ([Chapter 2.3](priority-inheritance-lending-urgency.md)),
which is the difference between forfeiting the rest of a round-robin slice and keeping
it, so `BLOCKED` has to be true before the removal runs. The detach then has to happen
before the queue push, because the ready list and the wait queues share one link node in
the thread control block, and the push would clobber links the removal still has to
read.

The caller must already hold the `IrqLock` that also covered the predicate -- that is
the lost-wakeup fix, and it is a *precondition* of `wq_block`, not something it does for
you.

`wq_pop_highest` is the selection half: scan the queue, pick the highest-priority
thread, and unlink it. It does **not** wake the thread, deliver it a result, or
schedule -- it chooses, and it retracts the one claim the parked thread had made about
itself.

### The wait edge, and why the pop retracts it

The queue answers "who is waiting here". Nothing in it answers the reverse question --
"given this thread, which list is it on?" -- and some wakers only ever have the thread.
A deadline expires and the timer holds a thread; a cancellation names a thread. Neither
can walk every queue in the system to find the one link to unlink.

So the park records the answer on the thread itself: `kind` says what class of wait
this is, `obj` names the object whose list it is on. That pair is the *wait edge*, and
it is why `wq_block` takes three arguments rather than one -- the queue push and the
edge must be established under the same lock, or a waker arriving from the thread side
sees a thread that is parked and claims to be nowhere.

The pop is the mirror image. Once `wq_pop_highest` has unlinked a thread, the edge is
a lie: it still names a list the thread is no longer on, and a waker that trusted it
would unlink a link that is already free. So the pop clears it, and a caller that
re-parks the popped thread somewhere else must state the new edge afresh. This is
exactly what a call/reply handoff does -- pop a caller off the endpoint's send queue,
park it again to await a reply -- and it is the reason the clearing belongs in the pop
rather than in each waker.

### The lazy at-pop scan is load-bearing

`wq_pop_highest` scans for the highest priority *at pop time* rather than keeping the
queue sorted. This is not laziness for its own sake: it is what lets a thread's
priority change *while it is parked* without any re-queue work. Priority inheritance
([Chapter 2.3](priority-inheritance-lending-urgency.md)) boosts a parked thread's priority precisely in that situation, and
because the queue is unsorted and scanned at pop, the boost is simply visible the next
time someone pops. A sorted queue would need to be re-sorted on every boost. Do not
"optimize" the scan into a sorted insert -- it would break the cheapest correct
structure for PI.

## The wake protocol: pop, transfer, wake

Waking is never a single call. It is a **three-step protocol, run under one
`IrqLock`**:

```
w = wq_pop_highest(q);   // 1. select the waiter
<per-type transfer>      // 2. hand it what it was waiting for
sched::wake(w);          // 3. make it runnable (schedules now in thread
                         //    context; defers to interrupt exit in ISR context)
```

Step 2 is the **only** extension point, and it is what makes the primitive shared
rather than forked. Each blocking object fills in step 2 with the thing it, and only
it, knows how to do:

| object | what step 2 transfers |
|--------|------------------------|
| plain word (a semaphore) | one unit or none: the woken thread's result says which, and the word's count grows only by the units no waiter takes |
| mutex | ownership of the lock, written into the lock word as the new holder's id, plus the priority-inheritance bookkeeping ([Chapter 2.3](priority-inheritance-lending-urgency.md)) |
| endpoint | the message bytes copied peer-to-peer, plus the byte count or an error status ([Chapter 8.3](endpoints-synchronous-ipc-by-rendezvous.md)) |

Pop and wake are **deliberately separate calls.** Fusing them into a single
`wake_one(q)` would leave no place for step 2, and every object that needed to hand
something over would have to fork the primitive to get it. Keeping the gap open is
what lets one primitive serve three very different objects.

### The plain word: a wait that checks the value under the lock

A semaphore keeps its count in a word of the threads' own memory, not in the kernel. A wait
that finds a unit takes it with one compare-and-swap, and a post that finds no waiter adds one
the same way. Neither enters the kernel. The kernel is needed only when a thread must park, or
when a post must wake a thread that is parked.

That split brings the lost wakeup back in a new place. The waiter reads the word in user mode,
sees no unit, and enters the kernel to park. Between that read and the park, another thread
can post. So before it enters the kernel, the waiter sets one bit of the word, the waiters bit,
with a compare-and-swap, and the wait call carries the value it has just written. A post that
finds the bit set enters the kernel instead of adding to the count. Under the lock, the kernel
reads the word again and parks the thread only if the word still holds the value the waiter
wrote. If the word changed in between, the call returns at once and the waiter reads the word
again. The check and the park are one step, as before. The only change is that the predicate
lives in user memory.

The wake carries units. A post asks the kernel to wake one waiter and to hand it one unit. In
step 2 the kernel gives each woken thread its unit, and adds to the count in the word only the
units that no waiter takes. So a post that finds a waiter never leaves its unit in the word,
where a running thread could take it first. The unit goes straight to the highest-priority
waiter.

Threads on other cores change the word in user mode at any moment, so the kernel never writes
it with a plain store. It writes the new value with a compare-and-swap, and it pops no waiter
until that swap succeeds. If the swap fails, the kernel reads the word again and starts over.

The kernel keeps no object for the word. It keeps a record, found by the word's physical
address, only while a thread waits on it, and frees the record when its last waiter leaves.
The priority-inheritance mutex uses the same records and the same wait queues
([Chapter 2.3](priority-inheritance-lending-urgency.md)). A record is one kind or the other,
and the kernel refuses a plain wait or wake on a word whose waiters wait for it as a mutex, and
the reverse.

### The status channel: `wait_result`

Some blocking calls return a value: a mutex lock reports whether the previous owner
died holding it; an endpoint receive reports the byte count or an error. The waker
delivers that value through a single per-thread field, `Thread::wait_result`, written
in step 2 (before `sched::wake`) and read by the woken thread after it resumes. The
values are **one fleet-wide namespace**, not a namespace per object type: a non-negative
value is a success payload (a byte count, or plain `0`), and a failure is the negation
of a code from the single error enum every syscall in the system shares. The mutex's
owner-died status is `-KOS_EOWNERDEAD`, the endpoint's dead-for-good status `-KOS_ECONNREFUSED`,
and they cannot collide because they are two entries in one enum. A wait on a plain word
reads it too, and its success payload is a count like any other: the number of units the
wake handed it, 1 or 0.

Per-type namespaces would have been the easier design, and they are the wrong one. The
field is shared, the wakers are shared, and the unwind paths that end a park from
outside (a deadline, a cancellation) do not know which object the thread was parked on
when they write their status into it. A private meaning for `1` on one object type is
then a meaning that some other object's waker can produce by accident. One taxonomy
removes the question by construction, and it costs nothing: the codes were needed at the
syscall boundary anyway ([Chapter 3.9](the-syscall-path-trap-dispatch-return.md)), so the park reuses them rather than inventing a
second convention that has to be translated on the way out.

There is exactly one wrinkle, and it belongs to the mutex: `-KOS_EOWNERDEAD` is
negative and still means the lock was **acquired**. [Chapter 2.3](priority-inheritance-lending-urgency.md) spends a section on why,
and on the `if (rc < 0)` that strands a mutex forever.

One rule makes this safe: **the waker writes `wait_result`; the sleeper never writes
it.** The sleeper only reads, and only after it has genuinely resumed -- which brings
us to the one hazard that is not obvious.

## The hazard: a post-block read can be stale

Here is the trap, and it is worth teaching because it is invisible on the development
host and real on the hardware.

The natural way to consume `wait_result` is to read it right after `wq_block` returns,
while still holding the lock:

```
// TEMPTING, and WRONG on a deferred-switch architecture:
{
    IrqLock lock;
    ...
    wq_block(q, kind, obj);   // park
    return current->wait_result;   // read what the waker left us
}
```

On the development host this works. There `arch_switch` is a synchronous
`swapcontext`: when `wq_block` returns, the switch has *already happened*, the thread
really did stop and resume, and everything the waker wrote before waking us
happened-before our read.

On a deferred-switch architecture (ARM, and the same class of mechanism on RX and
RISC-V -- see [Chapter 3.5](context-switching-and-the-silicon-contract.md)) it is false. There `arch_switch` does not switch; it only
*pends* the switch (ARM PendSV), and `arch_irq_restore` carries no instruction
barrier. So `wq_block` **returns on the still-current, not-yet-switched thread.** The
actual context switch fires a few instructions later, when the outermost `IrqLock`
drops the interrupt mask and the pended switch finally tail-chains in. A read of
`wait_result` performed *right after `wq_block`, still under the lock*, therefore runs
**before the thread ever parked** -- it reads the pre-block value, not what the waker
will eventually write.

This is not a data race in the usual sense; it is a control-flow surprise. The line of
C that "obviously" runs after the block actually runs before it on that hardware.

### The fix: confirm the resume, then read outside the lock

Two rules, together:

1. **Read `wait_result` outside the block's critical section**, not while still
   holding the `IrqLock` that covered `wq_block`.
2. Before reading, call `wq_confirm_resume(current, epoch)`, where `epoch` is the
   thread's `switch_count` sampled *under the lock, before* `wq_block`. It spins until
   the switch count actually advances -- i.e. until the thread has genuinely been
   switched out and back in -- so the read that follows sees the waker's write.

```
uint64_t epoch;
{
    IrqLock lock;
    ...                       // predicate + transfer setup, all under one lock
    epoch = current->switch_count;   // sample BEFORE parking
    wq_block(q, kind, obj);   // park (returns pre-switch on deferred archs)
}                             // lock released -> the pended switch can now fire
wq_confirm_resume(current, epoch);   // spin until genuinely resumed
return current->wait_result;         // now the waker's write is visible
```

The waker's side stays simple and is the same on every architecture: under the lock,
it writes `wait_result` and clears any per-thread "what am I blocked on" marker for
the sleeper; the sleeper touches neither.

The transferable lesson: on a deferred-switch kernel, "the instruction after the
block" is not a synchronization point. If you need to observe state the waker
produced, wait for the switch to have actually occurred before you look.

## Why this is enough (and not more)

One primitive, two operations, a three-step wake protocol, and one confirm-resume
barrier cover the plain word under every semaphore, priority-inheritance mutexes, and IPC endpoints without any
of them forking the park/wake path. The parts that genuinely differ -- what a mutex
does to priorities, how an endpoint copies bytes -- live entirely in step 2, where
they belong. There is exactly one lost-wakeup discipline to get right, one place where
the deferred-switch subtlety is handled, and one field for delivering a result.

A timed wait -- wake on the event *or* on a deadline -- is the sharpest test of whether
one primitive was really enough, because it introduces a second waker that arrives from
the timer rather than from the object. It needs no second primitive. The deadline goes
on the tickless timer list ([Chapter 2.1](the-time-base-a-monotonic-clock-you-can-trust.md)) alongside the queue membership, the expiry
reuses the `wait_result` channel with one distinguishable value, and the unwind is an
ordinary step-2 transfer run by the timer: retract the wait edge, deliver the timeout,
wake. What the deadline *does* cost is the discipline of keeping the two memberships
independent -- a thread on a wait queue and on the timer list is on two lists at once,
so they must not share a link field, and exactly one path may cancel the deadline, or a
park-to-park handoff will silently disarm a deadline that was meant to span both waits.

## Where to go next

- The mutex's step 2 -- ownership transfer plus priority inheritance:
  [Chapter 2.3](priority-inheritance-lending-urgency.md), *Priority inheritance*.
- The endpoint's step 2 -- the peer-to-peer message copy: [Chapter 8.3](endpoints-synchronous-ipc-by-rendezvous.md), *Endpoints*.
- Why the switch is synchronous on the host but deferred on ARM/RX/RISC-V, and the
  frame/return contracts behind it: [Chapter 3.5](context-switching-and-the-silicon-contract.md), *Context switching and the silicon
  contract*, and `../reference/invariants.md` (deferred-switch, switch-frame).
- The `IrqLock` critical-section model this rests on, and the scheduler it drives:
  [Chapter 2](kernel-model.md), *Kernel model*.
