<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# KickOS roadmap

What each milestone is, and what comes next. The open work is in `TODO.md`, where things stand is in
`STATE.md`, how a mechanism works is in `docs/`, and how a finished milestone was done is in git.

A milestone names a capability the kernel gains, not a date. Work that depends on no milestone is
"anytime coherence": it lands when it is ready.

## Numbers

- **This file is the only place a number is assigned.** Another document may cite one, never define
  one.
- **The plan is a direction, not a contract.** What the work finds may split, merge or renumber the
  steps still ahead. Only the version, `0.<milestone>.<step>`, never goes backward.
- **The ABI-freeze milestone has no number, on purpose.** It comes last, when the ABI is ready, and
  a number would claim a readiness nobody has.
- **Nothing is released before that freeze, so there is no legacy to manage.** What exists only
  because something else used to exist is deleted. A guard stays when it catches a mistake someone can
  still make today.

## Done

### M0: the x86 simulator

The real kernel and an unprivileged app run in one Linux process: scheduler, semaphores, syscalls and
an emulated MPU, in CI.

### M1: the first microcontrollers

KickOS runs on real boards across five instruction sets, each with a console, a tickless timer, a fault
dump and interrupts. Telemetry, the buffered console and clock bring-up came with it.

### M2: hardware memory protection

An access outside a task's memory faults on real silicon, on each chip that has a protection unit.

### M3: capabilities

A task reaches a kernel object only through a typed handle in its own table, with rights. A userspace
driver can take the console over, and the kernel takes it back to report a panic. The CPU clock can be
changed at run time.

### M4: the driver era, first part

Drivers are userspace tasks across the fleet. Root is unprivileged, configuration is Kconfig, and a
thread that faults dies alone.

| number | subject |
| --- | --- |
| M4.1 | The init and service seam |
| M4.2 | The first userspace console driver, on the K64F |
| M4.3 | The clock and pin services |
| M4.4 | A console driver per chip |
| M4.5.1 | CI hardening and the kernel audit follow-ups |
| M4.5.2 | Root unprivileged, stage 2, and the fleet built optimised |
| M4.5.3 | Root unprivileged, stage 3 |
| M4.5.4 | Root unprivileged, stage 4 |
| M4.5.5 | MPU region encoding per class of unit |
| M4.5.6 | The privileged-root option deleted |
| M4.5.7 | The weak-symbol seams removed |
| M4.5.8 | Tests and gates that can fail |
| M4.5.9 | The comment clean-up |
| M4.6.1 | Interrupts delivered to userspace, and the buffered UART driver |
| M4.6.2 | The USB CDC console, finished as M4.9.1 |
| M4.7.1 | The capability table reworked |
| M4.7.2 | The review findings on M4.7.1 |
| M4.7.3 | A table width per task, and a limit on the replies a task may owe |
| M4.7.4 | The legacy mechanisms deleted |
| M4.7.5 | Kconfig owns configuration, CMake keeps the build graph |
| M4.7.6 | The kernel moves to C++20 |
| M4.7.7 | Root becomes an ordinary pool thread |
| M4.7.8 | Timed waits and thread join |
| M4.7.9 | A thread that faults dies alone |
| M4.8.1 | One class interface per kind of driver, and one generic service over it |
| M4.8.2 | The host unit tests |
| M4.8.3 | The task: a set of threads that is one unit |
| M4.8.4 | What M4.8 left open |
| M4.9.1 | The USB CDC console |
| M4.9.2 | The atomic wrapper, a console reclaim on every chip that publishes, and USB on the i.MX RT1062 |
| M4.9.3 | The fleet sweep tool and the gates M4.9.2 found missing |

### M5: the driver era, second part

The remaining console and bus drivers, the IPC fastpath, several kernels in one simulator process, and
the single-core groundwork for multicore. Privileged code never runs on memory a thread can choose.

| number | subject |
| --- | --- |
| M5.1.1 | One atomic mechanism, and the IPC round trip measured |
| M5.1.2 | 64-bit syscall results, and the core index folded away on one core |
| M5.1.3 | Several kernels in one simulator process |
| M5.1.4 | The first I2C class contract, on the RX72M |
| M5.1.5 | The STM32F411 console driver |
| M5.1.6 | The IPC fastpath |
| M5.1.7 | The MPU and data-cache design corrected |
| M5.1.8 | Non-cacheable memory |
| M5.1.9 | The IPC fastpath on RX |
| M5.1.10 | The MPU image computed when it changes, not at every switch |
| M5.2.1 | Kernel stacks no thread can choose, and C library and C++ state per thread |

### M6: the MMU

A process with its own address space, on three 64-bit architectures, all on QEMU. How it works:
`docs/reference/architecture.md`, *Memory domains (the isolation unit)*.

| number | subject |
| --- | --- |
| M6.1 | The Cortex-A53 port on a one-to-one map |
| M6.2 | Translation, processes and enforcement |
| M6.3 | The RV64 backend, Sv39 and Sv48 |
| M6.4 | The x86_64 backend |
| M6.5 | Memory frames as capabilities |

### M7: multicore

Cores that meet the hardware conditions share one kernel. The others run one kernel image each and talk
over a ring (AMP). The conditions: `docs/reference/porting.md`, *One kernel over several cores, or one
kernel per core*.

| number | subject |
| --- | --- |
| M7.0 | The contract, and a configure that refuses a chip that does not qualify |
| M7.1 | Per-core state, and a second core that boots and idles |
| M7.2 | The kernel lock, the doorbell, threads and translation on every core |
| M7.3 | The GICv3 |
| M7.4 | The RV64 shared kernel |
| M7.5 | A cancelled thread never parks, on every board |
| M7.6 | The i.MX 8M Plus EVK port |
| M7.7 | AMP |
| M7.8 | Calls to another node through an ordinary endpoint |
| M7.9 | Thread placement: a priority ceiling, a core mask, isolated cores |
| M7.10 | The ESP32 shared kernel |
| M7.11 | AMP as one image per node |
| M7.12 | The RP2350 as two images, and more than two nodes |

### M8: faster IPC and interrupts

The IPC and interrupt paths were fixed, de-duplicated, then optimised, in that order, against a frozen
measurement.

| number | subject |
| --- | --- |
| M8.1 | Task end and address-space teardown |
| M8.1.1 | An app declares itself, a test names its subject |
| M8.2 | The AMP window and calls to another node |
| M8.3 | Grant ownership, copies that may fail, object budgets per task |
| M8.4 | The gates, the CI matrix and the bench arithmetic |
| M8.5 | De-duplication in the kernel and the arch backends |
| M8.5.1 | A budget that binds per kind of object, and the package built out of tree on every arch |
| M8.6 | De-duplication in the build, the gates and userspace |
| M8.6.1 | A console line is never split, and every chip has a ring |
| M8.6.2 | The audit of the static gates |
| M8.7 | The baseline measurement, and an end-to-end instrument |
| M8.8 | Shorter switch and wake paths |
| M8.9 | Reply and receive in one call, and a notification bound to the same wait |
| M8.10 | Address-space identifiers, and C library state above one core |
| M8.11 | The RISC-V switch cost, measured and left alone |
| M8.12 | The exit measurement, frozen |
| M8.13 | What M8 left open |

### M9: the kernel lock

One big kernel lock stays, with a ready queue per core and a ring per pair of cores under it. The
reasons are in `docs/reference/architecture.md`, *Why one kernel lock*. It was measured on two ESP32
cores and on x86_64; the RK3588-class port of M11 measures it again on silicon.

| number | subject |
| --- | --- |
| M9.0 | The survey of other kernels, and per-thread kernel stacks kept |
| M9.1 | A fair lock where the architecture allows one |
| M9.2 | Ready queues per core, and an interrupt line pinned to the core that claimed it |
| M9.3 | Merged into M9.2 |
| M9.4 | Rings between cores; a scheduler outside the lock refused, its measured gain too small |
| M9.4.1 | x86_64 above one core |
| M9.5 | The single kernel lock retained, with a queued lock on x86_64 |
| M9.6 | Whole console lines across cores |
| M9.7 | A gate on who holds the scheduler lock, and the exit measurement |
| M9.8 | The small C library (newlib-nano) on Cortex-M |
| M9.9 | The two ESP32-C6 cores as an AMP pair from one flash image |

### M10: static composition

A system is one file that names its tasks, devices and rights. A host tool checks it against the chip and
board files and emits a table, and a resident init starts the tasks and restarts them. Design:
`docs/design-m10-composition.md`. KickOS also gained its own toolchain, MPU tasks that are images of
their own, and C++ threads.

| number | subject |
| --- | --- |
| M10.0 | The design, from three example systems |
| M10.1 | The kernel's share of composition |
| M10.1.1 | x86_64 address spaces on q35 |
| M10.1.2 | The ABI changes designed, and the fleet baseline |
| M10.1.3 | An authority to create tasks |
| M10.1.4 | The right to hand out receiving, and `ECONNREFUSED` |
| M10.1.5 | Task deaths and first receives reported to the creator |
| M10.1.6 | A list of windows given at spawn |
| M10.1.7 | The kernel picks a window's address on MMU boards |
| M10.1.8 | The x86 port grant |
| M10.1.9 | x86-64-v3 as the x86 minimum |
| M10.1.10 | The address-range default, and the exit record |
| M10.2 | The KickOS toolchain, built from pinned sources |
| M10.2.1 | Its design |
| M10.2.2 | The recipe, and Cortex-M |
| M10.2.3 | AArch64 and RISC-V |
| M10.2.4 | x86_64 |
| M10.2.5 | ESP32 and RX |
| M10.2.6 | The vendor toolchains dropped, and prebuilt packages |
| M10.2.7 | The exit record |
| M10.3 | The host tool |
| M10.3.1 | The design corrections |
| M10.3.2 | The chip and board files and their schemas |
| M10.3.3 | The composition schema |
| M10.3.4 | The export manifest and the driver catalogue |
| M10.3.5 | The checks on encoding, enforcement and memory type |
| M10.3.6 | The checks on supply, scheduling and authority |
| M10.3.7 | The emitted table |
| M10.3.8 | The first default compositions |
| M10.4 | The target side |
| M10.4.1 | Its design |
| M10.4.2 | The cost model corrected |
| M10.4.3 | The kernel's share for the init |
| M10.4.4 | The lookup library |
| M10.4.5 | The init: start, restart, watch, end |
| M10.4.6 | The `KickOS::` package names |
| M10.4.7 | System targets built from a composition |
| M10.4.8 | Packaged drivers started by the init |
| M10.4.9 | The three example systems running |
| M10.5 | Every board and app on compositions |
| M10.5.1 | Its design |
| M10.5.2 | Chip headers generated from the chip files |
| M10.5.3 | x86_64 apps through `add_executable` |
| M10.5.4 | A chip file, a board file and a default composition for every board |
| M10.5.5 | The smallest boards measured |
| M10.5.6 | The out-of-tree examples |
| M10.5.7 | The driver catalogue completed |
| M10.5.8 | Shared memory between AMP nodes |
| M10.5.9 | The nodes of a partition checked together |
| M10.5.10 | Host and emulated apps on compositions |
| M10.5.11 | Board apps on compositions |
| M10.5.12 | The selftest as a task |
| M10.5.13 | The old ways to compose a system deleted |
| M10.5.14 | The fleet sweep and the review |
| M10.6 | The clean-up: the same features with less code |
| M10.6.0 | The misses found after M10.5 |
| M10.6.1 | The archives trimmed |
| M10.6.2 | The gates and CI audited |
| M10.6.3 | De-duplication after M10.5 |
| M10.6.4 | No self-test code in the kernel |
| M10.6.5 | The console contract, the lean build, C library locks |
| M10.6.6 | The kernel kept out of user pages by hardware |
| M10.6.7 | A mutex that takes no syscall when free |
| M10.6.8 | Semaphores and clock reads in user mode where possible |
| M10.6.9 | An MPU task as an image of its own |
| M10.6.10 | C++ threads and C library conformance |
| M10.6.11 | The hardware tail, and the bench pass |
| M10.6.12 | The test suite audit, and a sleep queue per core |
| M10.7 | The API a usable kernel needs |
| M10.7.1 | Time as types, and a deadline on every wait |
| M10.7.2 | One call ties an event source to a notification |
| M10.7.3 | Creating a task no longer waits |
| M10.7.4 | Ending a task no longer waits |
| M10.8 | The audit fixes and the close |
| M10.8.1 | The Cortex-M trap entry |
| M10.8.2 | Kernel fixes |
| M10.8.3 | Service and composition fixes |
| M10.8.4 | The ESP32-C6 LP core confined to its slice |
| M10.8.5 | ESP32-C6 tasks run from flash under AMP |
| M10.8.6 | A wild stack on Cortex-M ends only its task |
| M10.8.7 | RX interrupt vectors |
| M10.8.8 | Blocking calls between nodes |
| M10.8.9 | One console per AMP node, and a relay for the others |
| M10.8.10 | Bounded unmap passes, and a buddy frame allocator |
| M10.8.11 | The documentation pass |
| M10.8.12 | The ESP32-C6 bus gate and LP core |
| M10.8.13 | The second audit's fixes |
| M10.8.14 | The test stack bounds |
| M10.8.15 | The Teensy 4.1 kernel in on-chip memory |
| M10.8.16 | The close: the silicon still owed goes to M11 |

## Now

### M11: back to the driver era

Every peripheral class behind one contract, on every chip that has it.

| number | subject | state |
| --- | --- | --- |
| M11.1 | The NS16550 UART driver in userspace, on RV64 `virt` | landed |
| M11.2 | The PL011 UART driver in userspace, on arm64 `virt` and the RP2040/RP2350 | landed |
| M11.3 | An arm64 kernel entered at EL2 drops to EL1 | landed |
| M11.4 | The I2C class contract | landed |
| M11.5 | Device names: `/raw` windows, and board devices named by class | landed |
| M11.6 | A driver names its device by its place in the spawn list | landed |
| M11.6.1 | The UART class rules: rate, noise, counters, parity | landed |
| M11.6.2 | One task runs one driver several times | landed |
| M11.7 | The clock and reset service in userspace | planned |
| M11.8 | Pins owned by a task | landed |
| M11.8.1 | Pad settings in the board file, and the UART pin roles | planned |
| M11.8.2 | One GPIO class for every chip | planned |
| M11.8.3 | A task waits on a pin's edge or level | planned |
| M11.8.4 | Program names, arguments and driver start leave the kernel | planned |
| M11.8.5 | Program headers checked when the system is built | planned |
| M11.8.6 | A region board takes memory back when a task ends | planned |
| M11.9 | A class opened by name reaches a local engine or a service, and a UART that is not the console | planned |
| M11.9.1 | Rights belong to the task | planned |
| M11.9.2 | One event says that a task is fully gone | planned |
| M11.9.3 | A creator gives a new task its budgets out of its own | planned |
| M11.10 | The kernel places every mapping on MMU boards | planned |

**After M11.10, one pull request per chip**, one at a time. Each moves its engines onto M11.4 to M11.9
and runs the silicon tests `TODO.md` lists for it: the K64F, the XMC4800, the STM32F411, the RP2040 and
RP2350, the ESP32, the ESP32-C6, the i.MX RT1062, the RX72M and the i.MX 8M Plus. Each gets its number
here when it opens.

**Creating a task, M11.8.4 to M11.9.3.** The target: the kernel knows tasks, and nothing about programs;
the static composition is data the init reads. A loader for programs the build did not declare then uses
the same calls, which is the third layer of `docs/reference/architecture.md` (*Three layers*). Each step
is useful alone.

- **M11.8.4, names, arguments and driver start.** The lookup of a program and of its instances by name,
  the reading of argument strings, and the special path that starts a packaged driver leave the kernel. A
  library function finds the program's number and packs the arguments; the init builds a driver as it
  builds any program. A user creates a task by its program's name, with no handle to find and close. A
  creator that starts a console driver first hands the console over by a call of its own. The right to
  start one program is later an endpoint to the service that starts it. Depends on nothing. It comes
  before M11.9, which also changes how a driver starts.
- **M11.8.5, program headers.** A program header is the small block of facts at the head of each program
  in the image: where its parts are, their sizes, what it declares. The build checks it, and the boot no
  longer does. The kernel keeps one test, that it and the programs come from one build. A user notices one
  thing: a header damaged in flash is no longer named at boot. Depends on nothing, and follows
  M11.8.4.
- **M11.8.6, memory comes back.** Without an MMU, a block a task reserves at run time is never given back,
  so a task that reserves some and restarts again and again uses up the board's RAM. Each task gets one range
  of memory instead, as large as its budget says, and reserves its blocks inside it. When the task is gone the
  whole range is free at once, as an address space is on an MMU board, and a restart finds the same range,
  empty. The tasks of a creator end with it, on every board: memory is lent only by a creator to a task it
  creates, so no borrower is left with a window on a range that was reset. A device that a dead driver left
  writing then reaches that driver's own range only. No call frees a single block: a program that wants to free
  uses its heap, which is the library's business. A user notices that `ram_bytes` is really set aside, so
  a budget larger than its use costs RAM. Depends on nothing; M11.9.3 needs it.
- **M11.9.1, rights belong to the task.** The capability table, the authority and the device windows
  become the task's, and a thread create passes none of them. The reason is one definition of a task on MPU
  and MMU boards. The MPU set per thread came from the first generation of KickOS, and it makes the same
  program behave differently on the two. A worker thread, a `std::thread` included, then reaches all its
  task holds, on every board. What goes with it: on an MPU board a worker that writes to its own task's
  device by mistake no longer faults, a worker cannot hold less authority than its task, and its exit no
  longer closes what only it held. The window limit counts per task, so a task that hosts several drivers
  may no longer fit. A running task may still take a new device window for itself, where it has the right to;
  the window is then its whole task's. The capability tables keep their chunks, which M11.9.3 needs. Depends on M11.8.4: the
  init must already give a driver its windows and lines.
- **M11.9.2, one event for a task that is gone.** The watch on a program's instance leaves the kernel.
  `KOS_TASK_DEAD` comes to mean that nothing of the task is in the way of the next one, its interrupt lines
  included. A user notices that only a task's creator can wait for it to be gone. Depends on M11.9.1: a
  create that is refused must leave nothing that is still dying.
- **M11.9.3, budgets come from the creator.** The task declarations leave the kernel. A create states the
  new task's budgets, priority limits, cores and authority, the kernel takes the budgets from the
  creator's own, and they come back when the task is gone. The compose tool proves before the boot that
  the sums fit. A user notices that each page of memory is given once, so a composition with
  many tasks may have to state smaller figures. It costs a little RAM
  per task. Depends on M11.8.6, M11.9.1 and M11.9.2.

`TODO.md` (*Creating a task*) holds what each step still has to settle.

**Planned, no number yet:**

- the arm64 boot steps 2 to 4: user addresses that are not physical ones, the Linux Image header, the
  EFI wrapper;
- RV64 in S-mode under OpenSBI;
- DMA, on regions the composition declares, with an IOMMU's confinement as the most it can offer;
- the i.MX 8M Plus partition gate (RDC), and its Cortex-M7 as an AMP node;
- an RK3588-class port, which measures M9's lock again on eight cores and rules on core clusters of
  unequal speed;
- link-time optimisation of the kernel on the microcontrollers;
- flash programming;
- the PWM, timer and communication classes;
- the SPI class: validation shared by the engines, and their differences settled.

## Next

### M12: KickCAT as the reality check

KickCAT, an EtherCAT stack, is ported to the driver APIs. If it needs an API to change, the API changes.
It waits for the end of M11, because it judges a finished surface.

## Later

- **Earliest-deadline-first and rate-monotonic scheduling**, as other policies behind the scheduler's
  interface. Periods, deadlines and execution budgets in a composition come with them, and wait for a
  kernel that meters budgets at every switch.
- **A power manager.** Clock states, idle and voltage policy in a userspace service. Waits for the
  clock service (M11.7).
- **Services found by name at run time.** Today the composition fixes the names.
- **Programs loaded at run time**, each isolated. Waits for storage and for M11.9.3.
- **A run loop library**, over the notifications.
- **Introspection** of the running system.
- **POSIX and CMSIS-RTOS2 layers.**
- **A TLSF heap.**
- **AMP on the RP2040.**
- **Renode in CI.**
- **The kernel in the ARMv8-M Secure state** (TrustZone), apps in Non-secure. It hardens the kernel and
  does not replace the MPU. Waits for the kernel to run under an MPU map of its own; `TODO.md` holds
  both.
- **x86_64 on a real PC.** Waits for a disk bootloader and the device drivers.
- **An AMP pair where only one core has an MMU.** The Milk-V Duo (CV1800B) is the candidate.
- **The end of the KickOS journey** (`docs/journey/`): an SPI driver chapter on QEMU, and a test that
  runs every stop.

## Refused

Do not propose these again without new facts.

- **AMP by convention on cores that could share a kernel.** A partition nothing enforces is not isolation.
  The ESP32's two cores meet the conditions for one kernel, so they share it.
- **A better kernel console** (ordered, faster, or with input). A driver in the kernel is the one accepted
  exception, because something must print before any driver runs and at a panic. Publish and reclaim exist to
  end its use early, so it is not improved.
- **Devicetree, ACPI or any discovery at boot.** The chip and board files under `platform/` are the only
  description of the hardware.
- **A kernel build per app.** One kernel build, then as many apps as wanted. A build per app cost 12 to
  19 times the rebuild time and saved 640 bytes at best.
- **Periods and execution times checked by the host tool alone.** Without a kernel that meters budgets,
  the check looks like a guarantee and is not one.
- **A task created empty, then filled by small calls and started.** It takes about twice the traps, every
  other call must know what to do with a half-built task, and each program that passes a list pays for the
  loop.
- **A shorter RISC-V context switch.** The gain is a few percent, for a second frame layout in the
  switch code: `docs/reference/porting.md`, *One frame for every RISC-V switch*.
- **Work taken out of the kernel lock.** The measured ceiling of a scheduler pass's switch half was
  below the 5 percent the change had to earn. An IPC path local to one core, beside the lock, was faster
  while most pairs stayed on their core and 6.35 percent slower when every pair crossed, and it needs a
  second exclusion protocol. A lock per object was refused from the source, not measured. All three:
  `docs/reference/architecture.md`, *Why one kernel lock*.
