<!--
SPDX-License-Identifier: CECILL-C
Copyright (c) 2026 Philippe Leduc
-->
# Exceptions and RTTI under memory protection

> A Chapter-7 companion (prereq: the C++ runtime chapter 0.6,
> [`whats-under-include-libc-and-the-cxx-runtime.md`](whats-under-include-libc-and-the-cxx-runtime.md),
> and the memory-protection idea of [Chapter 7](memory-protection.md)). That chapter taught *what* the C++
> runtime is made of -- three stacked libraries -- and left memory protection to
> this one: what a `throw`/`catch`/`dynamic_cast` actually touches *at runtime*, why a memory-protection unit makes it hard, and how an
> UNPRIVILEGED thread reaches all of it without a fault. For the exact contract it binds
> into the Reference: [`../reference/architecture.md`](../reference/architecture.md) (the
> region-set model -- "Memory domains" and "C++ decisions") and
> [`../reference/porting.md`](../reference/porting.md) (the RISC-V `gp` anchor).

You write `throw std::runtime_error("no")` in a worker thread, a frame or two up a
`catch` grabs it, and on the way out every local destructor runs. On a hosted desktop
this is invisible. On KickOS the worker is an *unprivileged* thread, fenced by a memory
protection unit (MPU on ARM/RX, PMP on RISC-V) into a handful of granted regions -- its
code, its data, its stack -- and a read or write one byte outside them is a hardware
fault. So the question this chapter answers is sharp: **when that thread throws, every
piece of memory the C++ runtime touches to unwind the stack and match the catch must
already sit inside a region the thread was granted.** Miss one and the throw does not
propagate -- it faults.

*Further reading: Tanenbaum, Modern Operating Systems, ch.1 (the OS as protection
boundary; user vs kernel mode) and ch.3 (memory protection / MMU-MPU). The C++ machinery
here is application of those ideas: an exception is a controlled non-local transfer, and
under protection every address it reaches is subject to the same grant check as any other
load or store.*

## What a full-C++ runtime needs at runtime

Strip a `throw`/`catch`/`dynamic_cast` down to the memory it reads and writes while it
runs. There are four things, and the split that governs everything below is **read-only
vs writable**:

- **The heap.** `operator new`, `std::vector` growth, `std::string`, and
  `__cxa_allocate_exception` (the exception object itself is heap-allocated) all carve
  from the libc arena. **Writable.**
- **The exception unwind tables.** Per-function descriptions of how to unwind each frame
  and where its landing pads and cleanups are: `.eh_frame` + `.gcc_except_table` (DWARF),
  `.ARM.exidx` + `.ARM.extab` (ARM EHABI), or `.gcc_except_table` alone (SjLj). The
  compiler emits them once, at build time; the unwinder only ever *reads* them.
  **Read-only.**
- **The unwinder's own working state.** This is the piece that surprises people. Walking
  frames and running a two-phase search-then-cleanup is not pure computation -- it keeps
  live state: libsupc++'s `eh_globals` (the per-context in-flight-exception chain,
  `__cxa_eh_globals`), the emergency pool that lets `throw std::bad_alloc` succeed when
  the heap is empty, `__new_handler`/`__terminate_handler`, and on DWARF arches the FDE
  registry (`seen_objects`/`unseen_objects` list heads plus a heap node). **Writable.**
- **RTTI `type_info`.** `typeid`, `dynamic_cast`, and the catch-type match all compare
  `std::type_info` objects; those, and the vtables that point at them, are constants in
  `.rodata`. **Read-only.**

Hold that split, because it is the whole design under protection: **the read-only two
(tables + RTTI) ride the app's code region for free; the writable two (heap + unwinder
state) must be placed, deliberately, in the app's granted data region.** Placing any of
them kernel-side makes the first unprivileged touch fault.

## Three exception models, and how each is reached unprivileged

There is no single "the exception runtime." The mechanism is a property of the
*toolchain*, and KickOS's fleet spans three of them. What matters for protection is what
each model needs *at runtime* -- specifically, whether it has writable state and whether
it must be *registered* before it works.

### EHABI (ARM) -- no registration, tables found by symbol

The Arm GNU toolchain uses the ARM Exception Handling ABI. Per-function unwind
instructions live in `.ARM.exidx` (an index) and `.ARM.extab` (overflow), and the
unwinder finds them through **linker-defined symbols** `__exidx_start`/`__exidx_end`
that bracket the index. There is **no runtime registration step at all** -- the linker
bakes the bounds in, and the tables are pure read-only data. For an unprivileged thread
this is the easy case: the tables sit in the code region (see
[`arch/arm/common/cortexm.ld.h`](../../arch/arm/common/cortexm.ld.h), the body every
Cortex-M chip script shares, where `.ARM.exidx`/`.ARM.extab` are placed explicitly in FLASH
so the app reads them via its RX code grant), and the only writable state is `eh_globals` +
the emergency pool in the app data region. This is the model on **K64F, XMC, and RP2040**.

### SjLj (RX) -- a runtime context chain, no frame registration

The RX toolchain (GCC with Renesas's GNURX changes) uses **setjmp/longjmp** exceptions. Instead of walking the
machine stack from unwind tables, each `try` region registers a context on entry (a
`setjmp`-style save) into a runtime chain, and `throw` `longjmp`s back down that chain,
consulting `.gcc_except_table` (the LSDA -- language-specific data, landing pads and type
filters) to decide where to land. Two consequences for protection: the LSDA is
**read-only** and homes in ROM (see
[`arch/rx/chip/rx72m/rx72m.ld`](../../arch/rx/chip/rx72m/rx72m.ld), which places
`.gcc_except_table` explicitly in ROM so it is not swallowed by the fixed 0x80-byte reset
vector table, and so the app reads it via its ROM code grant), and the SjLj context chain
head is **writable**. Each thread has its own chain: the unwinder keeps the head as a
thread-specific value, and the threads model keeps those values in the thread's own runtime
state at the base of its own stack block, inside the region the thread is granted. There is
**no `__register_frame`** -- SjLj has no `.eh_frame` and no FDE registry to register. This
is the model on **RX72M**.

### DWARF (RISC-V, Xtensa) -- .eh_frame plus a registration on the root thread

The RISC-V and Xtensa toolchains use table-driven DWARF unwinding: `.eh_frame` holds
frame-description entries (FDEs) that the unwinder walks, `.gcc_except_table` holds the
LSDA. Unlike EHABI, DWARF `.eh_frame` is **not** found by a magic linker symbol -- it
must be **registered at runtime** by calling `__register_frame(&__eh_frame_start)`, which
mallocs a `struct object` node and links it onto the FDE registry. On a hosted system the
C runtime's `crtbegin`/`frame_dummy` does this before `main`; a freestanding KickOS image
linked `-nostartfiles` has no `frame_dummy`, so **KickOS registers the frame itself, first
thing in the image's first thread, ahead of the image's constructors** (a weak
`__register_frame` resolved only in an image that carries the unwinder; see
[`user/src/image_start.cc`](../../user/src/image_start.cc) and the `.eh_frame` homing in
[`arch/riscv/common/rv32imac.ld.h`](../../arch/riscv/common/rv32imac.ld.h), the RV32 body
`esp32c6.ld` includes, which `KEEP`s the table in the code region and appends a `LONG(0)`
CIE terminator to stand in for the `crtend` `__FRAME_END__` that is not linked). The
registry's list heads (`seen_objects`/`unseen_objects`) and the malloc'd node are
**writable**; the `.eh_frame` table itself is **read-only**. This is the model on
**ESP32-C6**, **ESP32** and the RISC-V and AArch64 machines.

The registration *placement* is the subtle part. `__register_frame` mallocs, and malloc
finds its libc state through the running thread: where that state hangs off the thread
pointer, the pointer names nothing until a thread has been switched in, and a call from the
reset path dereferences whatever the register held at reset. The root thread is the first
code that both has a thread pointer and runs app-side, where the heap and the registry's
list heads already live, so the node it allocates is where the unprivileged unwinder will
look for it.

## Where an exception stops

### At the app boundary

Only app code enables exceptions. The kernel, its libraries and the arch layer are
compiled freestanding ([Chapter 0.6](whats-under-include-libc-and-the-cxx-runtime.md)), so their frames have no unwind tables. The kernel
enters app code only through `main` or a thread trampoline and never calls an app
callback from an interrupt handler, so every app call chain starts at one of those
entries. If an exception escapes the app's outermost frame, the unwinder's search phase
reaches a frame with no FDE or `.ARM.exidx` entry (under SjLj, the end of the context
chain) and fails there, before the cleanup phase has unwound anything, kernel state
included. It then calls `std::terminate -> abort -> kos_thread_exit`.

App code must catch the exceptions it intends to recover from. An uncaught throw from a
worker thread terminates the whole image, and no exit, not even a normal return, runs
static destructors or `atexit` handlers.

### A smaller terminate handler

libstdc++'s default `__verbose_terminate_handler` demangles and prints the exception type
before aborting. On an embedded target that pulls in `__cxa_demangle` and newlib's
floating-point formatting code, tens of kilobytes for one uncaught-exception message.

KickOS supplies a strong definition of `__verbose_terminate_handler`
([`system/cxx/vterminate.cc`](../../system/cxx/vterminate.cc)), so the linker leaves
`vterminate.o` out of `libstdc++.a`, along with its demangler and formatting
dependencies. The replacement prints the mangled type and `what()`, then aborts.
Throwing and catching are unchanged; only the message is shorter and the image smaller.

## Why a protection unit makes this hard

Without protection, all four pieces (heap, tables, unwinder state, RTTI) are just
addresses in one flat image and everything works. Protection splits the image into a
kernel side and an app side and gives the unprivileged thread reach into only its own
regions. Now the placement of every writable byte is load-bearing:

```mermaid
flowchart LR
    subgraph grants["unprivileged thread's grants"]
        code["code region (RX)"]
        data["data region (RW)"]
        stack["stack region (RW)"]
    end
    subgraph runtime["the C++ runtime touches"]
        ro["read: .eh_frame, .exidx, .gcc_except_table<br>read: type_info, vtables (.rodata)<br>execute: landing pads (.text)"]
        rw["write: the libc heap arena (a bump span)<br>write: _impure_ptr, malloc bins (newlib reent)<br>write: eh_globals, emergency pool<br>write: FDE registry heads and node (DWARF only)"]
        st["read and write: local dtors run during cleanup"]
    end
    code --> ro
    data --> rw
    stack --> st
```

The read-only tables and RTTI **already** live inside the per-app code region that is
granted read+execute, so unwinding reads them at no extra cost -- **zero additional
regions**. The trap is the writable column: if any of the heap span, the newlib reent, or the
libsupc++ globals lands **kernel-side**, the unprivileged thread faults the first time the
runtime touches it -- and the first touch is early (the reent is read by almost any stdio
or math call, the heap by the first `new`). The engineering is therefore not "add regions
for C++"; it is "make sure every writable runtime global lands in the *one* app data
region the thread already has." How that placement is expressed in the linker is the
subject of the companion chapter,
[*Where your RAM goes*](where-your-ram-goes-full-cxx-memory-floor-and-the-linker-split.md);
the invariant it must satisfy is this one.

The budget payoff: the full EH + RTTI + heap footprint costs **+0 protection regions**
on every arch. Tables
and RTTI fold into the code grant, all writable state folds into the one app-data grant.
A full-C++ thread needs the same region count as a bare freestanding one -- three (code +
data + stack), plus one per granted domain/MMIO region.

## The RISC-V gp wrinkle -- when placing app globals breaks unwinding

EHABI and SjLj reach the picture above with only linker placement; DWARF adds the boot
registration hook above. RISC-V needs one thing more, and the reason is a collision
between two mechanisms that both want the same register.

RISC-V's **small-data optimization** addresses small globals (<= 8 bytes by default) as
`gp + immediate`, relative to a single `__global_pointer$` anchor set once at boot. That
window holds the runtime's own small globals -- `eh_globals`, `_impure_ptr`, the FDE
registry heads -- and by default it links **kernel-side**, outside the app grant. The
obvious fix, "compile the app `-msmall-data-limit=0` so its globals leave the `gp` window
and fall into the app-side `.data`/`.bss` catch-all," works for the app's *own* globals
but **breaks unwinding**: a `-fexceptions` translation unit's DWARF EH references
(`DW.ref.*`, the LSDA datarel encodings) are themselves resolved `gp`-relative, so moving
them away from `gp` corrupts the lookup and `__cxa_throw` hangs in an unbounded FDE walk.
The very flag that places app globals in the granted region is incompatible with
exceptions.

The fix is to **stop fighting `gp` and move it**: keep the app compiled *with*
small-data so unwinding works, compile the **KickOS libs** `-msmall-data-limit=0` so they
emit no small-data and vacate the `gp` window entirely (this step is load-bearing, not
cosmetic: the kernel's own scheduler state -- `g_arch_current`, the CLINT doorbell -- lives
in `gp` small-data, so leaving it there and granting the window would hand an unprivileged
thread the scheduler), and anchor
`__global_pointer$` **inside** the app's granted data region. Now the single `gp` window
holds only app + C++-runtime small-data and is covered by the app grant, and it folds into the
existing app-data region at +0 protection entries. `gp` is one link-time constant, but
`switch.S` still reloads it on every dispatch under `.option norelax`: a U-mode thread can
write its own `gp`, and without the reload it would corrupt the next thread's small-data
addressing. This also rules out the tempting
"two `gp` bases, reload on the kernel<->user boundary" split: a single-image link has
exactly one `__global_pointer$`, so two runtime `gp` values would make one reference set
address wild memory. ARM and RX have no `gp` small-data model, so none of this applies to
them.

## The payoff -- one invariant across three exception models

The design collapses to a single invariant that holds on every arch: **the read-only two
pieces (EH tables + RTTI) ride the app's code grant, the writable two (heap + unwinder
state) ride the app's data grant, and a confined unprivileged thread never reaches past
either.** A worker spawned unprivileged (`kos::thread::create(cxx_worker, ...)`) can throw, catch, unwind a non-trivial local destructor,
`dynamic_cast`, and `typeid` entirely inside its own granted regions -- the same region
count as a bare freestanding thread (code + data + stack), no extra region for the
runtime.

The invariant is satisfied differently by each exception model, but the placement rule is
the same in all three:

- **ARM EHABI** (K64F, XMC, RP2040) -- tables found by linker symbol (`__exidx_start`),
  no registration, no `gp`. Read-only `.ARM.exidx`/`.ARM.extab` in the code grant, the
  writable `eh_globals` + emergency pool in the data grant. Under SYSMPU (K64F) and PMSA
  (XMC, RP2040).
- **SjLj** (RX72M) -- `.gcc_except_table` (LSDA) in ROM under the code grant, a
  writable setjmp context chain per thread in that thread's own runtime state, no
  `__register_frame`. Under the RX MPU.
- **DWARF** (ESP32-C6 / RISC-V, ESP32 / Xtensa) -- the root thread's `__register_frame`
  homes the FDE registry node in the granted heap, `.eh_frame` folds into the code grant,
  and the `gp` anchor sits in the app data region. Under PMP.

Same runtime, same four pieces of memory, three exception models, one invariant. The
distinction that makes it a *proof* and not a hope -- running the throw in a confined
unprivileged thread rather than in a thread on the unit's bypass side -- is the subject
of the companion chapter
[*Privilege is three axes, not one bit*](privilege-is-three-axes-not-one-bit.md).

## Where to go next

- The region-set model and the C++-under-MPU contract:
  [`../reference/architecture.md`](../reference/architecture.md) ("Memory domains", "C++ decisions").
- The RISC-V `gp` anchor contract:
  [`../reference/porting.md`](../reference/porting.md) (RISC-V arch).
- How the claim is actually proven (confined vs coexistence), and what "privileged"
  means axis by axis:
  [*Privilege is three axes, not one bit*](privilege-is-three-axes-not-one-bit.md).
- What the C++ runtime *is* (the three stacked libraries) and the boot-order story:
  [`whats-under-include-libc-and-the-cxx-runtime.md`](whats-under-include-libc-and-the-cxx-runtime.md).
- Where the writable floor comes from and how the linker partitions one image:
  [*Where your RAM goes*](where-your-ram-goes-full-cxx-memory-floor-and-the-linker-split.md).
- Memory protection itself: [Chapter 7](memory-protection.md), *Memory protection*.
