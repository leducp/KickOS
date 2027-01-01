<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# The kernel console

> Reference (code-synced): how the console works *as built* and the invariants a
> change must not break. The how-&-why narrative belongs in `../book/`; this page is
> the exact contract.

## What it is, and what it is not

The kernel console is a **write-only debug facility**: the banner, `kprintf` /
`kputs`, panic and fault reports, and, while no console driver has the device, userspace's output
(`stdout: kernel`, and the raw `kos_kconsole_write` syscall).
It is the standard microkernel *exception* -- a minimal, kernel-owned output path
that must work during bring-up, in a fault, and before any driver exists. It is
**not** a general device driver: a userspace console driver is a separate thing that
takes the peripheral as a capability (see
[architecture.md](architecture.md), "Object model, capabilities & IPC" ->
"Console device handover"). Keep that
distinction -- much of the design below exists to protect the *debug* console's
"always works, even while dying" guarantee.

**The console is the kernel's while no userspace driver holds it.** From the publish on, standard output
goes to the driver, and the kernel console refuses a user write with `-KOS_EBUSY`. Once the driver has
died and the kernel has the device back, any thread may write to the kernel console with
`kos_kconsole_write`, until the next publish. After a panic it may not.

**Standard output follows the driver, then the kernel.** Between a driver's death and its restart, a
write to standard output waits for the restarted driver. When the driver is gone for good (its task has
ended and nobody can start another one on its endpoint), standard output goes back to the kernel console:
a writer that waited writes its bytes there, and so does every later one. So a system whose console driver
is out of restarts still prints.

This is the system's standard output, the one of every task that was given none of its own ("A task's own
standard output").

## The user's console contract

A task writes its standard output through `KOS_CAP_STDOUT` with `kickos::stdout_write`
(`<kickos/sys/emit.h>`), which `write(1)`, `printf` and `kos_print` all use. The contract is the
same whatever serves it:

- **A blocking write blocks** until every byte is taken, as a pipe's writer does, and ends early
  only at its own cancel or kill, or at a refusal. It has no deadline: a driver that neither
  receives nor ends, a dead one the init can still restart, or a kernel console whose transmitter
  never drains, holds it for as long as that lasts. The refusals: `EFAULT` for a buffer the kernel cannot read,
  `ECANCELED` for a writer cancelled while it waited, `EBUSY` for a standard output of the kernel console
  while a console driver has the device, and
  `EPIPE` or `EINVAL` where the route behind `KOS_CAP_STDOUT` refused the message. A write to a standard output of the
  task's own is refused `ECONNREFUSED` once nobody serves it.
- **A non-blocking write never waits.** With `O_NONBLOCK` set ("Non-blocking stdout") a write that
  would wait returns the bytes that went, or -1 with `errno` `EAGAIN`.
- **The atomic unit is one chunk.** A write of at most `KICKOS_KCONSOLE_CHUNK` bytes
  (`<kickos/diag.h>`: 128, or `KICKOS_DIAG_LINE_MAX - 1` where a board sets that line bound
  lower) reaches the wire whole beside every other writer's; a longer one may meet another
  writer's bytes at a chunk boundary.
- **A writer killed in a write leaves nothing held**, and the next writer goes on.

## A task's own standard output

A composition may send what one task prints to a service in place of the system's standard output:

```yaml
stdout: /svc/console

tasks:
  - name: console
    program: uart
    args: [/dev/uart0, /svc/console]
    devices: [/raw/console]
    watches: [/dev/uart0]
    serves: /svc/console
    priority: 12

  - name: log
    program: my_log
    serves: /svc/log
    priority: 6

  - name: motor
    program: motor
    stdout: /svc/log
    priority: 8
```

Here `motor` prints to `log`, and `log` prints to the console, as every task does that states no `stdout`. The program
does not change: `printf`, `std::cout`, `kos_print`, `write(1)` and `kos_console_flush` all follow it.

The path is one that any task of the file serves, above or below, as for a path in `uses`. The service takes "The two protocols a published console endpoint
carries": each write is a plain send of up to `KOS_EP_MSG_MAX` bytes, and a flush is a call. The programs `uart` and
`usbcon` serve them, and so may a program of yours. The badge carries the right `write` and the client's number
among the uses of that path, so a service can tell its writers apart. The `i2c` and `spi` programs take no plain
send, so the tool refuses them here.

A write waits for the service, at its first start and at a restart, as for the console's. Once nobody can serve the path any more a
write is refused, `ECONNREFUSED`, and goes nowhere else: not to the system's standard output, and not to the kernel
console. A flush is refused the same way. The task itself runs on, and its restarts are those its `restart`
gives it.

A program that creates a task itself passes an endpoint in `kos_task_params.stdout_cap`. It holds `KOS_CAP_SIGNAL` and
`KOS_CAP_TRANSFER` on it. The new task gets a copy that can only send, as its `KOS_CAP_STDOUT`, and cannot close it. The copy
counts in that task's ENDPOINTS budget and takes none of its other indices. A task does not inherit the
standard output of its creator: with `stdout_cap` 0 it has the system's.

The kernel's own output never goes there: its fault records and its panics go to the console, whatever the
failing task's standard output is.

## The pipeline

```mermaid
flowchart TD
    src["kprintf, kputs, kernel code (kprintf formats into a 256 B stack buffer)"]
    src --> kw["kconsole_write: the frontend, fans out to the compile-time backends"]
    kw -->|"RTT (CONSOLE=rtt or both)"| rtt["memcpy into the SEGGER control block, under IrqLock until PANICKED"]
    kw -->|"chip (CONSOLE=chip or both)"| chip["RAW bytes, the CRLF expansion happening at the device end"]
    chip --> emit{"console_emit, THE ownership guard: g_console_state? (the ownership axis, checked FIRST)"}
    emit -->|USER_OWNED| drop["DROP: a userspace driver owns the UART, and RTT still carries it. A fault record goes to the driver, see 'A fault record while a driver owns the console'"]
    emit -->|RECLAIMED| sync["console_write_line_owned (a driver death took it back)"]
    emit -->|PANICKED| polled["the polled writer, no lock (a panic took it back, uncounted)"]
    emit -->|KERNEL_OWNED| ins{"console_tx_insert_line(buf, n, CRLF)"}
    ins -->|"!= 0"| ring["the line is in the ring, return"]
    ins -->|unarmed ring| unarmed["console_write_line_owned, no drain to race (before the ring is armed, and once a publish or a panic disarmed it)"]
    ins -->|refused| refused["the line does not go out and the answer is 0 (a fault record's line then waits for room in its thread's own fault stub: kconsole_record_wait)"]
    ring --> leave(("then the bytes leave"))
    leave -->|on a backend with a TX interrupt| isr["drain ISR: console_tx_isr"]
    leave -->|on a backend with none, a negative irq_line| prod["producer drain: drain_in_producer, by each producer until its own line has left"]
```

Source: `kernel/init/console.cc` (frontend + routing + panic), `kernel/init/console_tx.cc`
(the ring + drain + arming), `lib/include/kickos/console_tx.h` (the seam), and the
per-chip backends under `arch/*/chip/*`.

## The frontend: `kconsole_write`

`kconsole_write` fans out to every **compile-time-enabled** backend (`KICKOS_CONSOLE`
= `chip` | `rtt` | `both`, lowered to `KICKOS_CONSOLE_CHIP` / `_RTT` by CMake):

- **RTT** (`lib/rtt.cc`, channel 0) is a `memcpy` into a RAM control block that a
  debug probe drains; it is written under a short `IrqLock` because the same ring
  is touched from thread/ISR/fault contexts. It is arch-neutral (nothing Cortex-M
  in it). Channel 1 of the same block carries binary telemetry -- see
  [telemetry.md](telemetry.md).
- **chip** is the UART path. On MCU builds `'\n'` is expanded to `'\r\n'` here
  (`KICKOS_CONSOLE_CRLF`, off on the sim so the TAP stream stays raw); each
  resulting chunk goes through `console_emit`.

RTT and the UART are **separate transports** and can both be enabled -- RTT is not
a UART tee. Note that RTT needs a debug probe attached, so it is a
dev/bring-up transport, never the sole panic path in the field (see "The contract").

## The routing guard: `console_emit`

A user write is admitted in `KERNEL_OWNED` and in `RECLAIMED`. Otherwise it is refused `-KOS_EBUSY` under the same masked read that counts a writer, before it reaches the device or
RTT, so a publish racing it hands the device over with no user byte behind it. The writer admitted in
`RECLAIMED` is counted as any other, so the next publish waits until it has left the device. That holds after a
panic too, on a board that never published: the panic takes the console for the kernel's lines
alone.

`console_emit` is the **single choke point** that decides where output goes. It first
consults the **ownership axis** `g_console_state` (who owns the UART TX register),
because in the middle value the kernel must touch the device on *no* path at all:

```
a user write  ->  REFUSED -KOS_EBUSY in every state but KERNEL_OWNED and RECLAIMED, under the same read
USER_OWNED    ->  DROP: the kernel touches nothing (RTT still carries the bytes)
RECLAIMED     ->  console_write_line_owned (a driver death, or the system's end with a record
                  held, reclaimed the UART -> polled only)
PANICKED      ->  the polled writer, without the lock (a panic reclaimed it for good; the
                  writer is not counted, since no publish leaves PANICKED)
KERNEL_OWNED  ->  console_tx_insert_line  (the ring's insert)
```

`arch_in_isr()` is NOT a condition here. It stood for "this context may not wait", which was
true of the burst producer the ring once had and is not a rule about buffering:
`console_tx_insert_line` never waits under its lock.

`g_console_state` starts `KERNEL_OWNED` (every board that never hands over stays here
until a panic); a publish moves it to
`HANDING_OFF` from any state and drains the in-flight chip writers, the start of the driver's task flips
it to `USER_OWNED`, a hand-over undone puts back the state the publish found, its ring disarmed; and a
panic flips it to `PANICKED` **from any prior state, `KERNEL_OWNED` included** -- the axis records a publish, never whether the device is garbled, and a
thread granted the console window can wreck the channel without ever publishing. See
[architecture.md](architecture.md), "Console device handover".

**Every line the ring accepted before a publish goes out before the driver has the UART.** The
move to `HANDING_OFF` gives up the ring under the same `IrqLock`, and giving it up flushes it
(`console_tx_deinit`): its bytes are in the device's transmitter before `USER_OWNED` is stored. A
line the ring refused was never accepted, so it is not among them: a kernel line is lost, and a
user writer waiting for room is woken by the publish and refused.

`HANDING_OFF` lasts from the publish to the start of the driver's task. It refuses
NEW chip writers while leaving the UART the kernel's, so a writer already counted in the
in-flight bracket can finish on a device it still owns. Flipping `USER_OWNED` in the same
masked region as the ring teardown instead makes an in-flight chunked writer resume, find
the device no longer the kernel's, and drop the rest of its message with nothing said.

The load-bearing invariant of the whole design is **line atomicity**: a reader parses lines,
so bytes from two producers inside one line destroy it while whole lines in any order stay
legible. `console_tx_insert_line` copies a whole line under one `IrqLock` or refuses it, and a
refused line DOES NOT GO OUT, so nothing writes at the device beside a running drain. A panic
still takes the polled path: the system stops afterwards, so a line left queued is a line nobody
reads.

**Across cores, the speaker is the device owner, not the CPU.** SMP cores in one kernel
insert normal lines into one ring; one drain sends its bytes. Kernels share no UART: an own-image
AMP node's kernel drives the UART its partition gives it, or none ("An AMP node's console").

**Inside one node, a line is one context's until it ends.** Every console written polled keeps
one context's line whole this way, the reclaimed console and an unarmed ring included (clause
2). Another thread's write waits for that line, parked until it ends, and a task that set O_NONBLOCK is answered
`-KOS_EAGAIN`. **The end of a user's line gives the next one to the highest writer that waits, the first of
equals** (`line_release`, `kernel/init/console.cc`): a writer at its priority or below, the one that just
wrote included, waits until it has had its line, so a task that prints without a pause does not keep out one at
its priority or above. A higher writer that comes meanwhile goes first. A kernel line that finds the
line taken, an interrupt's included, is dropped, as a line the ring refuses is. A holder killed
mid-line gives the line up at its exit. A panic writes regardless.

The ring is therefore MULTI-producer, and the exclusion is the lock rather than a structural
claim about callers. What the ring buys over the locked writer is the SHAPE of the masked
window: a copy instead of a transmission. That is why the ring's size is derived from the line
bound (below) and never set. No path writes a line at the device under that lock while the ring
is armed.

## An AMP node's console

In an own-image AMP partition no kernel owns a UART by default. The integrator gives each node's
kernel one in `CONFIG_KICKOS_AMP_CONSOLES`, one entry per node in node order, `/raw/uartN` or
`none`, and `genconfig.py` refuses a UART named for two nodes. A node's kernel output, its banner,
fault records and panic included, goes to its own UART, or nowhere when its entry is `none`
(`KICKOS_CONSOLE_CHIP` and `KICKOS_CONSOLE_RTT` are then 0 in that image, so no path of its
kernel touches a UART, and no node's kernel touches another node's UART, its bring-up included).

**A kernel prints `KickOS: node <n> stopped` when a peer's kernel has stopped**, once a peer
(`endpoint_far_stopped_say`). The doorbell interrupt that ended the calls parked on that peer prints it, with
the kernel lock released, as an interrupt's record line (`kconsole_isr_record`): queued whole in the
kernel's ring, or held for the driver of a published console, and it never waits for the device. A peer
that stopped before this node booted is printed as this node opens its ports, after the banner. A line a
full ring refuses is offered again once the TX interrupt has made room, ahead of the waiting writers, and
at the next doorbell. Elsewhere only a later doorbell offers it again: on a published console whose driver
holds too many lines, on a reclaimed one, and on one with no TX interrupt. The stopped peer rings no more, so
between two nodes such a line is lost. The calls to that peer answer `-KOS_EPIPE` and the watches on it are raised all the same. A kernel whose
entry is `none` prints nothing, as for its other lines: it does not use its tasks' relay, which may be on the
node that stopped.

**Node 0's kernel prints `KickOS: node <n> has no image, its core stays off`** as it boots, for each node that was
never loaded. No node prints that such a node stopped.

A node's tasks write their own UART, or another node's console as an ordinary cross-node service:

- The owner node's composition runs the stock relay, the program `amprelay`
  (`system/service/amprelay/`), serving a port the partition names for that node. It receives each
  message and writes it in one write on its own standard output. A call, a console request such as
  `kos_console_flush`'s drain, it makes again as a call on that standard output and answers with what
  that answered, empty where it was refused; it ends with status 1 once its port refuses a receive.
- The writing node's composition names that port as its standard output, `stdout: /amp/N`; the
  host tool refuses a port this node serves or no other node does, and a node's standard output
  that reaches no console: `stdout: kernel` on a node whose entry is `none`, or a chain of relays
  that loops or ends there. The kernel points the standard output of every thread at the far
  endpoint at boot (`cap_stdout_far_seat`), touching no console state. A console published on that
  node takes its place: a writer waiting for the peer's answer still gets it, and its next chunk goes
  to the console. A writer waiting for a slot of the peer's ring is not woken by the publish: it goes
  to the console once the peer frees a slot, so a peer that never does holds it. No composed system
  reaches either case: `stdout` names one thing, and only the task it names takes the console.
- A write is then far sends of up to `KOS_EP_MSG_MAX` bytes each, and a far
  send is a rendezvous: each returns only once the relay has received it, after waiting for a slot
  of its port's lane of the call ring toward the owner where that lane is full
  (`ipc-call-reply.md`), so nothing is lost and a writer's `write` returning means the relay holds
  its bytes. A cross-node rendezvous cannot complete without waiting, so a non-blocking writer is
  always answered `EAGAIN`. A send the peer's ring refuses ends the write with `EPIPE`, a ring that
  moved back under it or an owner whose node stopped, or `EINVAL`. The atomic unit stays one chunk: the relay writes a message in
  one write, so a message longer than `KICKOS_KCONSOLE_CHUNK` can meet another writer's bytes at the
  owner console's chunk boundary.
- The relay forwards under its own badge, its standard output holding `write` alone, so a
  forwarded request that needs `read` or `control` is refused by the console and answered empty.
- The relay runs at the priority its composition gives it. A relay that never runs, starved or
  stopped, leaves its blocking writers waiting, as a pipe nobody reads does. The relay is one
  writer: while the owner's console is dark and can still be restarted, its own write waits, and
  every far writer waits behind it.
- An unbuffered standard output writes byte by byte, and each byte is then a cross-node
  rendezvous through the relay. newlib-nano's stdout is unbuffered on a node with no heap for its
  stream buffer. This is the integration's choice, not a kernel or libc matter: the common shape
  gives each node a UART of its own, and otherwise the writing node's composition declares a heap
  or its application buffers its own output (`setvbuf`).

The in-tree partitions show both shapes: `qemu-arm64-amp2` gives each node a PL011, and
`qemu-arm64-amp3`, `qemu-riscv64-amp2`, `pizero2350-amp2`, `esp32c6-wroom-amp2` and `milkv-duo-amp2` give node 1 none,
its tasks writing through node 0's relay on port 6.

## The buffered path (multi-producer ring)

The ring decouples a write from the UART bit rate. The polled alternative busy-waits
on the TX-ready flag -- telemetry measured that as the single largest on-CPU cost
(~879 us per burst at the K64F FEI clock). The buffered producer instead copies and
returns; the bytes leave later, in an interrupt.

- **Producer** (`console_tx_insert_line`, any context): under `IrqLock`, count the bytes the
  line needs once `\n` is expanded, refuse if they do not fit, else copy the line into
  `[head, ...)` expanding as it goes, publish the new `head` and enable the TX-empty IRQ
  ("prime the pump"). Returns immediately -- the caller's cost is a copy, not the
  transmission.
- **Consumer** (`console_tx_isr`, ISR context, bound to the chip's TX line via
  `irq_attach`): push ring bytes while a HW TX slot is free; when the ring drains
  to empty, disable its own TX IRQ. A chip whose console has no TX interrupt reports
  `irq_line < 0` and is drained instead by `drain_in_producer`, in the producer's own
  context, by every producer until its own line has left. Each byte is taken and pushed
  under the lock into a slot found free there, so producers drain one ring in order and none
  holds a byte across a preemption; only the wait for a slot runs with the lock open. An
  interrupt's record line there sends the bytes that find a slot free and waits for none: the
  rest goes ahead of the next producer's line.

**Why the lock is brief, and why it is correct.** The drain ISR runs at
`PRIO_DEVICE` (0x30). `IrqLock` raises `BASEPRI` to 0x20, which masks everything
numerically >= 0x20 -- including the TX ISR (`arch/arm/armv7m/regs.h`). So the
producer's "publish head + enable IRQ" is atomic with respect to the ISR's "drain
to empty + disable IRQ": either the ISR's empty-check happened before the publish
(then the producer's enable re-arms it) or after (then the ISR sees the new bytes
and keeps draining). **No lost wakeup.** For an insert the lock is held
for the copy plus a pointer store and one bit -- microseconds bounded by the ring
size, not the ~22 ms a 256-byte transmission used to hold. The copy is inside the
lock, not outside it: that also serialises concurrent *thread* producers, which the
single-producer argument alone would not cover: the ring takes a line from any
context, so its producers are many and only the lock orders them.

**Overflow policy: DROP, not stall and not a fallback write.** A line the ring cannot
take does not go out, and `console_tx_insert_line` answers zero so the caller knows.
The reason is that the alternative is unavailable rather than merely slower: the drain
is already a writer at the device, so a producer writing the refused line there itself
puts a SECOND writer on the wire and the two interleave mid-line. No locking discipline
around the fallback fixes that, because the interleaving is between the fallback and a
drain that is not holding the lock. A kernel line is lost to it; a user writer and a fault
record's line wait for room instead, as below.

**A fault record's line waits for room, bounded.** A thread-fault record (`kprintf_record`) on the
kernel's own console is refused by a full ring like any line, and nothing of it, or of the lines
queued ahead of it, is written at the device by the refusal. The dying thread waits instead, in
its own fault stub, with interrupts open and no lock held (`kconsole_record_wait`): on a backend
with no TX interrupt it drains the ring itself until the line fits, and on one whose TX interrupt
drains it, it sleeps on the console until that drain has freed the line's room. It then offers the
line again (`kprintf_record`), which RTT, where the build has it, carried on the first offer
only. Each line's wait is bounded: once 50 ms pass with no byte leaving the ring, the channel is
wedged and the line is dropped, so a dead UART costs a dying thread one stall window per line and
never keeps its task alive. The line is also dropped where waiting would wait on the dying
thread's own task or a thread of that task holding the console's registers, and where the thread
is cancelled while it waits.

**This is a trade against "always works, even while dying".** A record line no longer forces its
way past a full ring, so it can now be lost where it used to reach the wire: behind a wedged
channel, under a cancel, or behind its own task. The dying thread's task also lives on while it
waits, at most one stall window per line on a wedged channel. In exchange no task's output can
make the kernel mask interrupts for the wire time of a record line, which it used to for up to
twice a record line's length at the console's baud. Panic output keeps its guarantee:
`kpanic_enter` still masks, flushes the ring in order and writes polled.


The kernel console is a DEBUG facility, so a line lost to pressure is lost and nothing counts it.
The USER path is different: `kos_kconsole_write` splits a write into chunks, waits where the
console cannot take a chunk yet (below), and STOPS at the first byte the console refused and
returns how much landed, in the shape of `write(2)`, or `-KOS_EBUSY` while a console driver has the device.
Carrying on past a refusal would put a hole in the middle of a line whose tail arrived, which is
worse than losing the line.

**The one copy of the userspace policy is `stdout_write` (`<kickos/sys/emit.h>`)**: the TAP harness,
`kos_print` and libc's `_write` all write through it, so `kos_print` blocks where `write(1)` would
and, for a task that set O_NONBLOCK, stops where it would wait. `stdout_write` sends on capability
0, and a receiver taking fewer bytes than a chunk, none included, is offered the rest again there:
the rendezvous consumed the receive, so the next send parks until the driver receives again and the
retry never spins. An empty `KOS_CAP_STDOUT` (`-KOS_EBADF`) is a standard output of the kernel console,
which takes the line while the kernel has the device and refuses it `-KOS_EBUSY` otherwise.
`KOS_CAP_STDOUT` is one entry of the kernel's for every task that has no standard output of its own (`stdout_entry`,
`kernel/syscall/cap.cc`), held in no task's table: no holder may close or narrow it
(`-KOS_EPERM`), it counts in no task's ENDPOINTS budget, and it names the published endpoint until the
next publish moves it or that endpoint is dead for good. `kconsole_write_all`, the
entry for a writer that starts at the kernel console, sends to `stdout_write` what the kernel
console refused with `-KOS_EBUSY`.

**A refusal ends the write, as `write(2)` ends.** Any other answer of the send, and any refusal of
the kernel console, stops `stdout_write` where it stands: it reports the bytes that went and that
error, and the bytes after them are not counted taken. No refusal falls back to another route.
That covers a buffer the kernel refuses (`-KOS_EFAULT`), a
writer cancelled while it waited (`-KOS_ECANCELED`), a published console refusing a standard output
of the kernel console (`-KOS_EBUSY`), and a far send the peer's ring refused (`-KOS_EPIPE`,
`-KOS_EINVAL`). libc's `_write` returns the count where any byte went, else -1 with `errno` from
the kernel's error (`EBUSY`, `EFAULT`, `ECANCELED`, `EPIPE`, `EINVAL`, `EAGAIN` for a
would-wait). `kos_print` returns nothing and does what the one writer does.

**newlib keeps the error.** A refused write sets the stream's error flag, and newlib's `printf`
family answers `EOF` while it is set, until the app calls `clearerr(stdout)`; `puts` and `fputs`
do not read it. The bytes of the refused write are gone. A later `printf` still reaches it on a line-buffered stdout and on nano's
unbuffered one, but on the full profile's unbuffered stdout it writes nothing until
`clearerr(stdout)`.

**A full ring makes the user writer wait in the kernel, as a pipe's writer waits.** On a backend
with no TX interrupt the writer drains the ring itself, synchronously, sending the queued bytes
ahead of its line until the line fits and never more than the line needs, then its own line: a
writer above the one that queued those bytes does not wait for it to run. On a backend whose TX
interrupt drains the ring the writer sleeps on the console until that drain has freed the room its
line needs (`console_room_wait`, `console_tx_room_freed`), a publish waking it too, which then
refuses it. A TX channel that never drains blocks the writer as a pipe nobody reads does. No bound
gives a line up, and output is not lost. The only way out of the wait is the writer's own cancel or
kill, or a publish; a task that set O_NONBLOCK is answered at once instead. A writer whose own
task holds the console's registers is not made to wait for a drain that task can stop: its line
is lost to the kernel console at once. The raw `kos_kconsole_write` is the same kernel write, and
the one call that drops, where its own task holds the console's registers: it answers how much it
took. `<kickos/sys.h>` lists its answers.

**A thread of the task that serves the console has no `KOS_CAP_STDOUT`**, unless its task has a standard output of its
own. A send there would wait on
the very receiver that is sending, so the lookup of `KOS_CAP_STDOUT` answers a member nothing
(`stdout_entry_of`), until a publish names another task. Its `kos_print`, `printf`,
`std::terminate` and exception reports take the kernel console, which refuses the line at once
(`-KOS_EBUSY`), RTT included. A driver that needs a line on the wire writes it through its own
device path.

### Non-blocking stdout

A client sets stdout or stderr non-blocking with `fcntl(fd, F_SETFL, O_NONBLOCK)`, and `F_GETFL`
reads the flag back (`user/src/newlib_fcntl.cc`). Blocking is the default. Fds 0 to 2 share one
description, the console, and its O_NONBLOCK is ONE flag per task, shared by all the task's
threads as a process's threads share an open file description, and no other task's: libc keeps
it in one word of the task's image (`kickos::stdout_nonblock`, `<kickos/sys/emit.h>`), so `fcntl`
is no syscall and the kernel keeps no flag. A thread spawned naming no task and no memory of its
own joins its spawner's task, so threads never placed in tasks share their spawner's flag.
`kickos::stdout_write` reads the flag and asks the kernel not to wait:

- Its send on the published console takes `KOS_POLL` in place of `KOS_NEVER`, so a
  console whose task lives with no receiver taking a message now is answered `-KOS_EAGAIN` at
  once, which ends the write; the kernel console is not asked.
  A call, `kos_console_flush`'s included, and a send on any other endpoint are not touched.
- Its kernel console write passes `KOS_KCONSOLE_NOWAIT`, and one that would wait or have to try
  again is answered `-KOS_EAGAIN`: a full ring, another thread's line on the same node. Any other
  flag is refused `-KOS_EINVAL`.
- It stops at that answer and reports it with the bytes that went, so a write
  that would block writes nothing and returns -1 with `errno` `EAGAIN`, and the task carries on.
  A partial accept returns the short count: a receiver taking part of a message, or a kernel
  console taking part of a write.
- A local console never answers `EPIPE`. One the init can still restart answers a non-blocking writer
  `EAGAIN` until a restarted driver receives.

RTT drops on a full ring for its own reason: its host may be detached, so a blocking
writer would hang forever. A channel that never frees a slot makes the producer drain
reset the ring, which is the one case bytes already queued are lost, and it is the case
where the wire is already dead.

Ring sizing is DERIVED, never set. The knob is the line bound `KICKOS_DIAG_LINE_MAX` (default
256 B, lowered per board where RAM is short), and `kickos/console_tx.h` computes the ring as
`2 * (KICKOS_DIAG_LINE_MAX - 1) + 1` rounded up to a power of two. The kernel owns the storage
(`kickos_console_tx_storage`), which a chip's backend names. What `kernel/init/console_tx.cc`
still asserts is the one relation no derivation covers: the FAULT reporter's separate buffer
(`KDIAG_FAULT_LINE_MAX`) may not exceed the ordinary bound, or the ring would refuse every
such line and the record would never reach the wire.

## The synchronous path and the panic-safe seam

`arch_console_write_sync` is the bounded polled writer -- the one that is safe with
the scheduler and IRQs down. It has no fallback, so the link fails on a chip without one:

- Every chip **defines its own** bounded polled writer (the fleet wraps its TX-ready poll
  in a spin-then-drop guard, so a wedged UART drops bytes instead of hanging the panic
  path, and answers false once it stalled); the sim defines a bounded `write(1, ...)` to
  host stdout.

**Panic and fault.** `kpanic_enter` masks, then under one `IrqLock` takes the panic claim and
reclaims the device (the first claimant only, and not after a driver death's reclaim), flushes
the ring in order (`console_tx_flush_sync`, the TX IRQ disabled first so the ISR cannot race the
drain), disarms it, and stores `PANICKED` last, which routes every later line to the polled
writer without the lock. Until that store another core's line waits on the lock. A writer on
another core that read `KERNEL_OWNED` before the panic and inserts after the flush finds the ring
disarmed, so its line goes out polled and whole, between the panic's lines and never inside one.
`kickos_isr_fault` funnels through `kpanic_enter` first too.

## Per-chip backend

A chip with a buffered console supplies a 4-function struct, naming the kernel's ring storage,
plus one hook:

```c
struct console_tx_backend { slot_free; push; irq_enable; irq_disable; storage; };
console_tx_backend const* arch_console_tx_backend(int* irq_line);
```

`console_buffer_init` (called from `kmain` after `irq_init`) asks the chip for its
backend; if present it binds `console_tx_isr` to `irq_line`, unmasks the line
(priority lands in the `IrqLock`-maskable band), and arms the ring. The generic
ring never names a register; the chip supplies only these pokes. Every chip supplies one
(`grep -rn "arch_console_tx_backend(int" arch/`).

**Which UART is the console is the board file's choice alone.** `console: device:` in
`platform/<chip>/<board>.yaml` names it, or names semihosting where the board has no UART
console. A chip drives the UART its board names, its base and lines coming from there and never
from a constant in chip code. A console driver's
composition names that UART `/raw/console` and its lines `/raw/console/<line>`, which the host
tools resolve to the board's device (`console_path` in `tools/compose/kickos_compose/composition.py`).
Three illustrative backends:

- **K64F (Kinetis UART)** -- `slot_free` = `S1.TDRE`, `push` = `D`, the IRQ gate =
  `C2.TIE`, line = the board's (`KICKOS_BOARD_CONSOLE_LINE_RXTX`; **IRQ 31** for `frdmk64f`'s
  UART0, RX/TX combined). `arch/arm/chip/mk64f/chip_mk64f.cc`.
- **XMC4800 (USIC channel, ASC)** -- `slot_free` = `TCSR.TDV` clear, `push` = `TBUF0`,
  the IRQ gate = `CCR.TBIEN` routed by `INPR.TBINP` to service-request output SR0,
  line = the board's (`KICKOS_BOARD_CONSOLE_LINE_SR0`; **NVIC 84** for `xmc4800-relax`'s USIC0
  CH0). The gate lives in the shared USIC layer
  (`usic.cc`: `tx_irq_route`/`enable`/`disable`); the backend is in `usic_uart.cc`.
- **sim (fictional TX peripheral)** -- `slot_free`/`push`/`irq_enable`/`irq_disable`
  over a host-emulated TX-empty line delivered by `SIGUSR1` (a shared vector with
  the IRQ-inject signal); `push` writes one byte to host stdout, `irq_enable`
  `raise()`s the line, and the drain ISR (`console_tx_service` -> `kickos_isr_irq`)
  runs the real `console_tx_isr`. A **synthetic per-delivery slot budget** forces
  the ring to drain over several deliveries so it genuinely fills, primes, wraps,
  and empties -- host stdout never blocks, so without it the ring would drain in one
  shot. `arch/sim/sim.cc`.

A chip's TX IRQ-line number is a HW-confirm item (a wrong line never drains -- the ring
fills, every line after it is refused, and the console goes dark a few lines into the
boot, with no diagnostic naming the line). The buffered drain is **silicon-validated** on
the XMC4800, ESP32-C6, and K64F (a full selftest streamed in-order over the armed ring).
The **sim's backend** additionally exercises the full ring -- producer, publish+prime,
async drain ISR, wrap, and overflow -- in-tree under `ctest`, which is what a
sync-path-only run cannot cover.

## Boot ordering

The banner prints from `kmain` **before** `irq_init` -- the ring is not armed yet,
so it goes out on the sync path. `console_buffer_init` arms the ring immediately
after `irq_init`; steady-state logging from then on is buffered. So the ring speeds
ongoing logging, not the one-time banner. (If banner cost ever matters, bring-up
would have to be reordered so the console arms earlier.)

## The sim

The sim supplies a **fictional TX peripheral** (see Per-chip backend above), so it
arms the buffered path like a real chip: after `console_buffer_init`, steady-state
writes go through `console_tx_insert_line` into the ring and drain asynchronously in
a `SIGUSR1`-delivered TX-empty ISR. This is deliberate -- the MCU backends never run
in-tree, so the sim is the **only** in-tree exerciser of the ring/drain/wrap/overflow
paths; the selftest and stress runs push enough output to fill and wrap the ring
repeatedly under `ctest`.

Details specific to the sim:

- **Output is still raw** -- CRLF expansion stays off (`KICKOS_CONSOLE_CRLF`), so the
  TAP stream is byte-clean for the test harness.
- **The emulated TX line shares `SIGUSR1`** with the IRQ-inject path (a shared
  interrupt vector): `on_sigusr1` consumes the assertion, runs the drain, and
  re-asserts if the synthetic slot budget left bytes queued.
- **The fault handler enters ISR context** (`isr_frame_enter` before `kickos_isr_fault`),
  which no longer changes the transport: the insert never waits, so a fault report is
  queued like any other line and `arch_shutdown`'s flush carries it.
- **`arch_shutdown` flushes synchronously** (`console_tx_flush_sync`) before
  `_exit`, because IRQs/signals are masked there and the `SIGUSR1` drain can no
  longer run -- otherwise the final `[ktrace] counters` line would be stranded in
  the ring.

## The contract

The console's contract is stated here once; `invariants.md` points at these clauses. Each clause
names the section above or below that carries its mechanism.

1. **One gate for kernel lines.** Every chip line kernel code prints passes `console_emit`. It
   first reads `PANICKED` unlocked, and a line that finds it is written polled and uncounted;
   otherwise one masked step reads the state and, in `KERNEL_OWNED` and `RECLAIMED` only, counts
   the writer in `g_chip_writers`, so a publish drains every writer it let through. The writer
   then acts on that read and never reads the state again. The other device writes are the
   kernel's own and do not pass the gate: the ring flush of `kpanic_enter` and of
   `kickos_terminate`, the held records the reclaim and the system's end write (`console_flush_then_reclaim`,
   `console_held_write_sync`) and its own line on the driver's death, the line of a refusal under the kernel lock (clause 8), and on q35
   the boot refusals and exit line `chip_q35.cc` writes with `com1_puts` ("The routing guard").
2. **One line is one indivisible insert.** `console_tx_insert_line` copies a whole line under one
   `IrqLock` or refuses it, and a refused line does not go out: the drain is already a writer at
   the device, and a second writer beside it interleaves mid-line. The unarmed ring, before
   `console_tx_init` and after a publish or a panic disarmed it, and a reclaimed console write
   the line polled with `console_write_line_owned`: each wire byte is a masked span of its own,
   and the line is the writing context's until it is written, another thread's write waiting for
   it and a kernel line that finds it taken, an interrupt's included, dropped. A path that splits
   a line across two inserts, or writes a line's bytes outside one `IrqLock` span or that
   ownership, puts one producer's bytes inside another's line ("The buffered path").
   One case does so on purpose: a fault record, on a console with no active ring, cuts into the line
   another thread is writing. The record starts on a new line.
3. **The ring drains.** Its consumer is the TX-empty ISR on a backend that has one, and every
   producer until its own line has left on a backend that does not (`irq_line < 0`). The TX ISR
   sits in the `IrqLock`-maskable device band (`PRIO_DEVICE`), so the producer's publish and prime
   are atomic against it, and the TX IRQ is enabled whenever the ring is non-empty: the ISR
   disables it only on drain-to-empty, and the producer always re-enables it after publishing.
   It is stated of ONE ring over one gate bit, and no UART is shared between kernels ("An AMP
   node's console").
4. **A fault record's line waits for room with interrupts open.** Refused by a full ring, it
   writes nothing at the device; its thread drains the ring itself or sleeps until the drain
   frees the room, then offers the line again. One stall window, 50 ms with no byte leaving the
   ring, drops the line, and so does a wait that would wait on the thread's own task ("A fault record's
   line waits for room, bounded").
5. **A publish hands over every line the ring accepted.** It refuses new chip writers
   (`HANDING_OFF`), flushes and disarms the ring under one `IrqLock`, drains the writers already
   counted, and stores `USER_OWNED` last ("Capability handover").
6. **While a driver owns the UART the kernel writes nothing at it**, a fault record included, until
   the driver, or the system, ends:
   kernel lines drop (RTT still carries them), a fault record is held whole and handed to the
   driver between two of its receives, and a user write to the kernel console is refused
   (`-KOS_EBUSY`). A kernel write at the device beside the driver's drain interleaves with it
   byte by byte ("A fault record while a driver owns the console").
7. **The console returns to the kernel on every path that ends its driver.** A driver dies only with its task; the reclaim waits until no task holds the
   console's window, runs once, writes what the driver never took, then the kernel's own line
   on the death, `kernel: console driver task ended, console reclaimed`. From the publish to the
   reclaim a user write to the kernel console is refused `-KOS_EBUSY` at once, and from the reclaim to
   the next publish any thread may write there. A hand-over undone before a driver took
   the console leaves it as it was, for users too
   ("Capability handover", "The publisher's obligations").
8. **Panic output depends on neither the buffered path nor a debug probe.** `kpanic_enter` masks,
   reclaims once from any state, flushes the ring in order and writes polled, bounded on a wedged
   channel; RTT needs a probe and the driver may be what crashed. The diag LED is the
   always-present 1-bit last resort ("The synchronous path and the panic-safe seam").
   **A refusal raised inside the kernel lock's acquisition, or while a core holds that lock
   outside an IrqLock, takes no lock** (`kpanic_refuse_unlocked`): it disarms the ring, stores
   `PANICKED`, reclaims the device, writes its own line polled (and to RTT where the image has it)
   and terminates. The ring's unsent tail and the held records may not reach the wire then.
   Whichever failing core claims the panic first reclaims, and no other. Once `PANICKED`, every
   line is written without the lock, polled on the chip and straight into the RTT block, so lines
   of two cores failing together may interleave byte by byte.
9. **A user writer blocks as a pipe's writer does.** It waits for room or drains the ring
   itself, and stops only at its own cancel or kill, or at a refusal; a task that set `O_NONBLOCK`
   is answered `-KOS_EAGAIN` instead. Short counts are reported, a refusal ends the write and
   falls back to no other route, and a writer whose own task holds the console's registers is not made to
   wait ("The user's console contract", "The buffered path", "Non-blocking stdout").
10. **No UART is shared between kernels.** An own-image AMP node's kernel writes the UART its
    partition gives it, or nothing, panic included; its tasks reach another node's console only
    as that node's service, through `stdout: /amp/N` and the node's relay ("An AMP node's
    console").
11. **A clock retune touches the console only while the kernel owns it.** `cpu_clock_set` reads
    the state under the same `IrqLock` it retunes under, waits for the transmitter to go idle
    (the ring keeping its bytes), and reprimes the ring's drain after the baud is rewritten
    (`console_tx_reprime`); the whole retune sequence is `clock-change-keeps-time` in
    `invariants.md`.

## Capability handover

This page calls the task that takes the console the console's driver. Its creator hands the console over by a call of its own, `kos_console_publish(ep)`,
then creates the task. The kernel never does one for the other.

| step | what the kernel does | where it fails |
| --- | --- | --- |
| `kos_console_publish(ep)` | under one lock, standard output moves to `ep` and `console_tx_deinit` gives up the ring (flush, TX interrupt off, `irq_detach`, disarm), in `HANDING_OFF`; then it waits for the kernel's writers to leave and for the console's line to be free of any other core's dispatch | a refusal changes nothing |
| the creator claims the driver's lines | an ordinary claim, the console's own line being free by now | the creator undoes the hand-over |
| `kos_task_create` | refuses `-KOS_EBUSY` a console driver where the caller's task has no hand-over under way, and `-KOS_EINVAL` one whose ready endpoint is not the published one; else, as its last step before the entry thread can run, marks the new task as the console's, moves the writers parked on the endpoint before to `ep`, and stores `USER_OWNED` | the refused create undoes the hand-over itself, whatever the refusal; the refusal of a task that takes no console undoes nothing |

**A hand-over belongs to the publisher's task from the return of `kos_console_publish`**: any thread of it
creates the driver or undoes the hand-over, and the end of the publisher changes nothing. Until the call
returns, a writer of the kernel may still be inside the device, so the hand-over is the publisher's alone: a
create of a sibling is refused, and the publisher's end undoes it.

**A create takes the hand-over as soon as it has built the driver's task**, before that task can run. On an
MMU board the create then maps in passes, and other threads run between two. The hand-over is the new task's
meanwhile: the undo of a sibling answers `-KOS_EPERM`, its publish and its create `-KOS_EBUSY`, and none of
them touches it. If the create is refused, or its thread ends, the new task ends and the hand-over is undone.

**Undone, a hand-over leaves the console as it found it**, whichever way: `KOS_CAP_NONE` in place of the
endpoint, a refused `kos_task_create` of the console's driver, or the end of the task that handed it over
(`console_handover_undo`, which the last thread's `exit_current` runs). A create that names no declared task
never reaches the kernel's checks, so it undoes nothing: a program or an instance the composition does not
hold, or an argument the library refuses. The caller then undoes the hand-over with `KOS_CAP_NONE`.

| the publish found | undone, the console is | standard output names |
| --- | --- | --- |
| the kernel's console | the kernel's, and user writes reach it; the records held meanwhile are written | what it did: nothing, or another node's |
| a console reclaimed from a dead driver | still reclaimed; the records held meanwhile are written | the dead driver's endpoint again, or nothing where nobody can serve it any more |
| a live driver, which only one holding no register allows | that driver's, and it takes the records held meanwhile; reclaimed as at its death where it ended during the hand-over | its endpoint again |

A writer that parked on `ep` through its standard output goes where standard output then goes. Where that
is an endpoint of this node it moves there and keeps waiting under its own deadline. The kernel's console
takes no parked writer, so there it wakes: `kos_send` answers 0, nothing taken, and a call
`-KOS_ECONNREFUSED`. `write`, `kos_print` and the init's own lines offer the bytes again and lose none; a
program that sends on `KOS_CAP_STDOUT` itself does the same with the count. A sender holding a capability on
`ep` of its own stays there, as on any endpoint.

**The kernel's ring stays disarmed**: its lines are written polled from the first publish on, undone or not.
The creator may still hold the ring's interrupt line when it undoes the hand-over, so the undo cannot attach
it again.

**A panic in between loses nothing.** The device is the kernel's from the publish to the driver's first
instruction: `kpanic_enter` takes it from `HANDING_OFF` as from any other state, writes the held records,
then its own lines, polled, and no later create gets the console.

A stale chip writer that raced the publish is counted in `g_chip_writers` and drained before the call
returns: the publisher parks on the console (`console_publish_drain`) and the last counted writer's
leave wakes it, so a writer below its priority runs to that leave. Those writers never block, so a cancel
standing against the publisher does not end the wait, and a writer killed inside the bracket leaves it
with its exit (`kconsole_slain`).

**Who may publish, and what HANDOUT allows.** The caller holds `AUTH_CONSOLE` (`-KOS_EPERM`
otherwise; undoing its own hand-over asks for no authority) and names an endpoint through a capability holding HANDOUT: `-KOS_EBADF` for a bad,
stale or non-endpoint capability, `-KOS_EACCES` for one without HANDOUT, a WAIT-only capability
included. `-KOS_EBUSY` answers a publish while another
is still handing the console over, any publish after a panic, and one while a task holds the
console's registers, which a driver still dying does (below). The publish seats WAIT on that capability when it
does not hold it already, counted in `recv_holders`, and the endpoint receives as a fresh one does
for its creator. Every publish therefore leaves the publisher holding WAIT and HANDOUT, and a WAIT
it drops at the end of the handover. An endpoint's
creator holds all four rights, so a first publish goes through the creator's capability. HANDOUT
is also what lets the init, which keeps a console driver's endpoint narrowed to SIGNAL, TRANSFER
and HANDOUT between its instances, publish it again at every start: a restart repeats the first
handover step for step. `-KOS_EOVERFLOW` answers a reference or receiver count at its ceiling. A
refusal changes nothing: no right seated, no reference taken, the console untouched.
`cap_console_publish_through` in `kernel/syscall/cap.cc` is the rule.

**A DRIVER DEATH is the second route to `RECLAIMED`, and a driver is dead only when its task
dies.** The task the console was published for ending, or its slot going back before it ever ran,
NOTES the death (`task_end`, `cap_console_task_ended`); a kill of that task ends it at
once, before its members have run to their deaths (`task_stop`), and `console_on_driver_death`
then asks the
DEVICE: it defers while a task still holds `arch_console_reclaim_window()`. The task's end
kills every member, and its windows close with the last one, in finite time: the note stays SET
across a refusal and every `exit_current` re-runs the check, so the LAST member's own exit reclaims.
A publish
admitted once the registers are free and before that exit has reclaimed does it first
(`console_handover_begin`).
The reclaim writes, polled, the records held for the driver and then the kernel's own line on the
death, `kernel: console driver task ended, console reclaimed`, a kernel message no user writer
is involved in. A panic's reclaim writes no such line.

**The reclaim takes back the UART's registers, not its pads.** While the kernel drives the console
no task holds the console's pins. A composition that gives the console to a task may name those
pins in that task's `pins:`, or through a board device over the console's UART, whose engine routes them at
open and leaves them routed at close. Where the task routed them elsewhere, or left another pad setting, the
kernel's lines after the reclaim do not reach the wire.

**The console's registers stay inside the task that serves the console.** A publish is
refused `-KOS_EBUSY` while a task holds a device window over
`arch_console_reclaim_window()`, and from the publish to the reclaim a create giving such a window
to any other task is refused `-KOS_EBUSY`; a window is taken only at a create, so no
other path moves one. The holder the reclaim waits for is therefore the task whose
end it follows, whose last thread closes the window, so the reclaim always comes.

**A publish moves the standard output of every thread, and the start of its driver the writers parked
on the old console.** `KOS_CAP_STDOUT` is one entry, so the publish writes it once and every thread's
next write goes to the new endpoint: a thread spawned before the first publish, one spawned during a
publish, and, once the new driver starts, one of the task that served the console before, if it still
lives. No task's budget is asked. The replaced endpoint is kept until then, for an undo: a writer parked
there keeps waiting, or is taken by a driver that still lives, though every holder of it goes
(`EP_CONSOLE_HELD`). As the new driver starts, every sender still parked there moves, but one that writes to its
task's own standard output, in its order and
ahead of those that came since, to the new endpoint's queue and keeps waiting there under its own
deadline, its donation following it to the new server (`cap_console_taken`, `senders_move`,
`kernel/syscall/cap.cc`). The serve that names the console's task hands the work
waiting on it, held kernel records first, then writers in their order, to a driver already parked
receiving there, through the take a receive runs (`endpoint_pair_waiting`), under the same lock:
each time to the highest-priority receiver that may take, a dying one passed over, and only where
the map loaded admits every store into it, both sides staying parked otherwise. A restart publishing
the same endpoint again changes no standard output, and the endpoint takes sends again once its task
is named. From the first publish on, the threads of the console's own task are the only ones with no
standard output.

**From the task's end on, the console endpoint hands a line to no receiver** (`EP_CONSOLE_ENDED`,
`endpoint_takes_to` in `kernel/syscall/syscall_internal.h`), though a receiver of it may still
wait: its receivers are that task's members, killed but not yet gone, and a line handed to one dies
with it. A held fault record is handed to no receiver either. A sender waits while a holder of WAIT or
HANDOUT remains, the init that can restart
the driver among them, and is taken by the restarted instance. The next publish lifts the end.

**Once neither remains and the kernel has the device back, standard output goes back to the kernel
console** (`endpoint_dead`, `cap_console_back` in `kernel/syscall/cap.cc`), whichever of the two comes last:
`KOS_CAP_STDOUT` names nothing again. A writer parked there through its standard output wakes with nothing
taken, as at an undone hand-over, and writes the same bytes to the kernel console: none is lost and none
written twice. A sender holding a capability on the endpoint of its own, its task's own standard output included,
is refused `-KOS_ECONNREFUSED`, as on any endpoint dead for good. Until the device is back every sender waits (`EP_CONSOLE_HELD`).

**The published endpoint losing its last receiver is no death.** A driver whose service thread exits
while its task lives is a live endpoint with no receiver: a send parks there, receiver or not, as a
write to a pipe does, and a receiver coming back takes it.

**The reclaim runs once.** A driver-death reclaim stores `RECLAIMED` before its body, and nothing
after it reprograms the device again: a fault record still open across it is written by it, never
by the record's own end. **The panic reclaim is unconditional-once, not handover-conditional.**
`kpanic_enter` reclaims from any state but `RECLAIMED` (a driver death's reclaim having run), for
the first panic only, and it takes that claim *before* calling the body. Two properties follow.
It runs exactly once, so a body that truncates the byte in the shift register cannot cut the
banner it just printed; and a synchronous fault *inside* the body re-enters `kpanic_enter` and
stops rather than recursing. The safety of reclaiming a device no driver ever touched rests
entirely on every chip body being **idempotent absolute stores**, which `arch.h` requires, the
no-op fallback in `arch/seam_defaults.cmake` included.
`esp32c6` is the one body that is not pure straight-line: its `_SYNC` stores land only on
the closing `REG_UPDATE` write, so it first waits out the previous synchronisation. That
wait is bounded and read-only, so re-entry from a nested fault still repeats harmlessly.

Known artifact (XMC4800 ASC): if the crashed driver cleared `SCTR.PDL`, the TX pin is
held low across the fault, and reclaim's return to idle-high frames exactly one spurious
leading byte (~`0xC0`) before the panic banner. It is a physical UART line-recovery
transient (not lost/garbled output); the banner and fault dump that follow are byte-clean.

**On q35 the kernel writes COM1 under a holder.** `arch_shutdown` prints the exit line there, and
a panic its report, whatever task holds the 16550's ports, and the no-op reclaim below restores
nothing first: a holder that reprogrammed the device garbles both (`boards.md`, the
`qemu-x86_64` caveats).

The chips with a real `arch_console_reclaim` body are what
`grep -rn "^void arch_console_reclaim(void)" arch/` reports, minus the declaration in
`arch/include/kickos/arch/arch.h`. The others keep the no-op fallback, so on their boards the
state flips and the polled route is restored, but the device is whatever the driver left. The
real bodies are silicon-only (no emulated board carries one), and `conreclaim`
is the test of the `xmc4800` one: a program of its own holds the console, wrecks the channel, and the panic
must still reach the wire. See
[architecture.md](architecture.md), "Object model, capabilities & IPC" ->
"Console device handover".

## A fault record while a driver owns the console

A thread-fault record (`kickos_thread_fault_exit`, and the selftest trap witness) is the one
kernel print that still reaches the wire while a userspace driver owns the UART, and it reaches
it THROUGH THAT DRIVER: the kernel writes none of it at a device it handed away. Each
`kprintf_record` line the reporter prints goes to the kernel console as before; from `HANDING_OFF`
on, the chip path refuses it and the same masked read holds it in the record of the thread
printing it instead, opening that record on its first such line. `krecord_close` follows its last
line, and `krecord_end`, in the thread's exit, ends the record.

- **Whole.** A record is held in the disarmed ring's storage, idle from the publish on, and a
  reader sees it only once `krecord_end` commits it, at most `KDIAG_FAULT_RECORD_MAX` bytes (285: room for a banner, a PC line and
  an ADDR line of 95 bytes each). A line
  the room left cannot take ends the record there, so it never carries a cut line. Records of
  several threads written at once are each held, keyed by the thread, and read in the order they
  were committed. A record begun while the kernel still owned the console, with a publish landing
  inside it, keeps its tail: the lines before the publish went to the wire, the rest are held. A
  record with no room left at all is not held, and neither is any record on a console with no
  ring, an own-image AMP node or a chip that supplies no buffered backend; such a record reaches
  RTT where the build carries RTT, and otherwise nothing. A record handed to the driver counts
  against that room until the driver receives again, so records that come before it does have less.
  A thread killed inside its record never
  ends it, and the kill drops it; one killed after the last line keeps it, and its exit ends it. One
  faulting again inside its own record adds to it.
- **Between two receives, never inside one send.** `krecord_end` commits the record and hands it
  to a receiver already parked on the published endpoint (`cap_console_deliver`). A driver that
  is not parked, mid-write in its own drain, takes it at its next receive, ahead of every queued
  sender, and a record wider than its buffer arrives over consecutive receives with nothing in
  between. A driver is handed no more until it receives again, which says that it has written what it
  took. The commit and the hand-over come before the thread's exit announces the end of its task, so a
  watcher of that end sends no line ahead of the record. The record therefore lands between two messages of the driver's input, and a line one
  send carries is never split by it. A line a writer splits across sends can be; the banner opens
  with a newline of its own, so a record never shares a line with user bytes.
- **Kept from a driver about to end.** In the thread's exit, the kernel looks up from the console's
  task to the task that owns it, to the owner of that one, and so on. Where one of them
  has ended, or is the task this exit ends, the driver ends too, and might not write what it is
  handed: no record goes to it any more. The reclaim writes them, or the system's end where that
  comes first. So the record of the init's own fault, or of a fault in the driver's own task, does
  not depend on the driver. It waits for the driver's end instead: lines the driver takes meanwhile
  go ahead of it, and a task that keeps the ending threads off the CPU keeps it back.
- **A held line never makes the faulting thread park**, and nothing waits on time.
- **Each line reaches the wire once, with one exception.** The reclaim flips the state, writes every
  held record and empties the store under the lock the hold takes, so a line printed before it is
  held and written by it, and a line printed after it reaches the device directly: a record the
  console's death lands inside is written in two parts, with other lines possibly between them. The
  write moves nothing in the store: the committed records, the first from where the driver's own
  writes end, then each open record's lines, records in the order they opened. The exception is a
  record the driver printed without receiving again since: a reclaim, a panic or the system's end
  that comes then writes it a second time, for the kernel cannot see that it was printed. A driver
  counts as having written it when its entry returns or a thread of it calls `exit()`.
- **What still loses it.** What a driver took into a ring of its own is lost with that ring
  where the driver ends, by its own exit included, or the system ends, before it is sent; for a
  record the driver has not received again since, only its own exit or a reboot asked through
  `kos_shutdown` loses it. Such a reboot writes no held record, since a chip that has no such
  entry returns to the caller with nothing changed. A driver death that reclaims the device
  writes what the driver had not written, polled (`console_on_driver_death`), and so do a panic
  (`kpanic_enter`) and an ordered end of the system (`kickos_terminate`), which take the device
  from a live driver for it. A panic takes it in every case, the system's end only where a
  record is held. What the driver was sending stops at the bytes already in the device. Above
  one core a driver still running on another core can mix its bytes into the record. The panic's
  write takes the lock the store is changed under, so another core's change finishes first; a
  panic raised on the core changing the store, by a fault inside the change, writes nothing
  held. Every walk of the store stops at an entry that does not fit below its end, so a torn one
  is never followed off the ring, and the panic's own output is never cut.
- **Bounded by the ring.** Every step on the store runs under the lock, over the ring's storage,
  `KICKOS_CONSOLE_TX_SIZE` bytes, which the board sets through `KICKOS_DIAG_LINE_MAX` and no task
  can grow. A held line walks the open area at most once per open record, plus three; a commit
  makes at most L + 6 passes over it, L the lines of that record; the reclaim's write walks it
  once per open record and then transmits what is held, polled. So the reclaim's masked span
  includes wire time: the held bytes plus the reclaim line, at 10 bit times each, about 45 ms
  for a full 512-byte ring (the default `KICKOS_DIAG_LINE_MAX` of 256) at 115200 baud. A board
  that needs a shorter span lowers the line bound (`porting.md`, "A board's
  `KICKOS_DIAG_LINE_MAX` bounds the console's masked work on a held record").
- **A driver whose buffer refuses the copy is answered `-KOS_EFAULT`**, and the record is taken
  all the same, or every receive into that buffer would refuse it again.

## The publisher's obligations

A publish hands the device away but cannot police what the publisher does next. Three properties
of the published console are therefore contracts on the PUBLISHER, not things the kernel
enforces. For the task `stdout` names the publisher is the init, and its walk keeps
them (`system/init/compose/walk.cc`, `Walk::attempt` and `Walk::prove`); `user/apps/common/initdemo` writes the same calls out for a
console that is a plain sink.

**Hand over, claim the driver's lines, and start it at once.** The kernel holds a line of its console until
the publish, so the claims come after it, and whatever is refused from there on undoes the hand-over. The
init then says which call was refused, on the console it found: the kernel's at a first start, the one the
kernel took back from the dead driver at a restart. From the publish to the
driver's first receive, every task that writes the system's standard output waits, so the publisher starts no
console-dependent task before the wait below ends. The publisher itself is one of them: it holds WAIT on
the endpoint, so a line it writes there before the driver receives waits on itself.

**The publisher MUST drop its own WAIT right when the handover ends.** Once the driver's task has
ended, a sender is answered only by an endpoint nobody holds WAIT on, `recv_holders` at **0**. The
publish takes a capability holding HANDOUT and leaves it holding WAIT too, so the drop is owed
after every publish. `kos_endpoint_create` sets `recv_holders = 1` for the creator, a publish
through a capability without WAIT seats the same one, and delegating a `CAP_WAIT` copy to the
driver at its create bumps it to **2**. If the publisher keeps its WAIT, the endpoint still receives
after the driver's task ends: standard output does not go back to the kernel console, and every
client hangs for the life of the system.
The init narrows it to SIGNAL, TRANSFER and HANDOUT, the rights
the init's walk (`system/init/compose/walk.cc`) keeps of every endpoint it creates for a server.
Its task's end then gives the kernel its console back, and a send waits for the restarted driver
while the init's HANDOUT remains (`endpoint_servable` in `kernel/include/kickos/endpoint.h`). The
endpoint outlives the instances
of its driver: a restart publishes the SAME endpoint again through that HANDOUT, which
seats the init's WAIT, and the init narrows, as the first start did. The init drops HANDOUT once its driver is out of restarts, which
leaves it dead for good and gives standard output back to the kernel console.

**The handover ends only once the driver is proven to receive.** After the drop, the init waits on
the driver task's watch until the task reads `KOS_TASK_READY`, a member having waited on the
endpoint, or `KOS_TASK_DEAD`, and it starts no task below the console in the file before the wait ends. The tasks
above it, and at a restart those that run already, go on: what they print waits for the driver. The init still handles
their deaths and restarts. The wait has no deadline
(maintainer, 2026-11-25): a slow bring-up is never cut short, and a
driver that neither serves nor ends holds every later start: no task below it starts, and the wire is silent
from the hand-over on, a panic aside. The only bound on a bring-up is the
driver's own, so a driver that cannot start its device ends with an errno. A task that ends before it is
ready, whose end gives the kernel its console back, is waited to its death, then counted a failed start and
reported there: ``init: `console` failed to start: it ended with status 1 before its first receive``. A
console that starts silent and stays so is a program that never reached its first receive on the path it
serves. Once such a start has failed the tasks below the console start, and the console is started again after
them, while its `restart` lasts. `user/apps/common/drvready` shows both: a first instance that gives up, and a
second one that is ready late, for which its client's send waits.

**What a console's program prints is lost.** It serves the standard output, so it has none: its own `printf`,
`kos_print` and exception reports are refused `-KOS_EBUSY` and reach no wire, those just before its death
included. **Before its first receive the driver must not print to a path it serves itself, and a server it needs must
not print to its own path or to the console**: that print waits for a receive that cannot come, and the init waits with
it for ever. To say why it stops it writes on the UART it opened, or ends with a status, which the init prints
when the program ends before it serves.

**Two windows are dark on the wire.** The first runs from the publish to the driver
serving `KOS_CAP_STDOUT`: `console_emit`'s chip path already drops (RTT
still carries it) while no receiver exists yet, and a client `send` parks on `send_waiters`
(bounded when timed), the console being live, so the rendezvous absorbs the gap and there is no
"handover in progress" state to size. A restart's window is the same.

The second runs from the driver's task ending to the reclaim, which waits for the thread still
holding the device, or to a restart's publish. The kernel may not touch the device in it either.
A write to standard output waits there, for the restarted driver or, where the init cannot restart it, for
the device; a user write to the kernel console is refused `-KOS_EBUSY` at
once. Once the reclaim lands the wire carries the fault records held for
the dead driver, the kernel's line on the death, then every kernel line after them and what any thread
writes to the kernel console. The init's reports go there too where the wait for the restarted driver ran past the
second the init gives a line.

## The two protocols a published console endpoint carries

A published console endpoint carries **two** protocols on one capability, told apart by
whether the message arrived with a reply address:

- a **plain send** is raw console bytes (this is the route a publish puts libc stdout on), and
- a **`kos_call`** is a `struct kos_uart_req` frame from `<kickos/sys/uart.h>`.

A driver must therefore branch on the `reply_to` of its `struct kos_recv`. **A driver that drains the endpoint without separating them
writes the request frame to the wire as though it were text AND never replies, so the caller
parks forever on a reply that cannot come.** An unimplemented op is refused, never ignored:
refusing costs the caller an error, ignoring costs it the system.

**Every op needs a right of the caller's badge** (`<kickos/sys/rights.h>`), checked before the
driver acts on the op, and a missing one is refused `-KOS_EACCES`: `KOS_UART_READ` needs `read`,
`KOS_UART_SET_MODE` needs `control`, `KOS_UART_CONFIGURE` needs `config` for a request that changes the
setting and nothing for one that does not, and `KOS_UART_WRITE`, `KOS_UART_STATS`
and `KOS_UART_DRAIN` need `write`, as does a plain send, which a driver drops without it and counts
nowhere a writer reads. `KOS_UART_STATS` answers every receive and IRQ counter as 0 to a caller
without `read`, their timing being the console's input, and states none of them as measured. Every
task's standard output carries `write` alone: the kernel badges it with `KOS_RIGHT_WRITE` and
delivers its own held records under that badge. A task that reads the console or sets its mode holds
a use of the console's path, `uses: [{ path: /svc/console, rights: [read] }]`, whose badge the init
mints, with the client's number among the uses of that path: two tasks with the same rights are two clients. A use that
names no right holds none.

| op | answer |
| --- | --- |
| `KOS_UART_WRITE` | queues bytes; its result is the count ACCEPTED, which may be short, and the client retries the remainder |
| `KOS_UART_READ` | up to `req.len` bytes, always 0 from a UART with no receive path, as the XMC4800's and the sim's console; `KOS_UART_F_BLOCK` is refused `-KOS_ENOSYS` rather than answered with 0 |
| `KOS_UART_STATS` | the driver's `struct kos_uart_stats` counters, and in `measured` one bit (`enum kos_uart_stat`) for each counter something on the channel counts: a counter whose bit is clear reads 0 and says nothing. `rx_dropped` is a lower bound: a ring's refusals always, a hardware overrun where the controller flags one |
| `KOS_UART_SET_MODE` | the write policy below |
| `KOS_UART_CONFIGURE` | sets the baud rate and the frame (`kos_uart_configure`); the result is the rate the channel then runs at. A request for the setting in place answers its rate and touches nothing: baud 0, the rate asked last or the rate the channel runs at, with the same frame. On a console still at the rate the kernel left, 115200 is that setting too where the rate is within 3 % of it. For any other, what was queued leaves first at the old setting, however long that takes, `-KOS_EAGAIN` as for a drain, and what was received before is dropped. A request for the setting in place is answered at once though a change waits, and that change is still made. A client has one change waiting at most: a newer request of it that is not refused at once, for the setting in place too, withdraws the older, which is answered `-KOS_ECANCELED`. The changes of several clients are made in the order they came. A refused setting leaves the old one running. The receiver stops while the setting changes, refused or not, and a byte that arrives then is lost |
| `KOS_UART_DRAIN` | 0 once the TX ring and the device's transmit path have drained, `-KOS_EAGAIN` at once where the driver holds too many of them already. With `KOS_UART_F_NONBLOCK` it tests once and answers at once, `-KOS_EAGAIN` with bytes left; any other flag is refused `-KOS_EINVAL` |

**`KOS_UART_DRAIN` answers the drain's real result.** The driver replies only once its TX ring
and the device's transmit path have drained, and the result of the answer
says how that ended. Every byte a sender's earlier sends delivered was taken before the request, so a
result of 0 covers them. `kos_console_flush(until)` (`<kickos/sys.h>`) is that call on a
thread's stdout, the whole call bounded by the deadline `until`, and answers that result, so a drain that
failed or timed out is reported as a failure. It asks again, within `until`, where the driver answers
`-KOS_EAGAIN`. The init ends the system after exactly that. A zero-length plain send carries
nothing: the driver takes it and receives again.
Bytes stdio still buffers were never sent, so an app flushing its output calls
`fflush(stdout)` first. Drained is as
strong as the device allows: the last stop bit on every UART, and the host's acknowledgement of
the last bulk IN packet on USB CDC, where a transfer ending on a full packet is closed by a
zero-length one. The driver sets no bound of its own: the deadline is the client's, on its call. A device that
never drains costs the client its own deadline, or its call for good with `KOS_NEVER`, and never the endpoint.
The sim's console writes to the host's standard output, and the bytes the host refuses are lost
and counted nowhere, their writer having been told they were taken.

The program that serves the console, `uart` or `usbcon`, keeps the drain's client and goes on serving the
others, but for the two cases below. Bytes it takes after the drain stay in its queue until the drain is
answered, so a client that writes without a pause cannot make another's drain fail. It keeps four
clients at a time, a `KOS_UART_CONFIGURE` that waits being one too, and answers a fifth `-KOS_EAGAIN` at once.
It cannot tell two clients of one task apart, and the four places are everyone's. A client
that gave up keeps its place until the bytes have left, and bytes taken after its request wait behind it as before.
So on a line that never moves, four clients that gave up make every later drain answer `-KOS_EAGAIN` until the line
moves again. `kos_uart_flush` and `kos_uart_connect` then ask again until their deadline. A change of setting whose
client has gone while it waited is still made, unless a newer request of that client withdraws it.

No interrupt says that the last byte left the shifter, so `uart` looks for it while it keeps a drain: after 100 us at
first, then each time after twice as long, up to 10 ms. A client that gave up on a line that never moves thus costs one
look every 10 ms, and a drain is answered at most 10 ms after its last bit.

The others wait all the same in two cases:

- With `uart`, a plain send does not fit in the queue, and `KOS_UART_F_NONBLOCK` is not set. The program receives
  nothing more until all of that send is in the queue, so every other client waits, a reader too. Bytes taken after a
  kept drain leave only once it is answered, so this wait can last as long as the drain does.
- A kept client has a higher priority than they have. It lends the program its priority until it is answered or
  gives up, and the program serves everyone at that priority meanwhile.

### A UART that is not the console

A UART driver serves any UART of its chip, and `stdout` alone says which one is the console.
One that `stdout` does not name takes the same requests, and differs in three ways:

- a plain send goes out as it came, no `\n` expanded;
- it starts at 115200 baud, 8N1, until a client with `config` sets another rate. The console starts at the
  rate the kernel left, or at 115200 where the board booted with none. A restarted driver
  starts there again, so its client connects again (*Waiting for a served UART*);
- the kernel does not take its UART back when it dies.

The driver is `uart`, a program KickOS ships (`system/service/uart/uart.cc`), on every chip that has a UART
engine (`system/driver/`). On the others the configure refuses the composition that names it. Its first argument
is the UART it opens, a `/dev/uart` name of the board file, and its second the path it serves:

```yaml
tasks:
  - name: gps_port
    program: uart
    args: [/dev/uart1, /svc/gps]
    devices: [/raw/uart1]
    watches: [/dev/uart1]
    serves: /svc/gps
    stack: 4096
    priority: 12
    budgets: { threads: 1 }
  - name: main
    program: main
    stack: 4096
    priority: 5
    uses: [{ path: /svc/gps, rights: [read, write, config] }]
    watches: [/svc/gps]
```

- `watches` names the UART, anywhere in its list. That gives the task every interrupt line the chip file
  states for it, on one bit of its notification, and the program waits for that bit. The UART must be there: a
  program that does not watch it does not start.
- `budgets: { threads: 1 }` is not required. It is all the program uses, and leaving it out sets kernel memory
  aside for the build's default number of threads.
- `stack` is required, but in a composition that names no `board`, where the board's default is taken. The
  program's queues and its own calls take under 3 KiB of it.
- `cores`, naming one core, is needed on a build of several kernel cores, as for any task that takes a line.
- Nothing is linked by hand: a composition that says `program: uart` gets the program, with the chip's engine.
  A project with an executable of its own named `uart` runs that one. It is declared before the end of the
  directory that composes the system: after that the name is taken, and CMake refuses it.
- One that cannot start ends with the errno as its status, which the init prints for a console: 2 for a
  name the board does not have, 13 for a UART the task does not hold or does not watch, 22 for
  wrong arguments.

One thread does it all, so a byte received waits for the request in hand. A UART with no FIFO loses bytes
when both directions are full at a high rate: the RX72M's SCI loses none at 115200 baud and loses some at
460800 baud. The program serves everyone at its task's priority, or at that of a client that waits for its
answer where it is higher, a kept one included.

The XMC4800's engine sends and does not receive, and it sets no rate: a request for another one is refused
`-KOS_ENOTSUP`, and only the console's UART can be opened, which the kernel gave its rate.

The board's own USB port is served by another program, `usbcon` (*The USB console*).

**A client connects to it, then uses the calls it would use on a UART of its own**
(`<kickos/driver/uart.h>`):

```c
struct kos_uart gps = {0};
kos_monotonic_t until = kos_after(kos_monotonic_now(), kos_s(1));
int32_t rc = kos_uart_connect(&gps, "/svc/gps", &cfg, until); // 0, the real rate is in gps.baud
int32_t sent = kos_uart_write(&gps, request, request_len, until);
int32_t got = kos_uart_read(&gps, answer, sizeof(answer), until); // waits for a first byte
```

- `kos_uart_connect` is for a UART another task serves, under any path. It answers `-KOS_EACCES` for a path
  of the composition the task has no use of, one it serves itself included, and `-KOS_ENOENT` for a path
  nobody serves. It never tries a window the task holds.
- `kos_uart_open` is for a UART of the board the task drives itself. It answers `-KOS_ENOENT` for a name no
  UART of the board has, and `-KOS_EACCES` for one whose controller the task does not hold. It never tries a
  service.
- The connect is a `KOS_UART_CONFIGURE`. One with the setting in place, or with baud 0 and
  the same frame, needs no right. One that asks for another setting needs `config` and changes it for
  every client of that UART. Its deadline covers the wait for the bytes the driver still holds, which leave at the old
  setting, and for the drains and changes of the other clients. After `-KOS_ETIMEDOUT` the change may still be made. A
  USB console has no rate, so a connect to it is refused `-KOS_ENOTSUP`.
- Other tasks may use the same service. They share one receive queue, so a byte one client reads is gone
  for the others.
- `kos_uart_read` waits for a first byte and `kos_uart_write` until all is taken, to their deadline, `-KOS_ETIMEDOUT`.
  The wait is the client's, for the event of the handle, so the service keeps no reader, and a UART of the task's own
  works in the same way. A task that does not watch the UART has no event, and every deadline but `KOS_POLL` is
  refused there, `-KOS_ENOTSUP`.
- A read that gives up takes no byte along. The service drops a byte from its queue once its client has it. Only a
  client on another node, whose calls a relay makes, may lose the bytes of a read it gave up.
- With `KOS_POLL` neither waits. They send as many messages as the length takes and stop at the first
  one the service answers short. A count below the length therefore says there is nothing more to read,
  or no more room, now, and `-KOS_EAGAIN` says that nothing moved.
- A refusal is a negative error where nothing
  moved, and otherwise the next call answers it.
- `kos_uart_flush(&gps, until)` is a `KOS_UART_DRAIN`, and with `KOS_POLL` one with `KOS_UART_F_NONBLOCK`. It means the
  same on a UART of the task's own: 0 once the bytes have left, `-KOS_ETIMEDOUT` at the deadline, and `-KOS_EAGAIN` for
  `KOS_POLL` with bytes left.
- `kos_uart_close` closes the handle. The UART stays open in its driver, at the rate it has.

A program that opens a UART names the class, `kickos_link_class_backends(<app> uart)` in its
`CMakeLists.txt`, before its `KickOS::kernel` line, and links the chip's engine.
One that only connects names nothing and carries no engine.

A task that drives a UART itself opens it, and nothing else:

```c
int32_t rc = kos_uart_open(&uart, "/dev/uart1", &cfg); // 0, the real rate is in uart.baud
```

The open takes the event the lines of the UART raise, which the task's `watches` give them, and keeps it in `uart.event`. It arms the
interrupt before it enables the UART, and from there the kernel keeps every interrupt until a wait takes it, so a byte
that comes before the first wait is told. It takes no bit: what another source of the notification raised is still
there. A task that does not watch its UART opens it all the same, and polls it.

`kos_uart_flush` is one loop for every engine: it asks whether the transmit path is empty, and sleeps for one character at
the real rate, until the deadline. Every engine can answer for the shifter too, so 0 means that the last stop bit has
left. No engine ends the flush by itself: with `KOS_NEVER` it waits for good on a line that never moves.

The two channels of an XMC4800 USIC share six lines, so a task that drives one of them names the line it uses,
`lines: { irq: /raw/usic1/sr0 }`. The open then sends the UART's interrupt to the first line of that USIC the task
holds, unless `cfg.line_index` says which.

A task may drive several UARTs itself. It names them in `devices` and in `watches`, opens each by its name, and one
`kos_notify_wait` waits for all of them, over the bits of each `uart.event`.

The sim has three UARTs, fixed at 115200 baud, 8N1. `/dev/uart0` is the console and receives nothing.
`/dev/uart1` and `/dev/uart2` receive every byte they send. All three write to the host's standard output.

#### Waiting for a served UART

A client that names the path in its `watches` is told by the driver. The connect keeps the event in `uart.event`, and
the client waits for it with `kos_event_wait`, or beside whatever else it watches with `kos_notify_wait`. The bit is raised:

- when bytes came in, for a client with `read`;
- after a write that took fewer bytes than it was given, once half of the driver's send buffer is free,
  for a client with `write`;
- when the driver dies. `kos_task_status` then shows one death more, and the client connects
  again: the connect waits until the restarted driver serves, to its deadline. A call the driver held when it died answers
  `-KOS_EPIPE`.

The bit does not say which, and one client's short write also wakes the other writers. Bytes that come
before the client waits are not lost: the bit stays raised until a wait takes it. So a client reads until
a read returns fewer bytes than it asked for, and only then waits:

```c
struct kos_task_status st;
kos_task_status(0, &st); // the first entry of `watches`
uint32_t deaths = st.deaths;
while (st.alive)
{
    int32_t const n = kos_uart_read(&uart, buf, sizeof(buf), KOS_POLL);
    if (n > 0)
    {
        use(buf, n);
    }
    if (n == (int32_t)sizeof(buf))
    {
        continue;
    }
    kos_event_wait(uart.event, KOS_NEVER, NULL);
    kos_task_status(0, &st);
    if (st.alive and st.deaths != deaths)
    {
        deaths = st.deaths;
        kos_uart_connect(&uart, "/svc/gps", &cfg, KOS_NEVER);
    }
}
```

`st.alive` is false once the driver is dead with no restart left: no event comes any more. The loop is the
same for a UART the task drives itself, whose lines raise the bit. A
console tells its watchers in the same way, the USB one included, so a shell waits for its keys.

### The USB console

`usbcon` is a program KickOS ships (`system/service/usbcon/usbcon.cc`) for the chips whose USB device controller
it drives: the CV1800B, the RP2040, the RP2350 and the i.MX RT1062. The board is then a serial port of the host its
USB cable goes to. The program serves that port on a path, as `uart` serves a UART. Its first argument is the
controller, by the name `devices` gives it, and its second the path:

```yaml
stdout: /svc/console
dma: { /raw/usb1: 2048 }      # on the RT1062 alone
tasks:
  - name: console
    program: usbcon
    args: [/raw/usb1, /svc/console]
    devices: [/raw/usb1]
    watches: [/raw/usb1]
    accepts: [bus_master]     # on the CV1800B and the RT1062
    serves: /svc/console
    stack: 4096
    priority: 12
    budgets: { threads: 1 }
```

- The controller is `/raw/usb0` on the CV1800B, `/raw/usbctrl` on the RPs and `/raw/usb1` on the RT1062.
- `watches` names the controller, which gives the task its interrupt. The program does not
  start without it.
- The RT1062's controller reads its descriptors and its packets in memory by itself, so the composition gives it 2048
  bytes of DMA memory (`dma.md`). The others move their packets through their registers.
- The program's queues are static, so they are in the image and not in its `stack`.
- On the RPs and the RT1062 the USB clocks start at boot, in an image where a task may hold the controller and in no
  other. The chip file says which device that is (`usb_device: true`).
- The program serves any path, the console's or another. As on a UART, only the console expands `\n`, and only the
  console opens the host's stream with the banner's identity rows.
- One that cannot start ends with the errno as its status: 2 for a device that is not the chip's USB controller, or,
  on the RT1062, one with no `dma` line; 5 for a controller that does not end its reset; 13 for a
  device the task does not hold or does not watch; 22 for wrong arguments, or a `dma` line that is too small; 116 for a
  core that stays a USB host, on the CV1800B.
- It also ends, with status 5, when the controller reports an error it cannot recover from. `restart` in the
  composition starts it again, and the host sees the port leave and come back.

It answers the requests of the table above, with three differences:

- **No write waits.** A plain send takes what the queue of 1023 bytes has room for, drops the rest and counts it in
  `tx_dropped`. A `KOS_UART_WRITE` answers how much it took, and its client is told when there is room again.
- `KOS_UART_CONFIGURE` is refused `-KOS_ENOTSUP`: there is no rate. The line coding a host sets is kept and given back
  to the host, and does nothing.
- A drain is answered once the host has acknowledged the last packet, which on a board with
  no host is never, and `-KOS_EIO` where a bus reset or a new configuration took a packet away before the host had it.
  With `KOS_UART_F_NONBLOCK` it answers 0 after such a loss too: nothing is left to send. `tx_dropped` counts it.

One thread does it all. An interrupt says that a packet was taken, but none says that the controller is idle, so each
write looks at the controller and sends before it is answered.

### `KOS_UART_SET_MODE` and the write policy

`req.flags` carries `kos_uart_flags`. In this op `KOS_UART_F_NONBLOCK` is `O_NONBLOCK` **for the
unframed console arm only**: clear, a write waits for ring room and does not give up; set, it
takes what fits and returns. An unknown bit is refused `-KOS_EINVAL` whole rather than masked,
so a flag this build does not know cannot read back as accepted, and nothing is stored on a
refusal.

One refusal is contract rather than omission:

- **A transport whose ring may have no consumer at all REQUIRES the flag and refuses
  `-KOS_ENOTSUP` on a request to clear it.** A blocking write there is unbounded: the USB CDC
  console issues no IN token until a host both enumerates the device and opens the tty, so a
  paced write would hang an un-cabled board at the first `printf` that fills the ring. A
  caller asking for back-pressure it cannot have is told so instead of being given a hang.

**The USB CDC console's output flows once a host configures the device**
(`system/include/kickos/driver/usb_cdc_device.h`).
It waits for no DTR rise and no line coding: bytes that reach the host before its opener sets
the terminal are read in the terminal's default mode, and an integrator who wants a host ready
first delays its own output. Each configuration opens the stream with the banner's identity rows,
ahead of what the ring holds. Until a host reads, a write takes what the ring has room for and
drops the rest. The controller of the Milk-V Duo answers at high speed as well: its bulk packets are 512 bytes there
and 64 at full speed, where the other USB consoles have 32. A TAP image waits up to 10 s after its plan line for its console to
drain (`tests/tap/tap.cc`), and then runs its arms whether or not a host read it.

**Where the lost count is reported, and why it is not a return value.** The unframed arm is a
plain send, and a plain send is released the moment the receiver takes the message, in the
sender's own context; the ring accept happens afterwards in the driver's, so the accepted
count does not yet exist when the sender resumes. Loss on that path is reported through
`stats.tx_dropped`, read off the hot path with `KOS_UART_STATS`. **That supports pacing, not
retry**: a writer can see its own loss but not learn which bytes went missing. A caller needing
an exact per-call count with retry uses the framed `KOS_UART_WRITE`, which already reports a
short accept in its result.
