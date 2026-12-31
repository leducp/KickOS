<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# Adding a kernel object type: the additive recipe

> [Chapter 8.1](handles-and-the-resolve-chokepoint.md) taught how a task *names* a kernel object -- the per-task handle and the
> resolve chokepoint -- and noted that the capability table itself is frozen: adding a
> new object kind touches neither `CapEntry` nor any table operation. This chapter
> teaches the other half: the object-*side* plumbing behind resolve -- how a new
> object type is created, delegated, closed, and torn down, and how all of that is
> arranged so that adding a type is genuinely additive. It points into
> `../reference/architecture.md` ("Object model, capabilities & IPC") for the exact
> contract and `kernel/syscall/cap.cc` for the code.

## The goal: additivity that is real, not aspirational

A microkernel's value is a small, auditable trusted core. That is only sustainable if
extending the kernel with a new object, such as an endpoint or a memory grant, does
not ripple through the existing machinery. The promise is: **one pool, one refcount
array, one resolve case, and one arm in each lifecycle step.** Nothing existing changes
shape; each step merely gains a case.

The capability table delivers half of this for free ([Chapter 8.1](handles-and-the-resolve-chokepoint.md)): `CapEntry` is a
fixed 16 bytes, and `cap_lookup` / `cap_install` / `handle_close` are type-agnostic. But
a capability only *names* an object; something must own the object's storage and its
lifetime. That is the object side, and left naive it is exactly where additivity leaks.

## Why the naive shape does not stay additive

Start with a single object type, say a notification. The natural first cut hardcodes it:
the refcount-drop function asserts the type is the notification's and has one arm for it; the
delegation path bumps its refcount with an `if` on that one type. It works,
and it even predicts its own limit ("a future type reaching here without its own arm
must trap").

Add a second type and the seams show. There are three distinct places the object side
does something *per type*, and none of them is the resolve chokepoint:

1. **Reference up** -- when a capability is delegated to a child, the object it names
   gains a holder and its refcount must rise.
2. **Reference down** -- when a capability is closed or torn down, the refcount must
   fall, and the object must be freed at zero.
3. **The close-time protocol** -- some object types must *do something* when a
   capability to them goes away, before the refcount drops. A frame run does not. An
   endpoint must answer blocked senders with an error when the last receiver leaves, and a
   watch must leave the list it is armed on.

Left as scattered `if (type == ...)` tests, each new type edits each site, and the
"additive" claim quietly becomes false.

## The options

**Hardcode per site.** Simple for one type, and it is where you start. Does not scale:
every new type edits every lifecycle function, and a forgotten site is a silent
refcount bug.

**Templated / generic over the type.** Metaprogram the lifecycle over a type list.
This scales mechanically but pulls template machinery into the trusted core, and it
fights the pool design: KickOS pools are deliberately monomorphic (one concrete
`SlotPool<T, N>` per type -- see the template-discipline the project keeps to). A
generic lifecycle would either template the pools too or bridge them with type
erasure, both of which trade auditability for cleverness in exactly the code that must
stay auditable.

**Three explicit switches over the type enum.** One `switch` per lifecycle concern,
each with one arm per object type and a `default` that traps an unknown type in debug.
No templates; the pools stay monomorphic; the trusted core stays a flat, greppable set
of cases.

## KickOS's choice: three switches

KickOS localizes all per-type object plumbing into three functions, each a switch over
the small `CapType` enum:

```
// Reference up. Called from the delegation site for ANY type -- no per-type test
// at the call site anymore. (Carries the delegated rights, which most types
// ignore; a type that gates state on a right, e.g. an endpoint counting its
// receivers, reads it here.) FALSE refuses: a counter is at its ceiling and
// NOTHING moved, which the caller reports as -KOS_EOVERFLOW.
[[nodiscard]] bool obj_ref_inc(CapType type, int obj, uint8_t rights);

// Reference down. Called for a close and for the sweep of a task that ends.
void obj_ref_drop(CapEntry const& e);

// The type-specific release protocol, run BEFORE the ref drop. It never refuses.
// `top` notes the highest thread it wakes.
void obj_release_protocol(Task const* closer, CapEntry& e, Thread** top);
```

Each is a switch whose arms are the object types, with a debug-trapping `default`:

```
void obj_ref_drop(CapEntry const& e)
{
    Kernel& k = kernel();
    switch (static_cast<CapType>(e.type))
    {
    case CapType::CAP_ENDPOINT:
    {
        int const idx = obj_ref_last(k.endpoints, k.endpoint_refs, e.obj);   // -1 unless the last ref
        if (idx < 0)
        {
            return;
        }
        k.endpoints.free(e.obj);
        return;
    }
    // ... one arm per counted type, each the same three steps ...
    default:
        KICKOS_ASSERT(false);   // unknown type: loud in debug, safe leak in release
        return;
    }
}
```

The debug trap matters: an object type that reaches a lifecycle switch without an arm
is a programming error, and it should fail loudly in development. In release the
`default` simply returns, which *leaks* the object rather than freeing the wrong one --
the same "rather miss than corrupt" instinct the ISR fail-safe follows in [Chapter 8.1](handles-and-the-resolve-chokepoint.md).

With the switches in place, the delegation site loses its per-type test entirely: it
calls `obj_ref_inc(type, obj, rights)` unconditionally, and delegation is type-agnostic
forever.

## The close protocol runs before the ref drop

`obj_release_protocol` is the extension point most easily overlooked, and its *ordering*
is a contract. A close by any thread of the task, and the sweep of the table when the task
ends, release an entry the same way:

```
entry_release(task, index, entry):
    detached = copy of *entry
    empty the slot                // bump cap-gen: the handle is stale from here on
    obj_release_protocol(task, detached, &top)
    obj_ref_drop(detached)
    settle(top)                   // the scheduler pass comes last
```

- **The slot goes first.** The table is shared by the threads of the task, and the last step
  may let one of them run. It must find the slot free and the handle dead.
- **The protocol comes before the reference drop**, because it needs the object.
- **The switch comes last.** The protocol may wake a thread, or take back the priority a
  server was lent through what the task closes. That server may pass a loan on, so the thread that
  loses one may be the caller itself, with nobody woken: the release always ends with a scheduler
  pass. A caller that is ended at that point leaves nothing half done.

The protocol never refuses a close: once it has run, the handle is gone.

A frame run's arm is simply `return`, with no protocol. That empty arm is the proof the
hook costs nothing where it is not needed: a type that has no close-time work pays one
`return`.

## The refcount discipline: wake, never strand

The reference count is a **global** property of the object slot ([Chapter 8.1](handles-and-the-resolve-chokepoint.md):
possession is per-task, liveness is global). Its discipline:

- **create** sets refs to 1 and installs a full-rights capability into the creator's
  table
- **delegate** increments (a new task gains a named reference)
- **close / teardown** decrements
- the object is freed when refs reaches **0** -- the last holder's close

The one dangerous case is freeing an object while a thread is still *parked* on it (on
its wait queue). Freeing the slot out from under a blocked thread would leave that
thread linked to reclaimed memory -- a strand.

It is tempting to argue that this cannot happen, because a parked thread holds a capability
to what it waits on. That is not true: another thread of its task can close that capability
while it waits. So the rule is **wake, then free**: the close protocol of a type whose
objects have waiters ends the waits that nothing can serve any more, each with an error, and
the reference drop then finds the queues empty.

```
X_ref_drop(obj):
    decrement X_refs[obj]
    if X_refs[obj] == 0:
        KICKOS_ASSERT(no thread is parked on this object)   // the protocol woke them
        free the pool slot
```

For an endpoint, the last capability that can receive wakes the parked receivers with
`-KOS_EBADF`, and the last one that can receive or hand that right out wakes the parked
senders with `-KOS_ECONNREFUSED`. For a notification, the last capability that can wait wakes
the parked waiters with `-KOS_EBADF`.

## The recipe, in full

Given the three switches, adding a new capability type `CAP_X` is exactly:

1. **A pool and a refcount array** (in the kernel instance): a monomorphic
   `SlotPool<X, KICKOS_MAX_X>` plus a parallel `uint8_t x_refs[KICKOS_MAX_X]`.
2. **A config knob** `KICKOS_MAX_X`, board-overridable so tiny targets can shrink it.
3. **An index helper and three arms** in `cap.cc`: `x_index_of`, plus one arm on each
   of the three lifecycle concerns (the close protocol's may be an empty `return 0`).
   The reference-up arm is not written inside `obj_ref_inc` itself: it goes in the small
   locator that arm-per-type *finds the counters* a capability of that type moves, and
   both the bump and its undo are then written once over whatever the locator returned.
   That is the same additive shape with one extra guarantee, that an increment and the
   unwind of a partly-taken batch cannot drift apart, or move one of an endpoint's two
   counters without the other.
4. **One resolve case** in `cap_resolve_e` ([Chapter 8.1](handles-and-the-resolve-chokepoint.md)): `if (want == CAP_X) return
   pool.resolve(...)`.

Nothing existing changes shape. This is the endpoint
([Chapter 8.3](endpoints-synchronous-ipc-by-rendezvous.md)) and each type after it landing
as one instance of the same recipe.

Two guardrails are worth writing down because they bite silently otherwise:

- **The refcount is `uint8_t`, and the bound is enforced at RUNTIME, not by an assert.**
  The most references an object can accrue is one per possible holder, so the naive bound
  is the task pool size times a table width. Do **not** weld that product into a
  `static_assert`: it is a worst case nothing approaches, it omits the
  kernel's own console reference, and stating it correctly ties two provisioning knobs
  together tighter than the runtime needs. Instead the ONE increment site refuses:
  `obj_ref_inc` returns false at `UINT8_MAX` and the caller reports `-KOS_EOVERFLOW`,
  so a board that raises a knob gets a refusal it can diagnose rather than a build it
  cannot ship.
- **`obj_ref_inc` carries the rights** even though most arms ignore them. A type whose
  object holds a count of holders-with-a-particular-right (an endpoint tracking its
  receivers -- [Chapter 8.3](endpoints-synchronous-ipc-by-rendezvous.md)) reads the rights here; the delegation site already has them
  in hand, so it is a signature detail, not a new lookup.

## The degenerate case: a capability with no object

All four steps assume the type *has* an object. Two of KickOS's types do not, in
different degrees, and what the recipe does with them says more about its shape than
the ordinary cases do.

**A type whose `obj` names something that is not a pool slot.** An address-space
capability names the *domain* of a task by a generational handle, and holds no reference on
it: a task's death takes its space away whoever still holds a name for it. There is no pool of
address spaces and no refcount array, so steps 1, 2 and 4 do not apply. Its three arms are
therefore: reference up, nothing; reference down, nothing; close protocol, nothing. The
generation in the handle is what makes that sound: a name kept past the task's death resolves
to nothing.

**A type with no object at all** is the limit of that same direction, and arriving there
is a signal rather than a milestone. If `obj` is unused, nothing is allocated, nothing
can be freed, there are no waiters and no close has any work to do, then
steps 1, 2 and 4 vanish and all three of step 3's arms are a bare `return` -- at which
point the entry is a rights byte and a type inside an eight-byte struct, and the honest
question is what it is doing in the table at all. A capability table earns its cost by
naming things whose liveness a holder could otherwise get wrong. State that names
nothing is just state, and belongs on the thread; axis-3 authority is where that
argument is made in full (Chapter 7.4,
*[Privilege is three axes, not one bit](privilege-is-three-axes-not-one-bit.md)*).

Two details make a poolless type a variant of the recipe rather than an exception to it.

**An empty arm must be written out, not left to the `default`.** The `default` asserts,
and that assertion is load-bearing: it is what catches a type somebody added to the enum
and forgot to wire up. A poolless type falling through to it would trip a debug
assertion on every close of a perfectly correct capability. So "there is nothing to do
here" and "nobody wired this up" have to be *different* answers, even though they behave
identically in release. That is the general rule for any trapping `default`: **a
legitimately empty case has to state its emptiness, or the trap stops meaning
anything.**

**A poolless type needs its own resolve arm, behind the same type test.** The chokepoint turns a
validated handle into an object, and for this type the object is found by another route than a
pool. The type test in front of it is the whole safety argument, and it is not a formality: `obj`
is a number, so a reader that skipped the test and treated a domain handle as a pool index would
not fail -- it would name an unrelated live object. The type test is what makes reinterpreting the
field sound.

So the recipe generalises by one word: *at most* one pool, one refcount array, and one
resolve case. The three switches are the invariant; the pool is the common case.

## Where to go next

- The naming side this completes -- the handle, resolve chokepoint, and boundary vs
  detector: [Chapter 8.1](handles-and-the-resolve-chokepoint.md), *Naming a kernel object*.
- Why axis-3 authority is not in the capability table at all, and what test to apply
  before putting anything in it: Chapter 7.4,
  *[Privilege is three axes, not one bit](privilege-is-three-axes-not-one-bit.md)*.
- An instance of the recipe with a real close protocol: Chapter 8.3,
  *[Endpoints](endpoints-synchronous-ipc-by-rendezvous.md)* (the broken-pipe close
  protocol). A mutex is not an instance at all: it is a word in user memory with no kernel
  object, so it needs no close and no refcount (Chapter 2.3,
  *[Priority inheritance](priority-inheritance-lending-urgency.md)*).
- The exact refcount, delegation, and teardown contract:
  `../reference/architecture.md` ("Object model, capabilities & IPC") and
  `kernel/syscall/cap.cc`.
