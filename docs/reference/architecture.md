<!--
SPDX-License-Identifier: CECILL-C
Copyright (c) 2026 Philippe Leduc
-->

# KickOS -- Architecture

KickOS is a small **microkernel** RTOS with a clear userspace/kernel separation, MPU-first
per-domain isolation, an event-driven **tickless** scheduler, and a **first-class x86 host
"sim"** that runs the real kernel + userspace as one Linux process.

It draws design ideas (studied, never copied -- see *Licensing*) from
**NuttX** (structure/porting/build-modes), **Argon RTOS** (C++ substrate),
**RIOT-OS** (tickless scheduler + native/host port), **ChibiOS** (tickless time-delta timers,
HAL, MPU sandbox), **microC/OS-III** (RR-within-priority + per-task quantum, task-local signaling,
introspection), **RT-Thread** (scalable footprint, device framework, POSIX/CMSIS-RTOS2 compat),
**Eclipse ThreadX** (preemption-threshold, MPU-isolated loadable Modules), **RTEMS**
(pluggable schedulers incl. EDF/rate-monotonic, SMP, newlib), and -- for the microkernel
paradigm itself -- **seL4** (capabilities, a minimal privileged kernel, IPC-centric design,
badged endpoints, static capability distribution) and **Zircon** (typed handles, channels,
`wait_many`).

## Design pillars

- **Clear userspace/kernel separation** -- privileged kernel, unprivileged threads, syscalls
  across an SVC boundary. Microkernel, not monolithic.
- **MPU as a first-class citizen** -- isolation is per **memory domain** (see below): threads
  share memory within a domain, domains are MPU-isolated from each other, and the MPU is
  reprogrammed on every context switch-in.
- **Proper scheduling** -- event-driven FIFO scheduling that can switch on *any* event (yield,
  block, word wake, device IRQ), **not** only a periodic tick. Round-robin is available;
  the tick is optional/forced, never the sole trigger -> a **tickless** core.
- **First-class host/x86 "sim"** -- kernel + userspace as one Linux process for hardware-free,
  CI-friendly testing: the real kernel runs under CTest on the host, no board or emulator needed.
- **C++ first-class** -- kernel in **freestanding C++** (`-fno-exceptions -fno-rtti`); userspace
  is **full C++** (exceptions/RTTI allowed there).
- **Low barrier -- seL4's paradigm, not its ceremony.** The UX benchmark is the sibling
  **KickCAT**: easy to use, easy to tweak, no big machinery -- *you write a `main`, and that's it*;
  the provided userspace libc/runtime already does most of the job for a basic app (this is what
  M0.3's OS-agnostic `main` entry delivers). Two axes: **app authors** -- a plain app never writes
  a capability manifest to print "hello"; the runtime/root task wires a **sane default capability
  set**, and cap customization is opt-in for advanced users (easy things easy, hard things
  possible). **Porters** -- adding a CPU means implementing the small **arch/chip seam** (`arch.h`
  + mpu/irq/timer/context backends), not restructuring the kernel; tractable for anyone who's done
  a NuttX port. This is a hard constraint on the capability model: capabilities must hide
  behind defaults, never resurrect the "CapDL manifest just to boot hello world" friction that
  makes seL4 painful to start with -- and hard to bring up on a new core.

## North star (long-term direction)

<!-- The sentence on `read`, `open` and `socket` below is a design rule of the maintainer: leave it as it is. -->

KickOS aims to be a **minimal microkernel RTOS in the seL4 tradition**: the smallest useful
privileged kernel -- threads, protection domains, IPC, capabilities, IRQ routing -- with
*everything else* (filesystems, networking, console, device drivers) as **unprivileged userspace
servers reached by IPC**. The design choices already made are downstream of this goal, not
incidental: **capabilities, not fds or global ids** for object access (a typed handle table per
task -- ambient authority contradicts the isolation pillar; see "Object model, capabilities &
IPC" below); a **deliberately minimal
syscall surface** (`read`/`open`/`socket` are userspace stubs over IPC to servers, never kernel
calls -- the debug console `write` is the sole sanctioned exception, cf. `seL4_DebugPutChar`);
and **services published by static capability distribution** (seL4/CapDL-style -- the root task
grants each client exactly the endpoint caps its manifest allows), with **badged endpoints** to
authenticate callers. This fits the static-allocation, deterministic-RTOS ethos far better than a
runtime name server.

**Three layers, and a system stops at the one it needs:**

1. **The microkernel**: the mechanisms above, and nothing else.
2. **The static composition**: the drivers, and the services a monolithic kernel would contain, as
   tasks that a composition file names and the init creates at boot. What they hold is checked when
   the system is built. An embedded system stops here and pays nothing for the next layer.
3. **Dynamic tasks**: programs the build did not declare, loaded and created at run time by a
   service of the second layer. They are mostly meant for application processors, which have an MMU.
   An MPU part is not excluded: its RAM, flash and region count set the limit, not the kernel.

Both kinds of task are to come from one mechanism. A static composition decides earlier, it does not
work differently: the init creates its tasks from a table, with the calls a loader would use. Two
things are missing. The kernel still reads the declarations of the composition's programs itself, and
nothing loads a program yet.

**MPU-first, but not MPU-only, and the MMU half is no longer aspirational.** Most of the fleet
isolates on an MPU (PMSA, no address translation), and the **Domain / address-space seam is kept
backend-agnostic** so that a **VMSA (page-table / MMU)** backend slots in behind the same
abstraction. **Three such backends ship**: `armv8a` on `virt_arm64` and `imx8mp` (VMSAv8,
EL0/EL1, a fixed granule and level count), `rv64imac` on `cv1800b` (Sv39) and `virt_rv64` (Sv39 or Sv48, selected per
config variant) and `x86_64` on `q35`. A chip declares which family it is by its chip file's
protection unit, a region unit or `mmu`, never both, and the configure holds Kconfig's selection
to it. What has NOT been witnessed is a translating backend on real application-class silicon:
every translating board (`qemu-arm64`, `imx8mp-evk`, `qemu-riscv64`, `qemu-x86_64`) runs under
QEMU, so the discipline the seam was designed for is proven under QEMU and not on a part. The design claim the seam makes is unchanged and now measured rather than
promised -- keep MPU/PMSA and VMSA specifics in the **arch/chip layer**, never leaked into the core
or the syscall ABI (the same arch-neutrality the non-ARM **RX72M** target exists to prove). "One
address-space abstraction, MPU *or* MMU behind it" is the shape the tree has; see
`porting.md` for what each backend does and `boards.md` for what is witnessed where.

**Per-task kernel memory is the recorded direction, and is not built** (maintainer, 2026-10-22).
Today each kernel pool is sized from the task budgets the composition declares (*Object model,
capabilities & IPC* below). The direction: memory records with generations, revocation both
immediate and lazy, physical reuse after a grace period, mapped frames held by their mappings, and
the payer an instance identity with a generation; no derivation tree and no sweep of holders.
Nothing in today's pool sizing may be hard-wired so that this becomes a rework.

### Non-goals -- seL4 machinery deliberately NOT adopted

"In the seL4 tradition" is a statement about the *shape* of the system, not a commitment to its
mechanisms. Four are refused, and each is refused on **arithmetic**, not on taste -- which matters,
because "we are seL4-like" otherwise reads as a promise that these are coming.

- **No untyped memory and no `Retype`.** The kernel owns the arena and bump-allocates it, by
  design. It keeps one free range, the largest alignment run-up a block skipped, for a later
  block that fits it, and frees no block (`arch/common/ram_arena.h`). Each task has one range of it,
  set aside at boot, which is reset whole when the task starts again (*A task's RAM on a region
  board*, below). How much memory a task may
  obtain is its budget, stated by its composition or else the board's default
  (`KICKOS_BUDGET_RAM_BYTES`, `KICKOS_BUDGET_PAGES`); no authority is asked. Grant admission (Rule 7)
  then checks each way memory reaches a thread: a spawn or task grant, a self-grant,
  `kos_ram_alloc`, and on a translating board a frame run's create and map, which also needs a
  capability on the address space.
  Untyped/Retype answers "which memory may this task obtain and from whose budget", and a
  single-owner static arena answers it already, without a derivation object per allocation.
- **No CNodes and no hierarchical CSpace.** A capability handle is one flat unsigned 32-bit word
  (`kos_cap_t`) packing a **16-bit** table index against a **16-bit** generation
  (`kernel/include/kickos/cap.h`). Both widths are FIXED fleet-wide and neither is derived from
  a table width, so the same logical capability prints the same value on every board. The
  word is spendable in full because the handle shares no 32-bit word with an errno: a minting
  syscall answers its status and the handle in two halves of its result. The all-ones index
  is never a slot, which is what makes `KOS_CAP_AUTHORITY` unmintable. `KOS_CAP_NONE` is 0, so a
  zeroed struct holds no capability: slot 0 is the standard output's, and its generation is 1 in every
  table. A table
  is at most `KICKOS_CAP_WIDTH_MAX` (248) slots wide, whole chunks within the byte the kernel
  counts a table's IRQ capabilities in (`cmake/cap_geometry.cmake`). **No board states a width at
  all**: a task has one table, for all its threads, taken whole when it is created and never grown.
  The composition states its slots, `caps: N`, and the composer computes the rest in whole chunks:
  root, which is the init, gets the reserved indices plus the most it holds at once, and a task
  that states none gets the reserved indices, one slot for each object its budgets allow and one
  for each capability it is passed. So a task within its budgets finds a slot for each object it
  creates; the badged copies it mints itself are on top. Widening a table does not renumber anything.
  Hierarchical CSpace exists to address a
  space too large to index directly; at that size the guard/radix machinery would cost more than
  the space it organises. What actually keeps tables small is not the field width but the
  **static** allocation: one slab holds a run per task. A run is NOT one width, so the
  slab is the sum of every task's `caps`, the init's and the reserve's, in whole
  chunks of 8 entries of 16 bytes, in `.bss`. The composer refuses a table past the ceiling, or
  narrower than what its task is passed (`supply.cap-width`), and emits the slab's size with
  the other pool sizes, which is the figure to read rather than this formula.
- **No derivation tree and no recursive revoke.** Refcounted last-close plus cap-generation
  staling already gives the property that matters (a revoked capability stops working, and a stale
  handle cannot be resurrected). A derivation tree buys *transitive* revoke, which needs
  per-capability parentage, and `CapEntry` is a fully-spent 16 bytes with nowhere to put a parent
  link: the object handle, type, rights and cap-gen, a `CAP_WATCH`'s declaration byte, the 32-bit badge, and the pool slot's whole
  32-bit generation beside the handle. A DEAD entry's `obj` word carries the run's free-list
  links, so even an empty slot has nothing free. A problem a bigger table makes
  worse rather than better.
- **No per-instance (per-pin, per-clock, per-line) capabilities.** Take a part with **100 muxable
  pins**. The cost is not addressing -- the index field would reach them -- it is
  that a run is **statically reserved for every task that may hold them**, in whole chunks: 100
  slots rounds to 13 chunks = 104 reserved slots, 1,664 bytes of `.bss`, for each such task, and
  for the init, which hands them out. So the cost scales with the tasks and not with the pin count.
  So authority is granted per *class*, the bits `AUTH_MEMORY`, `AUTH_PINS`,
  `AUTH_PSTATE`, `AUTH_IRQ`, `AUTH_SYSTEM`, `AUTH_CONSOLE`, `AUTH_TASKS`, `AUTH_BUS_MASTER`,
  `AUTH_BOOTLOADER` and `AUTH_REALTIME`, rather than per instance. A pin has an owner all the
  same, outside every capability table: the kernel keeps one byte per pin naming the task that
  holds it, `kos_pinmux_set` answers `-KOS_EACCES` for any other pin, and `AUTH_PINS` is the
  init's alone, to give a task its pins when it creates it. Any other creator lends pins its own
  task holds, until the new task ends.

What these share is that a run is statically reserved for every task -- the task record holds
only a pointer to its slot's chunk *directory* row, and the entries live in one slab carved at
boot -- which is what keeps tables at the widths the composer computes, whole chunks of 8,
regardless of what the handle codec could address. If that ever changes, two
of the four deserve revisiting -- the CNode and per-instance bullets. The untyped-memory bullet
never depended on table size at all, and the derivation-tree bullet gets *stronger* as tables
grow. But the
static-allocation ethos is not going anywhere, so the honest expectation is that these stay refused.

## Targets

KickOS runs on a host `sim` (x86-64), a fleet spanning four MCU ISAs (Arm-M, RXv3, Xtensa LX6 and
RV32), and three translating application-class ISAs (armv8a, rv64imac and x86_64, all under QEMU).
`boards/` is the list; the targets below are the MCUs, each earning its place by proving a
distinct point about the arch/chip seam:

- **FRDM-K64F** -- Cortex-M4F, NXP **SYSMPU** (bus-master protection with a 32-byte granule, not
  the ARM core MPU). It is also the chip that proved a protection unit on a *bus-slave*
  port cannot gate peripherals at all (see *Memory domains*).
- **XMC4800** -- Cortex-M4F, ARMv7-M PMSA: the M2 reference pair's ARM half, and the canonical
  per-task peripheral-isolation proof (a granted MMIO window works, an ungranted poke faults).
- **RP2040/Pico** -- Cortex-M0+, ARMv6-M PMSA core MPU (8 regions).
- **RP2350/pizero2350** -- Cortex-M33: ARMv8-M **PMSAv8**, a different descriptor shape
  (`base`+`limit` with MAIR indirection, not pow2 sizes) reached through the same seam.
- **STM32F411** -- Cortex-M4F, ARMv7-M PMSA core MPU.
- **i.MX RT1062/Teensy 4.1** -- Cortex-M7: the one **speculating** MCU core in the fleet, which is why
  a chip may declare thread-invariant *fixed* MPU regions (`kickos_arm_mpu_fixed`) to wrap
  unbacked external apertures as Device before the caches come up.
- **nRF51/micro:bit** (Cortex-M0, no MPU and no unprivileged mode) and **SAM3X8E/Due** (Cortex-M3,
  whose MPU no build drives) -- the builds that enforce nothing, proving the arch layer degrades
  cleanly.
- **QEMU `mps2` and `an505`** -- emulated Cortex-M3, M4 and M7 (PMSAv7) and Cortex-M33
  (PMSAv8) parts for CI.
- **Renesas RX72M** -- RXv3, *non-ARM*, has an MPU: the architecture-honesty check that `arch.h`
  carries no ARM-isms, and a second, independent MPU backend for M2.
- **ESP32 (Xtensa LX6)** and **ESP32-C6 (RV32IMAC)** -- two more non-ARM ISAs. The C6 has RISC-V
  **PMP** (an M2 backend, shared with QEMU `virt`); the Xtensa part has neither a per-thread MPU nor
  a privilege split, which forces the isolation model to treat both as *optional* per-arch
  capabilities (best-effort where absent).

**MPU hardware programming is target-specific (chip or arch), not one shared routine.** The
switch-in `arch_mpu_apply()` only **stashes** the incoming region set (one shared stash on
armv6m, armv7m and rv32imac; RXv3 keeps its own, and the sim records the set and opens the arena
to the kernel until the incoming thread's return to user mode); `kickos_arch_mpu_commit()`
**programs the hardware** from the context-switch
epilogue, after the physical swap, and is the per-target definition -- K64F SYSMPU, ARM
PMSAv7/v6-M (XMC4800, F411, i.MX RT1062, RP2040; the shared fallback TU
`arch/arm/common/kickos_arch_mpu_commit_default.cc` over the descriptor writer in
`arch/arm/common/arch_arm_mpu_pmsav7.cc`), RP2350 PMSAv8, C6/virt RISC-V PMP, RX72M MPU.
Every backend but the PMP writes only the descriptors whose words changed, against a record
of what the hardware holds (`porting.md`, "MPU commit").
The set of enforcement-capable chips is not a list to
maintain by hand: the chips select `HAS_MPU` in `arch/Kconfig`, which is what makes the
enforcing posture selectable at all, and a chip states its region unit in its chip file. The two
declarations are held together twice: `tests/static/check_chip_kconfig.sh` reads every chip file
against the selects, and the configure refuses an enforcing configuration on a chip whose file
states no region unit. A configuration asking for enforcement on a chip that declares neither is refused -- by Kconfig on
the unmet dependency, or by the gate or the configure if the two ever disagree -- rather than
becoming a silent no-op.

---

## Licensing & clean-room discipline (hard constraint)

- **License: CeCILL-C** (French, GNU LGPL-compatible, file-level copyleft). `LICENSE` + SPDX
  `SPDX-License-Identifier: CECILL-C` headers on every source file. The exception is
  `conan/toolchain/patches/`, patches to third-party code under that code's licences: the GCC
  and binutils patches GPL-3.0-or-later (one with the GCC Runtime Library Exception), the newlib
  patches the notices of the newlib files they change.
- **Inspired, never copy-pasted.** The inspirations carry licenses of their own. We study their
  designs/algorithms/APIs and write our own code -- no lifting source,
  comments, or file structure verbatim. Ideas from a specific project are attributed in a design
  comment/doc, not by copying its implementation.
- KickCAT (`../KickCAT`) is a separate project; it is *used*, not vendored.

---

## Guiding invariants

1. **One porting layer.** All arch-specific behavior sits behind the `extern "C"` `arch_*` seam
   in `arch/include/kickos/arch/arch.h`. Adding a target = implementing that interface;
   kernel/lib/user code is arch-agnostic.
2. **Scheduling funnels through one policy.** `policy_pick_next()` is the one place the next
   thread is chosen. `pick_and_seat()`, reached through `sched::reschedule()` and
   `sched::resched_after_wake()`, books almost every switch; the IPC fastpath books one straight
   to the server it hands to (`sched::switch_prepare`), wild-stack containment books one after it
   kills the offender, and boot enters through `sched::start()`. The tick is one optional caller
   among many.
3. **Tickless by default.** No mandatory periodic interrupt; a single "next-event" timer is
   armed for the earliest deadline. Pure-FIFO idle arms nothing.
4. **Identical userspace across arches.** A userspace app links the **KickOS toolchain's** newlib
   and libstdc++ on every target (see the layered libc model in the toolchain-libc lesson below).
   The sim is no exception: its programs are built by the toolchain's `x86_64-elf` GCC and call
   nothing of the PC's libraries. Its kernel and `arch/sim` alone are the PC's compiler's, over the
   PC's C library.
5. **Static allocation first, heap optional.** Kernel objects support link-time-static
   placement so a system can run with the heap disabled.
6. **Dual API in userspace.** A plain C syscall layer with ergonomic C++ RAII wrappers on top.
7. **Instance-scoped state, no hard singletons.** Kernel + sim state hangs off an instance
   handle, so the nodes of an AMP image that share one copy of it each have a kernel of their own
   (`KICKOS_MULTI_INSTANCE`). Kernel **objects** (TCBs, endpoints) live in generational pools inside the instance, and the **runtime core**
   (scheduler/time/syscall pools/sim arch) is aggregated into a `Kernel`/`Instance` struct reached
   via a compile-time-selectable `kernel()` accessor (a static singleton for size; keyed on the
   core where nodes share an image). Several simulated boards are several processes, each with one
   kernel (`arch/sim/start.cc`).
8. **Dependency inversion -- the app consumes the kernel.** The application owns the top-level
   build; KickOS is a prebuilt package (libraries + headers + startup + board linker script +
   flags) consumed as a plain `add_executable` linked against the exported `KickOS::kernel` and
   one system target, `KickOS::system_default` for the board's default composition. The kernel's
   root thread calls one init seam `kickos_init_entry(argc, argv)` (`<kickos/sys/init.h>`) after
   kernel init. An image linking `KickOS::kernel` takes it from its system target's
   `KickOS::init`, which walks the image's composition and grants each task the authority its
   `authority:` list declares. An image's global ctors run once, in whichever of its threads
   enters it first: the init's in root BEFORE the seam, the app's in the entry thread of the first
   task the init starts (`kickos_image_start_once`), and on a translating board again, once, in
   every other space, whose data starts from the image's pristine copy, ahead of the entry of
   whichever of its threads runs first (`kickos_task_start`); RETURNING from the seam is a
   single-shot shutdown with that status --
   through the `kos_shutdown` syscall, so it needs `AUTH_SYSTEM` and panics `"root: shutdown
   refused"` if root narrowed that bit away -- and a persistent init never returns
   (parks/loops). A missing init is a build-time error, never a silent fallback.
9. **Conventions.** `style.md` is the contract: Allman everywhere, 4-space indent, traditional
   include guards, no ternary, spelled logical operators, fixed-width types, and comments only for
   hidden constraints. Shared in shape with the sibling projects `../KickCAT` / `../kickmsg`.
   There is no formatter; static gates hold the rules `style.md` marks **gated** (the ternary,
   `while (true)` and include-guard rules among them), and review holds the rest.

### How KickOS differs from its inspirations

None of them combine MPU-first per-domain isolation + a microkernel SVC boundary + a first-class
x86 sim. Most (RTEMS, microC/OS, RT-Thread core) are flat-memory. **ThreadX Modules** and
**ChibiOS/SB** are the closest prior art and the references we lean on for the isolation model.

Key borrowed ideas, attributed:

- **NuttX** -- `FLAT`/`PROTECTED`/`KERNEL` build-mode taxonomy (KickOS is a **PROTECTED build** on
  every board with a privilege split: one kernel image, one privilege crossing, and no
  separately-loaded user binary; `esp32` and `nrf51` have no unprivileged mode, so their builds
  are flat. The
  region boards are PROTECTED in NuttX's own sense, MPU plus a trap; the translating boards keep the
  same build mode while drawing the boundary in page tables, which is not NuttX's `KERNEL` mode
  because there is still no dynamic loader); the `make export`
  dependency-inversion packaging;
  the toolchain-libc lesson (below).
- **Argon** -- dual C/C++ API; static object allocation; the critical-section split
  (v7-m BASEPRI + `ldrex/strex`, v6-m PRIMASK).
- **RIOT** -- "preemptive, tickless, priorities, optional RR within priority" (our exact model);
  the `native` host port (`ucontext` + signals) as the sim reference; `thread_flags`.
- **ChibiOS** -- tickless `TIMEDELTA` timer; HAL/driver model; ChibiOS/SB MPU sandboxes.
- **microC/OS-III** -- RR per-task quantum + yield-quantum; task-local signaling; built-in
  introspection; ISR deferred-post; application hooks.
- **RTEMS** -- pluggable scheduler-policy interface (FIFO/RR built; no EDF or rate-monotonic
  policy exists); SMP-aware runqueues; newlib.
- **ThreadX** -- Modules, as the model for MPU-isolated user code. Its preemption-threshold and
  its loadable modules are not built: KickOS has no dynamic loader.
- **RT-Thread** -- scalable/config-gated footprint. No POSIX or CMSIS-RTOS2 compatibility layer
  is built.

### Toolchain-libc lesson from NuttX (and the cross-libc C++/sim pain it documents)

NuttX ships its **own** libc, whose headers are not newlib-compatible. A toolchain C++ runtime is
built against the *toolchain's* libc, so hosting it over a different libc invites a stream of
**header/type/namespace ABI mismatches**. A secondary tax is the runtime porting layer
libsupc++/libgcc assume (`_impure_ptr`, unwinder locks).

**KickOS sidesteps the mismatch class by never putting toolchain C++ on our own libc.** The libc
strategy is layered: an app links `libstdc++`/`libsupc++` over the **libc they were built against**. The
fleet is on **the KickOS toolchain** (`tools/kickos-toolchain.sh`), which builds binutils, GCC,
newlib and libstdc++ together for each family -- `arm-none-eabi`, `aarch64-none-elf`,
`riscv64-none-elf`, `x86_64-elf`, `rx-elf` and `xtensa-esp32-elf` -- so an app links
libstdc++/libsupc++ over their
native **newlib** on every arch, no per-toolchain libc special-casing; our `newlib_stubs.cc`
fits directly. **Design rule: keep KickOS's own libc newlib-*family*-compatible** so
freestanding/newlib interop stays clean. What remains on target
is only the well-trodden **syscall-stub** porting layer -- uniformly the newlib bottom edge
(`_sbrk`, `_write/_read/_close/_fstat/_isatty/_exit/_fcntl`, `_impure_ptr`/reent, newlib's
retargetable locks, C++ guard/lock hooks) routed to KickOS syscalls. (Honest caveat: that stub tax is real
-- we sidestep the header/ABI class, not the bottom-edge class.)

---

## Repo layout

```
KickOS/
  CMakeLists.txt
  CMakePresets.json + cmake/presets/*.json   # per-arch/board presets (arm, arm64, host, riscv,
                                    #   rx, x86, xtensa)
  Kconfig                          # top-level symbol tree: capability facts (HAS_MPU, ...),
                                    #   sourced boards/Kconfig + arch/Kconfig
  tools/kconfig/genconfig.py       # resolves a board's defconfig into <build>/generated/:
                                    #   .config, include/kickos/board_config.h, kickos_config.cmake
  platform/<chip>/                 # chip.yaml (protection unit, devices, apertures, owners) and
                                    #   <board>.yaml (console UART, diagnostic LED, ...): read at
                                    #   configure into the generated chip tables
  tools/compose/                   # the composer: checks a composition and emits its table, and
                                    #   turns the platform files into the chip tables
  cmake/
    toolchain-{arm-none-eabi,aarch64-none-elf,riscv-none-elf,rx-elf,xtensa-esp32-elf,x86_64-uefi,host,package-board}.cmake
    toolchain-common.cmake          # what every cross toolchain file spells the same way:
                                    #   descriptor chain, CPU baseline, program search, link rules
    cross_newlib.cmake              # checks the KickOS toolchain's newlib for the
                                    #   board's reentrancy ABI and newlib profile
    kickos.cmake                    # board -> arch/chip resolution + image (.bin/.hex) helpers
    cap_geometry.cmake              # the table's structural constants, emitted to C
    boot_arena.cmake                # the boot-arena footprint model
    build_stamp.cmake               # the build identity stamped into the image
    kickos_version.cmake            # the version: KICKOS_VERSION where set, else the git tag
  arch/
    Kconfig                        # arch/chip capability declarations: pure `select`, no knobs,
                                    #   no chip CONSTANT (those live in chip_limits.h)
    include/kickos/arch/arch.h      # THE porting interface (extern "C" seam)
    sim/                            # host x86-64 backend
    arm/
      common/                       # shared Cortex-M glue (arch_arm_common.cc), PMSA + the
                                    #   fixed-region seam (kickos_arm_mpu_fixed)
      armv6m/                       # M0+: PRIMASK crit, ctx-switch asm
      armv7m/                       # M3/M4/M4F/M7/M33: BASEPRI crit, CLZ, ctx-switch asm, cache
      chip/{mps2,an505,nrf51,mk64f,rp2040,rp2350,imxrt1062,stm32f411,sam3x8e,xmc4800}/
      chip/rp2xxx/                  # chip-FAMILY unit shared by rp2040 + rp2350, compiled into
                                    #   each of their archives (chip file `family`); chip/mps2/
                                    #   is an505's family the same way
    arm64/
      common/                       # shared A53 glue: the GICv2 and GICv3 backends, the
                                    #   architected-timer + semihosting seams (arch_arm64_a53.cc),
                                    #   and the VMSA constants both startup.S files preprocess
      armv8a/                       # AArch64 EL0/EL1: VMSAv8 page tables, ctx-switch asm,
                                    #   cross-core lock + doorbell
      chip/{virt_arm64,imx8mp}/     # QEMU virt (PL011, GICv2 or GICv3, EL1 handover) and the
                                    #   i.MX 8M Plus EVK (imx UART, GIC-500, EL3 handover)
    rx/    rxv3/  chip/rx72m/        # Renesas RXv3 (SWINT switch, INT syscall)
    xtensa/ lx6/  chip/esp32/        # Xtensa LX6 (windowed ABI, no privilege split)
    riscv/ rv32imac/ chip/{virt_rv32,esp32c6}/  # RV32IMAC (machine mode, mtvec demux,
                                    #   CLINT/PLIC, PMP)
           rv64imac/ chip/virt_rv64/ # RV64IMAC (supervisor mode, stvec, Sv39/Sv48 page tables)
    x86/   x86_64/ chip/q35/         # x86_64 UEFI application (PE32+): the syscall entry is
                                    #   SYSCALL/SYSRET, arch_init ADOPTS the translation regime
                                    #   firmware already has live, pe_image.ld places no memory
                                    #   map (its own section list: .text, .data, .bss, the
                                    #   embedded images, .rdata holding the image tables and the
                                    #   constructor range, .reloc last; debug info, .eh_frame
                                    #   and .fini_array discarded), and program.ld links a
                                    #   program at the fixed user base
  kernel/
    include/kickos/                 # kernel headers (the syscall numbers are user/include/kickos/sys/abi.h's)
    sched/  thread/  task/  sync/  time/  irq/  syscall/  init/  ktrace/  domain/  grant/
    amp/  klib/  mem/  notify/
  lib/
    libc/                           # freestanding: mem/str (string.cc) + a small vsnprintf (fmt.cc)
                                    #   the kickos_string object carries string.cc, and on
                                    #   Arm M also arch/arm/common/aeabi_div0.cc, linked ahead
                                    #   of the libc's and libgcc's archives. On rv64
                                    #   kickos_string_user carries it, for the programs
    include/kickos/                 # libc/{fmt,string}.h, console_tx.h, rtt.h
    rtt.cc                          # SEGGER RTT backend (console ch0 + telemetry ch1)
  system/                           # kickos_system: fleet-wide system layer
    include/kickos/sys/             # errno.h (KOS_E* taxonomy), cap_index.h (the well-known cap
                                    #   indices; renumberable downward only), init.h (the init
                                    #   seam)
    init/compose/                   # the composed init, which walks the composition's table and
                                    #   lowers root's priority (root keeps its full authority)
    service/                        # stock programs: amprelay, uart (the UART driver), spi and
                                    #   i2c (the bus services), usbcon (the USB console)
    cxx/                            # verbose-terminate handler
    driver/<chip>/                  # per chip, its UART and SPI engines and its USB controller's; shared
                                    #   by several chips, the engines espuart/, ns16550/, pl011uart/ and
                                    #   pl022spi/, the PL022 of mps2, rp2040 and rp2350,
                                    #   dw_ssi/ the DW_apb_ssi of cv1800b,
                                    #   dw_i2c/ the DW_apb_i2c engine behind cv1800b/i2c,
                                    #   dw_otg/ the Synopsys USB core's behind cv1800b's usbcon.
                                    #   Unprivileged, linked by an app.
  user/
    include/                        # userspace API (kos.h, sys.h, app.h) + driver/ client headers
    src/                            # syscall stubs + newlib stubs
    apps/common/                    # fleet-wide apps; a sample, not the list: hello, selftest
                                    #   (TAP gate), stress, mpu_fault, fault,
                                    #   fp_switch, mutexbench, userbench, cxxtest, tele_*
    apps/<board>/                   # that board's own demos (pvprobe, k64drv, rxdrv, c6blink, ...)
  boards/
    Kconfig                        # one stanza per board: the board choice + `select` of its chip
    <board>/                       # board.cmake (arch/chip, + a CPU flag only where the board
                                    #   differs from its chip) + configs/<variant>/defconfig
                                    #   (Kconfig-resolved into the generated board_config.h)
                                    #   + optional <chip>.ld override / board-local Kconfig
  docs/                             # README.md (map); book/ (how & why); reference/ (code-synced)
  README.md  roadmap.md  TODO.md  STATE.md
```

---

## The porting layer -- `arch/include/kickos/arch/arch.h`

Small `extern "C"` interface every target implements (authoritative source:
`arch/include/kickos/arch/arch.h` -- this is a summary). `struct arch_context` is opaque, sized
per-arch in `arch/<arch>/include/kickos/arch/context.h`.

- `arch_context_init(ctx, entry, arg, stack_base, stack_size, privileged)` -- build an initial
  frame so the first switch-in "returns" into `entry(arg)`. ARM: fabricated register frame on
  the task PSP, `CONTROL.nPRIV=1` for unprivileged threads. Sim: a `ucontext_t` via
  `makecontext`. When `entry` returns, a privileged thread routes into `kickos_thread_return()`
  and an unprivileged one into its image's `kickos_image_thread_return`, which exits through the
  exit syscall.
- `arch_switch(from, to)` -- switch the running context. **May be deferred**: ARM pends PendSV
  and the register swap happens on exception return; sim swaps now, or at signal-exit when
  called from ISR context. Callers must not assume the switch completed on return.
- `arch_start(boot, first)` -- enter the first thread from the boot context.
- `arch_irq_save()/restore()` + `arch_in_isr()` -- critical section (RAII `IrqLock`). **v7-m:
  BASEPRI**; **v6-m: PRIMASK**. Sim: `sigprocmask`. An arch whose half is a couple of
  instructions defines it inline in its own `kickos/arch/irq_inline.h` instead, so `IrqLock`
  carries no call for it.
- `arch_timer_arm(deadline)` / `arch_timer_disarm()` + `arch_clock_now()` -- monotonic clock +
  one-shot next-event timer. ARM: free-running TIM/DWT + compare (or SysTick). Sim:
  `clock_gettime(MONOTONIC)` + `timer_create`/`SIGALRM`.
- `arch_mpu_encode(regions, n, out)` encodes a set when it changes, and
  `arch_mpu_apply(regions, n, image)` **stashes** the incoming set and its encoded image on
  switch-in; `kickos_arch_mpu_commit()` **programs the hardware** from the switch epilogue, per
  **chip/arch**: K64F **SYSMPU**, ARM **PMSA** (v6-M/v7-M/v8-M), RISC-V **PMP**, RX **MPU**.
  `arch_mpu_apply_now` programs a set at once, for a self-grant that must be live before its
  syscall returns. Sim: `arch_mpu_apply` records the set and opens the arena to the kernel, and
  the incoming thread's own regions are applied on its own stack as it returns to user mode.
  No-MPU builds take `arch/common/arch_mpu_none.cc`, whose bodies do nothing.
- `arch_syscall(nr, a0..a4)` -- the user->kernel trap; runs `syscall_dispatch()` in privileged
  **thread** context so a blocking syscall is an ordinary synchronous switch (see the contract
  in `arch.h`). 64-bit args are split into `uintptr_t` halves (`sys/abi.h`), and
  `arch_syscall64` is the same trap reading the whole 64-bit result. ARM: SVC. Sim: a
  trampoline that opens the user arena to the kernel for the call.
- `arch_irq_inject(irq)` -- raise a line as its device would (sim: signal; ARM: pend NVIC);
  false where the controller cannot raise it from software, or holds it banked per core.
- `arch_console_write_sync`, `arch_idle_wait`, `arch_init`, `arch_shutdown` -- the console's
  polled writer (`console.md`), idle (WFI / `sigsuspend`), bring-up, halt. The console's TX edge,
  `arch_console_tx_backend`, is declared in `lib/include/kickos/console_tx.h`.
- `kickos_panic_stack_enter(msg, file, line, top)` -- mask, move the stack pointer to `top` and
  branch into `kickos_panic_report`, so the panic reporter's console descent lands on an array
  of its own and no trap red zone reserves for it. Everything travels in registers because the
  array is per core. Assembly on every backend but the sim, and mandatory: there is no fallback
  body.
- Kernel-provided callbacks the arch invokes: `kickos_isr_timer()`, `kickos_isr_irq(irq)`,
  `kickos_isr_fault(addr, is_write)`, `kickos_thread_return()`, `syscall_dispatch(...)`.

**ISA-neutral by design.** The interface names *concepts* (switch, syscall-trap, crit-section,
timer, mpu), never *mechanisms* -- PendSV/SVC/BASEPRI live inside `arch/arm`, not in `arch.h`.
Litmus test: a non-ARM port (Renesas RX72M -- software-interrupt context switch, `INT` syscall,
RX MPU) must fit the same seam with no signature changes.

---

## Scheduler (the core constraint)

**TCB:** saved SP/context ptr, `state` (INACTIVE/READY/RUNNING/BLOCKED/EXITED, plus HANDED above one core, where BLOCKED covers a wait queue, the timer delta list and a queue-less park alike -- `wait_kind` is what says which), `prio`
(+ `base_prio`, the assignment anchor PI raises `prio` above), `policy` (FIFO|RR), `quantum_ns` +
`slice_left_ns` (what a preempted thread's slice has left, see `invariants.md`
`rr-quantum-is-run-time`; the end of the RUNNING slice is one absolute deadline per core), intrusive
links (ready/wait/timer lists), stack bounds, **MPU region descriptors**, privilege flag.

**Ready queue:** one structure per kernel core, each an array of per-priority FIFO lists + a
priority bitmap, and a thread on exactly one, named by `Thread::queue_core`; a core picks only from
its own. Highest = find-first-set, written **once and arch-neutrally** as `31 - __builtin_clz(bm)`
in `top_prio()` (`kernel/sched/policy_fifo_rr.cc`). There is no per-arch variant: on ARMv7-M the
builtin is a `CLZ` instruction, and on ARMv6-M, which has none, the compiler lowers it to a
libgcc helper. A thread is linked behind its equals, except one whose priority falls, by a call or by
the end of a loan: it goes ahead of them, so a loan costs it no turn. An RR thread does so only inside
a slice it began at its own priority. Above one core, a READY thread never
waits behind equal or higher priority while a started core in its mask runs strictly below it (a
same-core handoff is had by pinning): the pass that declines it moves it there, and a core whose
level falls asks the holder to push it
(*Placement above one core*, below). No core writes a peer's structure: a thread bound for a
peer is HANDED onto the ring from this core to that one, published where this core's lock span
ends, and linked by the peer's own dispatch (*Scheduler internals*, below).

**Exclusion:** `IrqLock` masks the local core and, above one kernel core,
holds one BKL across shared-kernel transactions. Per-core ready queues
restrict who edits a list; they do not let two cores edit shared capability,
IPC or timer state concurrently. An entry that requires the exclusion takes a
`Held` (`kickos/held.h`), which only an `IrqLock`, or the IPC fastpath and the switch landing,
entered under the trap's own mask, can make, so a call with no lock in hand
does not compile. The token is copyable and storable: it shows the caller was
handed a lock, not that the lock is held now. Why there is one BKL and
not several: *Why one kernel lock*, below.

**Policy interface (RTEMS-style).** The core owns *mechanism* (run state, context switch); the
*policy* (which thread runs next, and the ready structure) sits behind a small set of functions
declared in `kernel/include/kickos/sched.h`: `policy_pick_next()`, `policy_on_ready(t)`,
`policy_on_remove(t)`, `policy_on_yield(t)`, plus the **tickless timed-event seam** of a thread
`policy_sliced(t)` names: `policy_on_switch_in(t, now)` starts or resumes its slice,
`policy_on_switch_out(t)` keeps the rest, `policy_on_slice_expire(t, now)` ends it, and
`policy_next_timed_event()` reports the core's earliest policy deadline (`UINT64_MAX` = none), so
the core owns the clock and the policy owns the deadline. The set also holds, above one core, `policy_place`, `policy_push_candidate`, `policy_declined` and
`policy_on_start`; another policy supplies all of them. **FIFO + RR ship first**
(`kernel/sched/policy_fifo_rr.cc`: priority bitmap + per-priority FIFO, optional per-thread
quantum); **EDF / rate-monotonic** would supply the same functions without touching
`reschedule()`, IPC, or the arch layer.

**Changing a thread's scheduling.** Any thread of a task may set the priority, the policy and the
quantum of any thread of the task, itself (`kos_thread_self()`) or a sibling:

| POSIX | KickOS | what it does |
| --- | --- | --- |
| `pthread_setschedprio` | `kos_thread_set_priority(thread, priority)` | sets the base priority, up to the task's ceiling |
| `pthread_setschedparam`, the policy | `kos_thread_set_policy(thread, policy, quantum)` | FIFO, or RR with the thread's own quantum |

`EINVAL` is a value out of range and `EPERM` a priority above the ceiling, as in POSIX; another
task's thread is `EPERM` and a stale handle `EBADF`, as for every other call on a thread. A
`std::thread`'s `native_handle()` is the handle both take. As with `pthread_setschedprio`, a lowered
thread goes ahead of its new equals, a raised one behind them, and one set to the priority it has keeps
its place. The rule is the same for the caller and for a sibling, so a caller that lowers itself keeps
the core from its new equals. The one lowered thread that goes behind them is an RR thread with a
quantum that is not inside a slice it began at its own priority (`policy_on_ready`). A new priority
goes through the paths a lent one uses: `pi_settle` recomputes the
target and what it lends on, along the whole chain, and `sched::set_prio` re-seats each thread where
it stands, a peer core being asked through its ring. A new policy ends the slice in progress
(`sched::set_policy`): the core that runs the thread, asked the same way when it is another one,
starts a whole new slice or none.

**Cancelling.** `kos_thread_cancel(thread)` is `pthread_cancel` with the deferred
type, the thread's next system call being its cancellation point. The caller may name itself, as
`pthread_cancel(pthread_self())` does. `kos_thread_kill` forces the end, has no POSIX form, and is refused
`-KOS_EINVAL` for the caller, which ends itself at once with `kos_thread_exit`.

**`pick_and_seat()`** is the scheduling pass: ask the policy for `policy_pick_next()`;
if != current, call `arch_switch(from, to)` (which may defer). `sched::reschedule(woken)` and
`sched::resched_after_wake(woken)` both enter it with the thread just made ready, so above one
core a pass that does not take that thread places it. `resched_after_wake` takes no pass from a
current thread that has parked, so that thread's own reschedule is its one switch away. A span that
can move a loan and ready nobody ends with `sched::resched_after_lend`: a capability's close or narrow,
a console hand-over undone, a watch armed on an ended task, the end of a watched one. Any thread along
the chain may be the current one, or a ready one that now runs first. The
IPC fastpath and wild-stack containment book their switch outside it (guiding invariant 2). No caller is
privileged over another -- **the tick is not special.**

**Triggers (all equal):**

1. `thread_yield()` -- voluntary.
2. Block on a contended `word_wait`/`mutex_lock`, an endpoint recv, or a send or call waiting
   for its receiver -> wait queue -> reschedule.
3. Wake from **thread** ctx: `word_wake` readies a waiter; if higher prio, reschedule now.
4. Wake from **IRQ** ctx: an ISR raises a notification -> mark reschedule-needed -> PendSV
   switches on IRQ exit.
   **The headline "not the tick" path -- a device interrupt drives scheduling directly.**
5. Timer expiry: a sleeping/timed-wait thread's deadline passes -> readied -> reschedule.
6. RR slice expiry (RR only) -> reschedule among equal priority; each RR task has its own
   configurable **time quantum** + a yield-remaining-quantum call.

**Task-switch hook.** The single switch-in path loads the MPU regions of the thread's task and stack and updates
introspection counters in one place, so MPU + stats can't drift from the actual switch. ISR
posts may run direct (scheduler-locked) or, later, deferred to a handler task.

**Tickless.** Monotonic clock from a free-running counter; a **delta list** of absolute
deadlines (ChibiOS `TIMEDELTA` model). Arm the one-shot timer for
`min(nearest deadline, running-RR slice expiry)` with a **minimum-delta guard** (never program a
compare that may already be in the past). Pure-FIFO with nothing time-pending => timer disarmed,
zero timer interrupts. `CONFIG_KICKOS_SCHED_PERIODIC_TICK` (opt-in) forces a classic periodic tick.
Idle thread at lowest prio: ARM `WFI`; sim `sigsuspend`.

**A round-robin quantum has no kernel floor.** The slice is stamped after the switch seats the
incoming thread, but the comparator write, the switch and the exception return are charged to it,
and on a deferred-switch arch the lock release, the PendSV entry, the context restore and the MPU
commit too. A quantum shorter than that path starves the thread that carries it. The quantum is
the caller's own, per thread, so the cost stays with that thread: a same-priority peer with a
longer quantum still gets its whole slice, higher priorities and interrupts are untouched, and
lower priorities starve as they do under any CPU-bound thread at that priority.
No progress guarantee is given for a very small slice either (maintainer, 2026-11-05: "really
small slice is not a thing in real life"): a progress token per thread over a growing window was
rejected. One limit stays: a slice close to the cost of the switch and the timer handler makes slow
progress, and a preemption that leaves less of it than the timer's minimum delta ends the turn. A
slice, fresh or kept, never expires against a thread that has not run, since it starts and is armed
where its switch lands.

**Thread lifecycle past the exit: cancel, join, wait-until-last.** Two calls end a
thread. `KOS_SYS_THREAD_CANCEL` is COOPERATIVE: it marks the target and wakes it out of WHATEVER park it is in; the abort is
TOTAL over `WaitKind` (`kernel/thread/park.cc`, `thread_abort_park`) and reports `-KOS_ECANCELED`
where the primitive has a channel to report one; the target then runs its own `sched::exit_current`.
`KOS_SYS_THREAD_KILL` also claims the target's next resume, so it runs no further instruction of its
own. Neither takes a time argument: each answers once the end is raised and never waits, so
0 does not confirm the death. `KOS_SYS_THREAD_JOIN` OBSERVES the death, bounded by a deadline
(`KOS_NEVER` = none, `KOS_POLL` = answer at once, `-KOS_EBUSY` while the target runs). The joiner parks **queue-less** tagged `WAIT_JOIN` with `wait_obj`
naming the target TCB, and `sched::exit_current` sweeps the thread pool for that tag at every
thread exit -- a scan at an exit and on no other path, which is what buys join **zero per-TCB
state and no waiter list**, a byte budget the 16 KiB boards care about. The sweep hands each joiner
the thread's exit status, worded as `kos_task_state` words a task's, in the joiner's own TCB, since
the slot may be another thread's by the time the joiner runs. The status comes back beside the
answer and never as it, any int being a legal exit code. The gate of both is the task: they
admit the threads of the target's own task alone, whichever of them made it, and refuse any other
`-KOS_EPERM`, the task's owner included. The join asks it after the exit too, so an exit code
reaches only them. Another task ends the target with its whole task (`KOS_SYS_TASK_KILL`), and learns
how a TASK ended, by a `KOS_WATCH_TASK` watch and `kos_task_state`. Cancel and join decide ONE state
oppositely, and that difference is the point -- see `invariants.md` `join-accepts-the-unreclaimed-exit`.

**Group death is the TASK layer's, not the thread's.** `KOS_SYS_TASK_CREATE` starts a declared
instance of a program with its entry thread, the one member a non-member seats; every thread a
member creates joins the creator's own task. `KOS_SYS_TASK_KILL` ends the whole group from a
supervisor. From inside, the group ends when its entry thread ends by any cause (a cancelled
entry leaves the status `KOS_EXIT_CANCELLED`), when a `KOS_THREAD_ESSENTIAL` thread ends (status
`KOS_EXIT_FAULT`), when any member faults, or when a member exits with `KOS_EXIT_TASK`: the task
reads ENDED and takes no new member. Either way the group ends as a process does: every
other member is killed at once, a thread that never re-enters the kernel included: a member
that is not running runs no further instruction of its own, and one running on another core
runs until that core's next scheduling pass takes it off. No member gets a cleanup window, so a device is left as its
driver last touched it, and the next start of that driver programs it again.
The gate there is OWNERSHIP rather than possession, and the address space stays on `Domain`.
0 from a cancel, a thread kill or `KOS_SYS_TASK_KILL` means the stop is COMMITTED and never that the group
is gone; none takes a time argument. Waiting for the end is a join of a member, or the task's
`KOS_TASK_ENDED` and `KOS_TASK_DEAD` events (`kos_watch`, `KOS_WATCH_TASK`). The end of another AMP
node's kernel is the `KOS_NODE_STOPPED` event of a `KOS_WATCH_NODE` watch (`ipc-call-reply.md`, *Watching a
node*).

**A task ends with the task that owns it.** A create gives the new task its owner (`Task::owner`): the task
of the thread that makes the call. Any thread of the owner may read the task, watch it, ask its cores and end it; a thread of
another task is refused `-KOS_EPERM`. The end of the thread that created it ends nothing. When the owner
ends, by any cause, its last thread ends every task it still owns, as `kos_task_kill` does, on every board
(`leavings_step`). That thread ends them one at a time with interrupts open between two, so the masked time
is that of one kill, O(the task pool and the members of one task), however many tasks it owns. The kill of
the console's task also refuses every thread parked in a print, at most the thread pool. A task it owns
may own others: those end in the exit of its own last thread, so a deep chain of owners adds passes. The one that
grows with the chain is the last report (step 6 below), by a small fixed amount for each owner.

**`KOS_TASK_DEAD` means that the task is gone.** Nothing of it is in the way of the next one, and only its
record stays, with its exit status, until its owner lets go of it. Between ENDED and DEAD a create of the same
instance answers `-KOS_EAGAIN`. The exit gives everything back in this order:

1. Each thread, in its own exit, gives back its stack, its mutexes and its callers.
2. The last thread closes the windows, then frees the memory domain and, on an MMU board, the address space
   (`task_release`). A block lent to a task it owns stays until that task is gone.
3. It ends the tasks the dead one owns (`leavings_step`), then closes the capabilities, the interrupt lines
   first (`cap_teardown`).
4. Above one core it waits until no other core is in a handler of those lines (`irq_task_settled`), with
   interrupts let in between two looks. The handler may be about to take the kernel lock or to write the device.
5. It gives the pins back, in a hold of the lock of their own (`task_pins_return`). A pin lent to a task it owns
   stays with that task, which gives it back in its own exit.
6. `task_sweep_done` reports the death. A task that owned others waits there for the last
   of them, whose last thread then reports the child, its owner, and so on up, in one hold of the kernel lock.

All of it runs in a dying thread, never in an interrupt. Whoever waits for the death lends its priority to every
thread that must still end for it: those of the task, and those of each ended task below it, down to the last
(`task_lend`).

On an MMU board a create maps a large block or window in several passes, with interrupts
open between two. Its task has no thread until the last pass, and its handle names nothing until then
(`-KOS_EBADF`). When the create is refused, the calling thread takes the task back before the call returns,
in passes too, so the same create can be made again at once. When that thread is killed on the way, it takes
the task back in its own exit (`presync_unbuild_step`).
The init creates every other task, so its end, a fault included, ends them all, and the system then ends
with the init's own status.

**A divide by zero is a fault where the core or its run-time ABI traps it.** Where faults are
isolated it kills the dividing thread, and so ends its task as any member's fault does; where they
are not, it ends the system. On the other arches the division returns a value and nothing faults.
[porting.md](porting.md) lists each arch's outcome.

**Root's thread slot.** A core's `idle` is the only TCB the thread pool does not seat, and it
issues no syscall, so every thread that can reach `syscall_dispatch` occupies a `ThreadPool` slot. `kmain`
claims root's slot through `ThreadPool::claim_boot` before any spawn can run, so root is slot 0 at
generation 1, and `KOS_THREAD_NONE`, the word 0, names no thread. Two mechanisms rest on that and neither has a fallback: a reply address names
its caller by pool slot (`Thread::call_id`), and
`ThreadPool::is_root` is the slot comparison `KOS_SYS_EXIT` reads to send root's exit to
`kickos_terminate`. Root may die by another route (a fault, a cancel by another thread of the init,
which ends the init and so the system), so what
keeps its authority out of a stranger's hands is that `ThreadPool::alloc` never reclaims
`ROOT_INDEX`: the slot is retired for the life of the system and its generation never moves
after boot. Every `idle` stays outside by construction:
`idle_build` creates it with no capability run, so every `cap_lookup` from it fails `-KOS_EBADF`.

### Why one kernel lock

The BKL is a CLH queue on x86_64 and a ticket lock elsewhere. On twelve pinned x86 cores under KVM, CLH
gave 24 percent more 8-byte IPC and 27 percent more 256-byte IPC when every pair stayed on its core, and
about 1 to 2 percent when pairs crossed cores. On the dual-core LX6 it gave 1.2 percent on a yield
workload, so the LX6 keeps the ticket. On arm64 CLH was measured under emulation only, and on rv64 not at
all: a change there waits for silicon. FIFO order bounds how many holders a core waits for, not how long
each one holds.

Three ways to take work out of the lock were refused:

- **The switch half of a scheduler pass outside the lock.** On the two-core ESP32 its measured ceiling
  was below the 5 percent the change had to earn.
- **An IPC path local to one core, beside the lock.** On twelve x86 cores it ran 2.06 times faster with one
  pair in twelve crossing cores, 1.20 times with six, and 6.35 percent slower with all twelve. It also
  needs a second exclusion protocol, for every path that edits the same state.
- **A lock per object.** One call touches a capability table, an endpoint queue, two threads, a deadline and
  the scheduler. IPC, close, teardown, timeout and cancel would all need a new lock order, new object
  lifetimes and a new hand-off of the saved frame. This was read from the source, not measured.

A new proposal needs a workload measured on this kernel and one complete exclusion protocol.

### Placement above one core

`kos_thread_affinity` (`user/include/kickos/sys.h`) states the call. What it rests on:

- A thread has one core mask, a subset of its task's cores and never empty. One bit is a pin, several are
  a choice, and no flag says which.
- `KICKOS_ISOLATED_CORES` is taken out of the default mask and of nothing else. Nothing arrives on an
  isolated core by default, and a mask that names it reaches it. There is no load balancer, so to name a
  core is to be placed on it, unlike Linux's `isolcpus`. Core 0 cannot be isolated, so the default mask is
  never empty.
- A runnable thread may wait while a core outside its mask is idle. That is what a pin is for.
- A thread running on a core its new mask excludes leaves at that core's next scheduling pass. So
  placement works only where every kernel core arms its own timer and takes its own passes.
- `-KOS_EPERM` means the task's cores are too narrow for the request, `-KOS_EINVAL` that no task could
  have it.

### Scheduler internals

Kernel-internal rules of the scheduler. The first three hold on every build; the rest hold above
one kernel core, where each core keeps its own ready structure, and cover those structures, the
ordered-pair rings and placement. `invariants.md` states what they guarantee
(`ready-member-is-placeable`, `sched-ring-cannot-fill`,
`ready-never-waits-while-a-core-below-idles`).

- An entry that requires the exclusion (local interrupts masked and, in a shared kernel above
  one core, the one BKL held) takes a `Held`. Only an `IrqLock` and the IPC fastpath, entered
  under its trap's own mask, can make one; no kernel C code calls the fastpath.
- The priority ready bitmap bit p must be set iff ready[p] is non-empty: every push sets the
  bit, every remove that empties the list clears it. top_prio() trusts the bitmap (31-clz) to
  pick the run list, and priority indexes both the ready[] array and a 1u<<prio shift, so a
  stale bit or an out-of-range prio is an OOB read/UB.
- A thread that has parked takes no scheduling pass from a wake it issues before its own
  reschedule. `sched::resched_after_wake` declines the pass while `kernel().current` is BLOCKED,
  and every park site ends its lock span with its own `sched::reschedule` (or `wq_block`), never
  with a wake whose pass would be its switch: the call's reply park wakes the server through
  `wake_no_resched` and hands it to its own reschedule. Between the park and that reschedule the
  parker's span is atomic with respect to switches on every backend, the ones whose
  `arch_switch` is immediate included.
- Once a core has started, no other core removes a thread from its ready structure, links one
  into it or re-seats one there (before it starts, the boot core links its idle, `sched::add_idle`): a thread its holder, waker or creator sends to a peer is HANDED and staged on the
  ordered-pair ring toward that peer, which alone links it, and a change to a thread linked on
  or headed to a peer reaches that peer as a RESEAT.
- A RESEAT says only "re-read": the requested priority, mask and claim are written into the TCB
  under the kernel lock, so any drain order converges on the last write. At most one per pool
  slot is in flight: the requester stages one only after reading `reseat_owed` as 0 and setting
  it, the applier retires the entry before it clears the byte, and the byte belongs to the slot,
  kept across the zeroing for its next occupant. The applier re-seats a thread linked on it,
  READY or RUNNING with `queue_core` its own. One linked on another core since the request is
  forwarded there with the byte still set, because the byte kept every later request out of the
  rings and the entry is the only one left to carry it. Any other it retires: a HANDED thread is
  re-read by the link ahead of it, and a parked or dead one by whatever next readies it.
- A ready list is keyed on `Thread::rq_prio`, the priority the core the thread is linked on
  seated, and only that core writes it; `prio` may run ahead of it while a RESEAT is in flight,
  and a placer reads `prio` for a thread on its way.
- A HANDED thread is on no ready structure and is named by exactly one entry machine-wide, on
  the ring toward its `queue_core`: a wake refuses anything but BLOCKED and a push takes only a
  thread linked on the pusher's own structure, so no path hands a HANDED thread. The target
  retires the entry before it writes the thread, and a target its mask no longer names hands it
  on unlinked. Idle is outside the pool and never enters a ring.
- `RING_DEPTH` is the least power of two holding two entries per pool slot, which bounds what
  one ring can hold outstanding, staged entries included, so a producer never reads the
  consumer's tail to publish and a wake is never refused on a full ring. A `KICKOS_DEBUG` build
  asserts the bound at every stage.
- An entry is staged under the kernel lock and published only by `sched_flush`, which then asks
  every target that gained one: at the release that ends the producer's lock span, or, when that
  span booked a switch, in `kickos_switch_unlock` once the outgoing frame is parked. A target
  drains only in the dispatch that enters its scheduler, at most `SCHED_DRAIN_BUDGET` entries
  owing itself the next dispatch for the rest, and at its start, never in an ordinary pass and
  never in the doorbell service body. A placer reads a peer's level as its bitmap raised by the
  priority of every thread already on its way there.
- `SchedOut::level` is its core's level plus one, written by that core alone at its first seat
  and at every bitmap edit that moves the bitmap's top, zero meaning not started, so a placer
  reads a level no span with no pass has left stale. A placer reads a peer only through that
  cell, the rings and the TCBs they name (`sched_effective_level`), never the peer's ready
  structure, running thread or seated record; a drop ask is a sequence per ordered pair with one
  writer each, answered by the holder's dispatch, which the ask's raise always reaches.
- Kernel::seated_prio[c] is the priority c's last pass seated, written by c alone: raised when c
  re-seats a raise of its running thread, locally or by applying a RESEAT, and never lowered
  there, so the pass after a lowering sees the fall.
- `Kernel::counted_prio[c]` is the highest level a placer may have declined c at since c last
  asked its peers for a waiting thread. A thread on its way to c, or raised on c by a peer, counts
  before c seats it, and it can be lowered, parked or masked off first; a thread ready on c can
  also leave c's top between two passes, raised and lowered by c itself. c's next pass then asks,
  as after any other fall. Every core raises it, under the kernel lock, and c alone lowers it.

---

## User/kernel separation

- On Arm-M, user threads run unprivileged (`CONTROL.nPRIV=1`) on their **PSP**; **MSP** carries
  boot and the exception handlers. On ARMv7-M and v8-M Mainline every exception below the
  faults' priority starts with `dsb`, so a thread's imprecise store fault lands at that entry at
  the latest and kills the thread, deferred to the switch out, rather than the system
  (`porting.md`, fault-isolation contract). A syscall runs privileged in thread mode on the caller's own
  per-thread kernel stack (`KICKOS_KERNEL_STACKS`), except on armv7m's `sam3x8e`, whose MPU no
  build drives, where it runs on the caller's PSP.
- **Syscalls via `SVC`**: the number in r0 and the five arguments in r1-r3, r12 and r4; the
  handler dispatches through an arch-independent **syscall table** and returns 64 bits in r0:r1.
  Sim: a trampoline opens the whole user arena to kernel code for the call, counted per context,
  and calls `syscall_dispatch()`; kernel memory is never `mprotect`ed.
- **Syscall return ABI (`system/include/kickos/sys/errno.h`).** A syscall that can fail returns its
  error as the **negated** code `-KOS_E*`; a success -- a count, a byte-count -- is
  **non-negative**, so `rc < 0` is unambiguously an error and never aliases a valid count (counts
  and byte-counts stay small). **A handle never shares a word with a status**, and that is what
  buys the handle word its full width. A call that mints one capability (`KOS_SYS_NOTIFY_CREATE`,
  `KOS_SYS_ENDPOINT_CREATE`, `KOS_SYS_IRQ_CLAIM`, a VALUE in `user/include/kickos/sys/abi.h`)
  answers its status in the low half of the 64-bit result and the handle in the high half, and the
  library writes the handle to the caller's out-parameter; `KOS_SYS_THREAD_CREATE` and
  `KOS_SYS_TASK_CREATE` write it there from the kernel, before the new thread can run. So every handle class spends all 32 bits and a live handle may have bit 31 set:
  `cap.h`'s `KCAP_INDEX_BITS` / `KCAP_GEN_BITS`, the "NO SIGN TEST" note on `free()` in
  `kernel/include/kickos/slotpool.h`, and `ThreadPool::INDEX_BITS`. A code means what POSIX means by
  it, and its magnitude is the C library's errno, so `strerror(-rc)` names it. `errno.h` says what
  each one means here, and `user/include/kickos/sys.h` which ones each call answers and why. Four
  rules hold across the calls:
  - **Each exhaustion has its own code.** `ENOMEM` is a pool or memory, `EAGAIN` a budget, `EMFILE` a
    capability table, whose cure is a wider table and not more RAM, and `EOVERFLOW` a counter at its
    ceiling, refused rather than wrapped.
  - **`ENOSYS` is a call this build or this chip does not have.** The fallback answers it (e.g.
    `arch/common/arch_pinmux_set_default.cc`), so an unported call is refused and never a silent no-op.
  - **`ETIMEDOUT` says the caller got nothing. It does not say the other side did nothing.** A receive,
    a wait or a join that times out took no message and no unit, and left the joined thread running. But
    a **timed-out call may have been received**: once a server has taken the request, the timeout only
    ends the wait for the reply. The server may still act on it, and its late `kos_reply` answers `ESRCH`.
    So a client that sends the request again may have it done twice. A send to another node may have been
    received in the same way; one within a node was not.
  - **`ECANCELED` is this thread being cancelled.** The wait it was in, or was about to enter, is abandoned,
    and the thread dies at its next system call entry.

  Every time argument is a 64-bit limit: a monotonic
  deadline (`kos_monotonic_t`, `KOS_NEVER` for none, `KOS_LIMIT_NONE` at the trap), and on a
  sleep, a mutex lock and a word wait a kind beside it, realtime or (sleep only) relative
  (`kos_limit_kind`). A `KOS_POLL` wait that would block answers `EAGAIN`, or `EBUSY` for a mutex or a
  join, and a polled plain word wait `ETIMEDOUT`. A deadline and the event it races never both report:
  the one unpark funnel, `sched::wake_no_resched`, cancels the deadline. Six syscalls
  stay OUT of this scheme by return type: `ram_alloc` returns a pointer (every failure is NULL -- a
  negated errno cast to a pointer would be non-NULL); `cpu_clock_hz`/`cpu_clock_set` answer a u64
  Hz and `KOS_SYS_PERIPH_CLOCK_HZ` a u32 Hz, 0 already meaning unknown / no-silicon-clock at
  either width; `KOS_SYS_MONOTONIC_NOW` and `KOS_SYS_REALTIME_NOW` answer a u64 that cannot fail.
- **MPU per domain, first-class** (see *Memory domains* below): the running thread's domain
  region set is reloaded on every switch-in (`arch_mpu_apply` stashes it; `kickos_arch_mpu_commit`
  programs the hardware after the physical swap). A thread touching a domain
  region not granted to it faults -> kernel reports. A thread's stack lives in the arena and is the
  one region a thread does not share with its task under a region backend, so a
  sibling faults on another's stack -- a BACKEND STRENGTHENING, not the portable promise, since a
  translating backend maps a task's stacks task-wide.
- **Sim isolation**: back "physical RAM" with one `mmap` arena; at every return to user code the
  running thread's regions are `mprotect`-ed (grant its domain data region, everything else
  no-access) so
  a cross-domain pointer raises `SIGSEGV`, translated into the same fault path. Grant *geometry*
  is validated (page-aligned arena sub-range), and grant *ownership* is not taken on the
  spawner's word: it is authenticated in two halves, the arena bound and WHICH TASK inside the
  arena reserved the block (`arena-block-owner-is-the-reserving-task`), and Rule 7
  (`grant-refuses-kernel-reserved-blocks`) mechanically refuses an inadmissible region for
  **every** granter, privileged ones included. What the sim still cannot
  reproduce is the user<->kernel boundary itself -- a Linux process has no CPU privilege level --
  so a reserved arena page stands in for it, and that one boundary is hardware-only.
- **Two worlds in one process (sim)**: a program is built by the KickOS toolchain and the simulator
  by the PC's compiler, each over a C library of its own. They meet in three places.
  - *The link* (`tools/image-link.py --host`). Each image is a relocatable link of its own inputs
    and the toolchain's libraries, every symbol made local but its header and its `main`, renamed
    `<name>_main`. A name it leaves undefined fails the link, so nothing of an image binds to the
    PC's libraries. The final link, by the PC's compiler, joins the images to the kernel.
  - *The thread pointer.* x86-64 keeps it in the FS base, and both C libraries need it. A program
    runs under its thread's and the simulator under the PC's. It changes at every passage, as a
    kernel changes stacks on a trap: a call a program makes, a thread's start, and the first line
    of every signal handler (`HostSide`, `arch/sim/sim.cc`).
  - *The stack.* A program's calls and the signals that interrupt it run on its thread's kernel
    stack block, 64 KiB (`arch/sim/entry.S`), so its own stack holds what a board's would.
  A program reaches the PC through the calls of `<kickos/arch/host.h>` alone: the clock, and the
  wire of a simulated UART.

---

## Memory domains (the isolation unit)

The unit of memory isolation is a **memory domain** -- a lightweight "process" in the
memory-boundary sense only: no `fork`, no `exec` and no dynamic loader. A task runs a program: on a
region or flat board each declared task is an image of its own, placed at build time; on a
translating board a program's image backs every space that runs it. What backs the
boundary depends on the part. Where the chip carries region descriptors the domain carries a region
set and every domain lives in ONE physical address space; where the chip translates, the domain
carries a page-table root and the boundary IS a virtual address space. Ring 0 reaches a task's memory
only through the kaccess seam's kernel alias of its frames, never through the task's own addresses,
and the hardware holds it to that: PAN, or an empty TTBR0 root at EL1 on a core without PAN, on
armv8a; `sstatus.SUM` never set on rv64imac; SMEP and SMAP on x86_64, which its floor requires
(a core without both is refused at the boot handover, as is a later core whose `CR4` differs from
the boot core's), with the interrupt entry clearing the RFLAGS.AC that would lift SMAP. No code above the arch layer
names an ISA, a register or a descriptor format, and the same call sites serve both. The kernel above
the seam does know WHICH kind it runs on, deliberately: on `KICKOS_HAVE_ASPACE` the frame pool
(`FrameAllocator`), the address-space syscalls and the per-task space in the domain layer are
compiled in, and the region set's enforcing path is compiled out, there being no descriptor for it to
seat; a region build is the reverse. The frame pool is a binary buddy allocator, so taking or
freeing a run costs O(log pool) steps whatever its size, and `kos_mem_count` answers its free
frames and the frames held as translation tables (`KOS_MEM_TABLES_HELD`). A map whose size a
caller chose -- a self-grant, a frame run's map and unmap, a create's handoff and windows -- and
the frame runs, handoff and reservations of a task's teardown run in locked passes of at most
`ASPACE_MAP_PASS_PAGES` (32) pages, with interrupts open between passes, so the interrupt latency
such a call adds is one pass, not the run's size. Not covered: the teardown's last step,
`arch_aspace_destroy`, which walks what is left -- the image's mapping, the stacks and the
tables -- in one step under the lock, whose size the image and the declarations fix; and its
mirror on the create side, where `aspace_image_seed` maps the image's whole text, and its data
(`data_map`), in one step of the create's locked pass, on every create and so on every restart.
A capability table's teardown closes `KCAP_TEARDOWN_CHUNK` (4) slots per pass the same way. Not
covered: a slot whose close kills an endpoint refuses every sender parked on it within that
slot's pass, one step per sender.
Model borrowed from
**Zephyr `k_mem_domain`** / **ARINC 653** spatial partitions (temporal partitioning is *not*
implied); ThreadX Modules and ChibiOS/SB are the loadable-code cousins.

- **A domain owns a region set** -- code (RX) and data/heap (RW-NX) -- plus a **privilege
  posture**. A device window is not in it: it is the task's (below).
- **Threads belong to a TASK, which owns the domain they share and one set of everything they reach**
  (cooperative within a domain): code, static data, the shared block, device and memory windows, the
  blocks it granted itself and its DMA memory, `Task::set` on a region backend and the task's space on
  a translating one. **A thread adds one region, its stack** (`Thread::stack_slot`). So a switch to
  another task reloads the task's regions and
  every switch-in also loads the incoming thread's stack region; the MPU is therefore reprogrammed on
  **every** context switch (there is no "same-domain skip": the stack region differs per thread, and
  the privilege posture can differ moment-to-moment across the syscall boundary). **That stack
  region is what denies a sibling another's stack, and it is a region-backend strengthening rather than
  the portable contract**: a translating backend maps a task's stacks task-wide, where a sibling
  reaches them, and a stack that lies whole in a block its task reads and writes takes no region of
  its own, two overlapping regions faulting on PMSAv8. A thread's thread-local block is carved from its own stack, so it is
  private exactly as far as that stack is. A window belongs to the whole task on every backend, so
  each of its threads reaches the registers and has the authority of the
  peripheral system calls (`invariants.md`, `a-device-window-belongs-to-one-task`).
- **The kernel is a degenerate, static, privileged domain.** Its real protection is the ARM
  **background region** (`PRIVDEFENA`) / SYSMPU supervisor default, so it spends almost no
  explicit regions; MPU regions are spent describing what *unprivileged* code may reach.
- **Cross-domain sharing = a region deliberately mapped into two domains.** This is the basis for
  shared-memory IPC (roadmap). Absent an explicit shared region, domains cannot see each other.

**On a region board a task is the MPU equivalent of the MMU process** (maintainer, 2026-10-21: "I
would rather prefer the system with low RAM to hold only one task rather than lie to them about
the isolation"). Each task is an image of its own, and no consent ever shares statics between
tasks: a board too small holds one task. Two other shapes were declined:

- **A per-task copy of the statics through a base register** (maintainer, 2026-10-21). GCC offers
  it on ARM only (r9 with `-msingle-pic-base`), RX's `-mpid` covers constant data only, and rv32
  and Xtensa have nothing, so it would split the region boards by ISA.
- **One copy of libc's code shared by every image** (maintainer, 2026-11-01: "libc stays linked
  into each image"). It took a newlib patch carried across every newlib upgrade, slowed malloc,
  free and printf, put the union of every image's libc state in each task's block, and held the
  isolation of libc state by the patch's completeness instead of by separate links.

**Region-set contract (portability keystone).** `arch_mpu_apply(regions, n, image, stack)` **replaces the
whole active set** for the running thread, its task's regions and its own stack, and `arch_mpu_region.attr` is the **unprivileged**
access (supervisor access comes from the background region / SYSMPU RGD0, not from these
descriptors). Where two regions of one set overlap, the hardware splits four ways, which each
backend's `mpu_encoded.h` states as `ARCH_MPU_OVERLAP` (`arch/include/kickos/arch/mpu_overlap.h`):
**PMSAv8** faults every access to the shared bytes, a privileged one included, so the overlap
faults the thread's exception entry and the kernel's own reads of its frame; **PMSAv7** (v7-M and
v6-M) and the sim let the higher-numbered region decide; the **RISC-V PMP** the lower-numbered
one; **K64F SYSMPU** and the **RX MPU** take the union. A set is admitted only where its rule
decides every shared byte as the kernel's checks do (`mpu_overlap_expressible`,
`kernel/include/kickos/mpuset.h`): readable where either region grants read (`user_range_ok`),
writable only where both grant write (`read_only_overlaps`), each region as the encoder seated
it: a region with no descriptor decides nothing in the hardware. The kernel also requires one memory
type per shared byte on every backend, those with no memory type among them. Execute is not asked, no
kernel check reading it. `tests/unit/mpuoverlap` runs each backend's own encoder and decodes what its
hardware grants each shared byte. That is no overlap at all on
PMSAv8, equal write rights on a union MPU, and on a priority one a deciding region that grants
read wherever the other does and write only where the other does. `-KOS_EINVAL` refuses a task create
whose block and windows break it, a stack that breaks it with its task's set or that a region of the
task holds read-only, and a self-grant that would break it in the task's set or with the stack of any
of its threads; idle's or root's breaking it stops the
boot (`diag::kBootRegionsOverlap`). The stack's own slot is the one that loses against the task's
where the slot's number decides (`ARCH_MPU_STACK_SLOT`, 0 on PMSAv7 and 7 on the PMP). So one task's set holds one memory type per byte, and across holders the type rules
(`memory_type_free`) admit one type per block. The seam signature does not change (RX72M litmus
preserved).

**Region budget.** A switch loads at most `KICKOS_MPU_MAX_REGIONS` (8) descriptors on every
region board (`cmake/mpu_geometry.cmake`), the ARMv6-M and ARMv7-M units having eight: seven of the
task and the thread's stack. The kernel
needs ~0 explicit regions (background map); a task spends its code and data, which leaves five for its
shared block, its windows, the blocks it grants itself and its DMA memory, six on the PMP, whose code
window has entries of its own. All its threads share them. Data/heap placement uses linker sections so a
domain's RAM is one region: power-of-two-aligned on a pow2-mode backend, granule-aligned on a
base+limit one such as the K64F's SYSMPU (`arch_mpu_region_pow2`).

**Peripheral (MMIO) isolation is hardware-bounded.** Per-task *memory* (SRAM) isolation is
uniform across the fleet, but per-task *peripheral* isolation is only as strong as the silicon
allows, and the fleet splits on one fact: **does the chip's protection unit sit on the
CPU access path (so it sees MMIO addresses) or on a bus-slave port (so it does not)?** A CPU-side
unit (ARM PMSA, RISC-V PMP, RX MPU) checks every load/store address including the peripheral
aperture, so a granted peripheral window is a genuine per-task capability and an ungranted
peripheral access faults. A bus-slave-side unit (K64F SYSMPU) never sees the peripheral bridge, so
it cannot gate peripherals at all -- a separate, coarser authority does, and that authority is not
per-task. (Narrative + the worked K64F bring-up: `../book/peripheral-isolation-and-the-hardware-ceiling.md`.)

**A device window lies inside one of the chip's bus apertures on every enforcing backend.** On a
region chip the apertures are the chip file's `apertures:` rows, the manual's user-peripheral
spans, so no clock, reset, power, pad, flash or bus-control block lies in one; on a translating
one they are its grantable devices' own windows. No aperture holds RAM, so a task holding
`AUTH_MEMORY` can never map kernel RAM as a device window (`-KOS_EINVAL`), and a chip file without
`apertures:` is refused. A window over a device the chip file marks
`bus_master` also needs `AUTH_BUS_MASTER` (`-KOS_EPERM`): every DMA engine and every other block
that writes memory by physical address is listed and marked. A device window is also never the
buffer of a kernel copy: a system call's pointer into one answers `-KOS_EFAULT`.

**A running task takes and gives back device and port windows** (`kos_window_take`,
`kos_window_release`). A take is admitted by the same function as a create's window list and puts the
window at the task's lowest free place. A release takes any of them, one the composition gave too. On
a region backend it is one locked step. On a translating one it keeps this order: no thread reaches the
window on any core, then the device's gate is shut (`arch_periph_disable`), and the record that refuses
a second holder goes last (`task_device_drop`). There the pages go in passes, and the
range in the task's space is what tells a window from one under way: while it is pending, no call of the
task finds the window, and its place is not free. While the task lives, the thread that maps or unmaps it is the only one to
finish it; a thread that dies part way takes the rest back from its own exit
(`presync_map_unwind_pass`). A memory window stays to the task's end, because the kernel writes a
waiting thread's buffer it checked when the wait began. The window of a device whose DMA memory the task
has stays for the same reason (`-KOS_EBUSY`), and so does the console's while the task serves the
console: only the end of its driver gives the console back to the kernel.

| Chip / unit | MPU covers MMIO? | Separate peripheral gate | Per-task MMIO isolation | Evidence |
|---|---|---|---|---|
| XMC4800 -- ARM v7-M PMSA (CPU-side) | yes | none per-task (some peripheral registers are PV-write-only at the bus -- a kernel/user split, not a per-master gate) | **yes** | silicon-witnessed: a granted USIC-SSC DEV window works + an ungranted peripheral poke faults MemManage (`pvprobe`, and the `xmcssc` loopback) |
| RISC-V PMP (qemu-riscv; ESP32-C6) | yes | ESP32-C6 APM/PMS (per security-mode, default-deny user; opened at boot over each device a composition grants) | **yes** (PMP discriminates per task; APM per node) | PMP path proven on qemu-riscv; **C6 SRAM enforcement + per-task peripheral isolation witnessed on silicon** (`selftest`, `mpu_fault`; `c6blink` drives GPIO10 through the 64 B pin bank its composition grants, the APM opened over it, and a windowless task's write to the matrix out-sel past the bank PMP-faults) |
| RX72M, RXv3 MPU (CPU-side) | yes | none (PRCR is an unrelated write-latch, not a privilege gate) | **yes** | silicon-witnessed: SRAM/domain enforcement (`selftest` + the `mpu_fault` cross-domain trap) AND a real granted peripheral window: `rxdrv` blinks LED6 through the 96-byte port window its composition grants while a windowless task's write to the console pin's `PB1PFS` in the ungranted MPC faults (task `rxpoke` killed) |
| K64F -- SYSMPU (bus-slave-side) | **no** | **AIPS PACR** (by privilege+master, per 4 KB slot, NOT per-task) | **no** | an unprivileged access to a supervisor-only slot faults via AIPS while SYSMPU latches no error (the Book's K64F bring-up account); a cleared PACR SP bit admits ALL user code, which `k64drv` witnesses on silicon by a windowless task reading LPTMR0 through the open slot |

Each named device app is judged on its bench capture by `tests/integration/check_<app>.sh`
(`mpu_fault` by `check_mpu_fault.sh`); `boards.md` says which boards have shown it.

**A device grant that looks useless may not be.** On the K64F the SYSMPU does not check a peripheral,
so a window there seems to add nothing. But holding the window is the only thing that authorises
`kos_periph_enable` and the other `kos_periph_*` calls. So before removing a grant, ask whether its
holder makes one of them: the `uart` and `spi` programs and `k64drv` do, and stop working without it. The
grant of `gpioblink` is the other case: on the K64F it protects nothing, and the GPIO class asks for it all
the same, so one program and one composition rule hold on every chip.

**The K64F AIPS `PACR` bit is DERIVED from the block base, not tabled** (`slot_of` / `pacr_of` /
`pacr_sp_bit`, `arch/arm/chip/mk64f/regs/aips.h`, each pinned by `static_assert`), because a table
of 128 slots would be a table of transcription errors. The derivation, from K64 RM 20.2.2-20.2.3:
a slot is one 4 KiB step of the bridge aperture, so `slot = (base - AIPS0_BASE) / 0x1000`; eight
slots share one 32-bit `PACR`, `PACRA..PACRD` at `+0x20` covering slots 0-31 and `PACRE..PACRP`
at `+0x40` covering 32-127; each slot owns a NIBBLE, field 0 at bits `[31:28]` down to field 7 at
`[3:0]`, laid out `reserved[3] / SP[2] / WP[1] / TP[0]`. So the supervisor-protect bit is
`1 << (30 - 4 * (slot % 8))`. Worked: DSPI0 at `0x4002_C000` is slot **44** -> `AIPS0_PACRF`
`0x4000_0044`, field 4 = bits `[15:12]`, `SP` = bit **14**. UART0 at `0x4006_A000` is slot 106 ->
`PACRN` `0x4000_0064` bit 22; the PIT at `0x4003_7000` is slot 55 -> `PACRG` `0x4000_0048` bit 2.
Every `PACR` resets to `0x4444_4444` on this part -- every nibble `SP = 1` -- so **every**
peripheral slot is supervisor-only until something clears it, and the coarse granularity is the
whole 4 KiB slot: `arch_periph_enable` therefore has no PIT entry, because clearing slot 55's `SP`
for a granted channel-2 window would equally expose the chained ch0+ch1 pair the timebase runs on.
A cleared `SP` lasts exactly as long as a holder: `arch_periph_disable` sets it back when the
holder's bus engine closes and when the holding task ends (`sched::exit_current`, while the window is
still held), so a slot admits all user code only while one task holds its window, and the
`mk64f` table keeps at most one block per slot. The full DSPI0 register map is in `bus-service.md`.

**The ESP32-C6 has TWO units in series, and only the CPU-side one faults.** An HP-CPU access to an
HP peripheral in user (REE) mode passes PMP first and APM second, and APM is consulted only if PMP
passed (TRM 16.1, Table 16.1-1) -- over the whole HP peripheral aperture
`0x6000_0000 .. 0x600A_FFFF` (Table 16.1-1 note 2), and TEE is always R/W/X while every drop to
user mode is REE (16.3.1). PMP is the per-task line the MMIO grant programs; **APM
(Access Permission Management, TRM chapter 16) is per SECURITY MODE** -- TEE / REE0 / REE1 / REE2 --
never per thread, and its default posture DENIES every REE mode access to every peripheral
(16.3.2 Note). So without a one-time APM open a U-mode driver reaches nothing even with a correct
PMP grant. `apm_program_gate()` runs in `arch_init` (`arch/riscv/chip/esp32c6/chip_esp32c6.cc`)
on every C6 board and programs exactly the gate assignment the image links
(`<kickos/sys/partition_gate.h>`), so this is boot-time
state on all of them, not a per-app step. Registers
(`arch/riscv/chip/esp32c6/regs/apm.h`; TRM Reg 16.1-16.5 and 16.53):

| Register | Address / offset | Reset | Contents |
|---|---|---|---|
| `HP_TEE_M0_MODE_CTRL_REG` | `0x6009_8000` (`+0x00 + 0x4*n`) | 0 | per-master security mode; the HP CPU is master **M0**, and 0 maps its U-mode to **REE0**; KickOS writes 0 and reads it back |
| `HP_APM_REGION_FILTER_EN_REG` | `HP_APM` `+0x0000` | `0x01` | bit n enables region n; region 0 on at reset |
| `HP_APM_REGIONn_ADDR_START_REG` | `+0x0004 + 0xC*n` | 0 | region start |
| `HP_APM_REGIONn_ADDR_END_REG` | `+0x0008 + 0xC*n` | `0xFFFFFFFF` | region end |
| `HP_APM_REGIONn_ATTR_REG` | `+0x000C + 0xC*n` | 0 | `R0_X` b0, `R0_W` b1, `R0_R` b2, `R1_X` b4, `R1_W` b5, `R1_R` b6, `R2_X` b8, `R2_W` b9, `R2_R` b10 (Reg 16.4) |
| `HP_APM_FUNC_CTRL_REG` | `+0x00C4` | `0xF` | `M0..M3_FUNC_EN`; KickOS writes all four enforcing and reads them back |

`HP_APM` is at `0x6009_9000`. Region 0 is written with its reset values, start 0, end
`0xFFFFFFFF`, attr 0, the catch-all that denies every REE mode everywhere. The boot writes every
word the gate rests on, on HP_APM, LP_APM and LP_APM0, reads each back once all are written, and
refuses the boot naming a word that does not hold (`arch/riscv/chip/esp32c6/apm_rows.h`); overlaps are a permit
UNION (16.3.2.3), so a later region granting `R0_R | R0_W` beats it on the overlap. `arch_init`
programs each gate's rows into its regions from 1 up and writes its `FILTER_EN` whole, so a region
no row names stays off: for REE0 each device node 0's composition grants or lists under
`dynamic_devices` and nothing else, none in an image linking no composition, so a U-mode task reaches
through the APM only a device its composition names, and no CPU peripheral and no HP SRAM, which
PMP alone gates for the HP CPU (Table 16.1-1). A window granted at run time, by a task create's window
list, is therefore over a device of `dynamic_devices`. The kernel refuses with `-KOS_EPERM` every
device window that no REE0 row opens for reads and writes (`arch_window_gate_open`, asked by
`grant_device_window_admit` on a task create's window list, on every build):
an HP thread runs in user mode, so REE0, whether or not the build enforces the PMP. So
every PMP entry over a device lies inside a row, and an HP user access the APM would refuse is a
PMP fault first where the build enforces, and refused at admission where it does not. It is a
permission refusal: the window is a device the composition did not give this node. No row opens anything to REE2, the mode
of every bus master (GDMA, SDIO, MEM_MONITOR, TRACE), so a DMA transfer could only be refused in
silence: the kernel refuses every window over a bus master with `-KOS_EPERM` on every build, and
the composition tool refuses its declaration (`encoding.bus-master`). The LP node links the same
rows and refuses, the same way, every device window no node 1 row opens: its threads run in REE1
whatever the build enforces. For the LP node, which `arch_amp_release_peers` moves to
REE1 before it wakes it because every other bus master shares REE2 at power-up (16.3.2 Note),
its slice, the shared window, the LP spans its kernel uses (its PMU row covering only the kernel's own
words, PMU_LP_INT_ST to PMU_HP_LP_CPU_COMM) and its granted devices. The APM registers are writable only in TEE mode
(= M-mode), so a REE thread cannot reprogram them even if it somehow held a PMP window over
`0x6009_9000`; the grant path refuses that window anyway (Rule 7 lists HP_APM and HP_TEE).

**An APM refusal does not fault.** Per TRM 16.5 a refused read returns 0 and a refused write is
dropped; there is no `mcause` 5/7. So per-task isolation on this chip is proven on the **PMP**
fault, and admission keeps every HP user access inside a row and every bus master's window out
(above). The one accessor left that no PMP covers is the LP CPU of an amp2 partition, which runs in
machine mode only, and the HP kernel takes the APM's violation interrupt for it. `arch_init`, with
interrupts still off, first unroutes every interrupt matrix source the ROM or an earlier boot left
on the device CPU interrupt (every map resets to 0, unrouted: TRM Reg 10.59, p.392). It then prints
each of the seven paths' (HP_APM M0-M3, LP_APM M0-M1, LP_APM0 M0) record still latched, as
`KickOS: APM <path> refused master <id> mode <m> at <address>, status <s>: latched at boot`, clears
it (Reg 16.7, 16.11, 16.15, 16.19, 16.31, 16.35, 16.47), routes each path's interrupt matrix source
to the device CPU interrupt (Table 10.3-1, sources 20, 21, 35-39) and enables it (`INT_EN`, Reg
16.22, 16.38, 16.50). The interrupt is per path and not per master: the HP CPU shares paths M0, M3,
LP_APM M1 and LP_APM0 M0 with the other masters. A path holds one record. The handler reads each
latched record (`STATUS`, `EXCEPTION_INFO0` with the master ID and mode, `EXCEPTION_INFO1` the
address, all three again where `EXCEPTION_INFO0` moved between two reads), clears it and reads
`STATUS` again, so a record latched behind the one it cleared is taken in the same run, at most four
a path (`arch/riscv/chip/esp32c6/apm_record.h`). A path's first record prints `KickOS: APM <path>
refused master <id> mode <m> at <address>, status <s>: <outcome>` (`reported`, or `node 1 stop
requested` below) as a record line, which a published console's driver receives too; after it only the path's count prints, `KickOS: APM <path> refused
<n> records`, each time it reaches a power of two, with `; lines dropped: <k>` once the console has
dropped any of the path's lines. The count stops at 2^32 - 1. A first record's line the console
dropped is offered again, whole, at each power of two until it is taken.

A path whose record is still latched after its four, or whose source the matrix still asserts with
none latched when the handler reaches it, has its `INT_EN` bit cleared and its map register zeroed,
prints `KickOS: APM <path> keeps refusing: its interrupt is off` and is not served again until the
chip resets. So a burst of more than four refusals on one path within one run of the handler turns
that path off for good: a later, unrelated refusal on it, by any master sharing it, is never
reported. A user thread on the HP CPU cannot cause such a burst, since the HP CPU is in the
handler; only a concurrent master (the LP CPU) or a record that never clears can. On the amp2 HP
node, a path turned off that the LP CPU can be recorded on (every path but HP_APM M1, which TRM
16.3.2.3 gives every master but the two CPUs; HP_APM M0, the CPU_PERI path that Table 16.1-1 marks
N/A for the LP CPU, is counted too) also stops node 1 as an LP CPU record does, whatever master its
records named, and its line ends `; node 1 stop requested: its path is unwatched`, so node 1 does
not run on with a refusal of its going silent. On a single-node build the path is only turned off. The bound is a
count, not a time: one run of the handler makes, for each of the seven paths, at most 1 + 4 x 11 +
6 register accesses (a node stop's three PMU accesses with each record and with the turn-off) and
four lines, then one node service where a stop was requested, all with interrupts off. A
record line is never written at the device from the handler: it is held whole for a published
console's driver or queued whole in a ring that a TX interrupt drains, and dropped otherwise (before
the ring is armed, after a reclaim or a panic, or on a ring with no room).

- **Master 1, the LP CPU**, on the amp2 HP node: node 1's stop is requested. The HP kernel
  requests the PMU's sleep flow with stall and reset enabled and every wake source cleared (TRM
  3.9.2; Reg 12.54-12.55). No register reports that the LP CPU stalled (`PMU_LP_CPU_PWR1`'s sleep
  request is write-trigger and reads 0), so the outcome reads `node 1 stop requested` and the stop
  is not verified by the kernel; the ampping capture witnesses it by node 1's count, which does not
  move after the line. Every far call or send to node 1 then fails with `-KOS_EPIPE`, as for a node
  that says itself that it stopped (`kickos_amp_node_stopped`; `ipc-call-reply.md`, *A node that
  stops*): one to come at once, one parked once the HP node's node service, which the APM interrupt
  runs after the stop, has delivered every reply node 1 had already put in its ring. Any record
  of the LP CPU stops node 1, a read refused as much as a write. On a single-node build the record
  is reported only.
- **Any other master**: reported only.

The record holds no PC and no read, write or fetch kind, and the refused access completes (0 read,
write dropped) before the interrupt is taken, so the stop is imprecise: node 1 runs on for the
interrupt's latency. A path's `EXCEPTION_ID` is the master's ID (TRM 16.5, p.565), numbered as in
Table 18.4-5 (16.4, p.564; p.609), where the LP CPU is 1; witnessed on HP_APM M2, the path an
LP store to HP SRAM takes, and on HP_APM M3, and assumed on the others. The TRM gives a path one record and does not
say whether a refusal while it is latched overwrites it or is lost, so an LP CPU refusal behind
another master's latched record may stop nothing. Witnessed on silicon, and stated nowhere in the
TRM: the HP CPU's sleep request stops the LP CPU, `STATUS_CLR` de-asserts the path's interrupt, and
an LP CPU record reads mode 2.

**The C6 GPIO window's granularity is a REGISTER limit, not a PMP limit, and it is a real
boundary caveat.** The GPIO matrix block is at `0x6009_1000` and the granted window (`c6blink`) is
its first **64 bytes** (`gpio.md` has every chip's) -- pow2 and 64-aligned, so one PMP NAPOT entry -- covering the pin BANK:
the output latch `GPIO_OUT` (`+0x0004`) with its atomic `W1TS` (`+0x0008`) / `W1TC` (`+0x000C`),
the direction `GPIO_ENABLE` (`+0x0020`) with `ENABLE_W1TS` (`+0x0024`) / `ENABLE_W1TC` (`+0x0028`),
and `GPIO_IN` (`+0x003C`).
The matrix out-sel `GPIO_FUNCn_OUT_SEL_CFG` (`+0x0554 + 0x4*n`) and the per-pin config and
interrupt registers (`+0x0074` up) stay OUTSIDE it, which is what makes it a capability rather
than the block: the holder drives and reads its bank but cannot ROUTE a peripheral signal onto a
pad. The rest of the block, `0x6009_1040` to its end, is the kernel-owned `gpio_matrix` device, so
no window reaches the routing either. Re-muxing is out of reach on the other stage too -- IO MUX
(`0x6009_0000`) and PCR (`0x6009_6000`) are never granted, and the pad plus out-sel are reached
only through the mediated `kos_pinmux_set` call, which writes BOTH stages of a pin its caller's
task holds and of no other, and routes no signal of a device that task does not hold.
LP_TEE (`0x600B_3400`), which holds the LP CPU's security mode, is kernel-owned as well.

The caveat is what the window's own registers are: `W1TS`/`W1TC` and `ENABLE`/`ENABLE_W1TS` are
WHOLE-PORT -- bit p addresses pin p -- so a task holding the bank can toggle the output latch,
and set the direction, of ANY pin in the port, not only its own. PMP draws the per-task line at
the register level and cannot draw it per pin; single-pin isolation would need per-pin ETM or
dedicated-GPIO features, which is out of scope. What bounds it is that only pins something muxed
onto the matrix actually drive a pad, and that no other peripheral is reachable from the window at
all. State this plainly when reasoning about the C6 boundary: the per-task line is genuine and
PMP-enforced, but its unit is a register bank, not a pin.

Consequences: on a CPU-side-MPU chip an unprivileged userspace driver can be granted only its own
peripheral window (the MMIO-grant model). On **K64F** that model is
unavailable: the kernel can open a peripheral slot to user mode (clear the AIPS `PACR` `SP` bit) or
keep it supervisor-only, but once open it is reachable by *every* unprivileged thread -- there is
no per-domain peripheral boundary. K64F peripheral drivers therefore either accept coarse
(kernel-vs-user, per-slot) isolation or mediate through a kernel syscall; SRAM/domain isolation is
unaffected (SYSMPU still enforces it). `ARCH_MPU_DEV` is meaningful only where the unit
carries a memory-type field (ARM PMSA: device + XN); it is a silent no-op on PMP and RX (R/W/X only).

**Rule 7 -- the grant path refuses kernel-reserved blocks.** Single-ownership of a peripheral is
only real if the kernel can *refuse* a grant overlapping a block it owns for life (timebase, IRQ
controller, MPU, clock/reset gates). The refusal is **mechanical and binds every granter,
privileged ones included** -- it is not "trust the granter". `grant_region_admissible(base, size,
attr)` (`kernel/grant`) is the single-region policy. It never asks who may have a device: a caller
acting for a thread checks its AUTH_MEMORY first, and a window the image declares has no caller to
check. It is: refuse size-0/wrap, refuse ANY reserved-block overlap, refuse a
memory type the chip cannot honour, then for a **device** grant require exactly one MPU descriptor
(no rounding) + a window inside one bus aperture + not a bit-band alias but for a row of the chip's apertures whole, or for a **RAM** grant require
`arch_ram_region_admissible` AND confinement to the user arena **for every caller** (no
privileged waiver), an own-image AMP partition's user share being the one range outside it
admitted, its holder root's reservation (`invariants.md`,
`amp-user-share-is-roots-reservation`) -- power-of-two size plus natural alignment on a pow2-mode backend
(PMSAv7, PMP NAPOT), a granule multiple on a base+limit one (PMSAv8, SYSMPU, RX). `ram_region_admit`
(`kernel/thread`) runs it on the prospective committed geometry of every RAM region a caller names,
a task's data grant before any domain slot is claimed, a caller-owned stack, a memory window (a
privileged child's waives this predicate and the owner) and a self-grant, in one order with one
answer each: `-KOS_ENOTSUP` for a memory type the chip cannot honour, `-KOS_EINVAL` for an extent
no one descriptor names, `-KOS_EPERM` for Rule 7, the arena or a block the granter's task did not
reserve, `-KOS_EBUSY` for a block held with another memory type. `thread_create` carries a backstop
assert. Each enforcing chip declares its owns-for-life set via `arch_reserved_blocks` (`arch.h`) and
the set is fail-closed both ways it can be stated: a chip with a chip file has it generated from the
devices the file marks `owner: kernel`, and the host tool refuses a file whose protecting unit has
none unless it says `reserved: none` (`chip.reserved`); a chip without one defines the function
itself, with **no fallback TU on purpose**, so an enforcing port that forgets it fails to *link*. The set is owns-for-life only (a neutralize-then-grant watchdog is excluded unless
its tick feeds the timebase) and includes every access-permission controller, bus-side ones
included -- the K64F AIPS bridge PACR pages, the ESP32-C6 HP_APM/HP_TEE. On a **bit-band core** (`arch_bitband_present()` != 0) the overlap
test also covers each reserved block's word-per-bit alias image, and a device grant reaching
either alias window is refused, but for one in the peripherals' that is exactly a row of the chip file's
`apertures`. The STM32F411 states one for the levels of each GPIO port, whose other registers are the
kernel's (`gpio.md`). `grant_reserved_validate` asserts once at boot (`kmain`) that the
arena + app extents are reserved-disjoint. Where nothing enforces (`KICKOS_MEMORY_ENFORCED=0`)
the whole module is inline no-op stubs, so the call sites pay zero flash; a translating board
enforces without an MPU and takes the real module.

**Arena confinement is all this predicate says about a RAM range's provenance.** WHICH task
inside the arena reserved a block is a second authority, `ram_owner_nameable` (`kernel/include/kickos/ramown.h`),
asked BESIDE Rule 7 in `ram_region_admit` and deliberately not inside it: the grant module then
stays arch-seam-only, and its host gate needs no task pool to compile. See
`arena-block-owner-is-the-reserving-task`.

**Domains vs kernel instances (complementary, not competing).** The KickCAT whole-bus sim runs
many slaves, and **each slave is its own MCU -> its own KickOS kernel**, a board of the run in a
process of its own (`KICKOS_SIM_INSTANCES`, `boards.md`, "The host simulator"). **Memory domains isolate threads/apps *within* one
kernel (one MCU).** The two compose: N simulated MCUs (kernel instances), each internally
partitioned into domains. A slave is a *board*, not a domain.

Status: **per-domain isolation is enforced everywhere it can be.** In the sim the user-RAM
arena is `mprotect`ed to the regions of the running thread's task and its stack, and a cross-domain write faults
(CI-covered by the `selftest` domain stage). The `Domain` object (the region a task's block is, its
threads' stacks apart) and the per-**chip** hardware backends are
in, and `mpu_fault`'s cross-domain store faults on SYSMPU, PMSAv6-M/v7/v8, RISC-V PMP and the RX
MPU (judged by `check_mpu_fault.sh`; the silicon runs are in `boards.md`).

---

## Drivers & interrupts

**Core idea: an interrupt is an event that wakes a thread** -- the same scheduler path as trigger
#4. The kernel owns the vector table and the real ISR; drivers attach through a kernel interrupt
API. Two flavors:

- **In-kernel drivers (privileged)** -- bootstrap/core only: system timer, interrupt controller,
  MPU, and a **minimal debug console** on the UART the board file names (write-only, buffered
  by a TX ring with a polled path, for panic/early-boot/fault reporting -- the standard
  microkernel exception, cf. seL4). Direct
  handler: `irq_attach(irq, handler, arg)` runs a privileged callback in handler mode. The
  **full UART driver** (IRQ-driven, buffered, RX/TX, multi-client) is a *userspace* driver, not
  this.
- **Userspace drivers (unprivileged -- the goal)** -- a user task granted, at creation:
  (1) **MMIO** -- the device register block added to its MPU regions (device attrs, RW,
  no-execute); (2) **IRQ-as-event** -- a `CAP_IRQ` capability on the line, minted by a
  creator holding `AUTH_IRQ` (`kos_irq_claim`) and DELEGATED to the driver at spawn, which binds the line to a
  notification (`kos_watch`, `KOS_WATCH_IRQ`) and then loops `kos_notify_wait` / service.
  The kernel's generic ISR stub masks the line, raises the binding's bit in that notification,
  flags reschedule -> PendSV switches to the now-ready driver task; the next `kos_notify_wait`
  re-arms the consumed line, so no explicit ack is needed (`kos_irq_ack` stays an OPTIONAL early
  re-arm that reacts sooner to a latched raise; the latch-and-coalesce contract keeps the event
  either way). The driver never runs in handler mode.

Two pieces of advice for a line that several threads wait for:

- On a level-triggered line, a wait by one thread while another still serves the device opens the line
  again, and it fires at once. Use one thread per line, which hands out the work, or a lock.
- If the thread that took an event ends while another already sleeps on that bit, the line stays closed
  until somebody waits for it again or acks it.

**API sketch (arch-neutral):** `irq_attach/detach` (in-kernel);
`kos_irq_claim/ack/discard/raise`, with the line tied to its notification by
`kos_watch(KOS_WATCH_IRQ, ...)`
(userspace, CAPABILITY-based: the C++ `kos::Irq` owns the cap and closes it on destruction, so
root writes `auto irq = kos::Irq::claim(line);` and the driver `auto irq = kos::Irq::adopt(cap);`,
then `irq.watch(notify_cap)`).
The notification is the delivery object (`notification-is-the-delivery-object` in
`invariants.md`): `kos_notify` raises it WITHOUT touching the controller, the doorbell a service
thread rings for an IRQ thread that owns the registers, and `kos_irq_discard`
(`KOS_SYS_IRQ_DISCARD`) drops whatever the controller has latched for the line while masking and
unmasking neither. All of it is backed by an interrupt-controller abstraction in the arch/chip
layer (NVIC on ARM; sim = signal-driven injection). Raw in-handler-mode callbacks are the
privileged `irq_attach` (TCB, not defended). `irq_inject` raises a line from
software as its device would; userspace reaches it only through `kos_irq_raise`, on a line whose
capability it holds.

### Driver packaging: class versus service

**The ruling: the class is the primitive, the service is a thin thread composed on top of it,
never the reverse.** A driver is packaged as an in-process CLASS, as a shared SERVICE, or as BOTH
-- and when it is both, the service is composed over the class.

- **Class (driver-lib).** A hardware-agnostic object linked directly into the consumer thread. No
  IPC, no thread of its own, no endpoint; the transaction runs inline, in the caller's thread. A
  tight-coupling consumer -- a KickCAT ESC in its cyclic fieldbus loop -- uses this and pays
  nothing beyond the register work.
- **Service.** A thread that owns exactly ONE class instance plus the peripheral capability, and
  multiplexes clients over a `CAP_ENDPOINT` (call/reply). Sharing and arbitration live
  here and ONLY here. It tells its clients apart by the badge on each one's copy of its endpoint
  (*Service publication* below), so a bus service fronts several mutually untrusting clients, each
  on the chip selects its use names, which several may share ([bus-service.md](bus-service.md), *What a
  client may name*). Above them the badge carries the rights the client's use declares (`KOS_RIGHT_*`,
  `<kickos/sys/rights.h>`), and the service checks the right each op needs.

**Writing your own driver** is writing a program. Its `main()` opens the device by the path its `args` give,
or takes the registers with `kos_find_device`, then loops on `kos_server_next` (`<kickos/sys/server.h>`), or on `kos_reply_recv` itself, over the path its composition
has it serve. It gives that call the event its lines raise (`kos_find_event`, or the `event` of the handle it opened), so one thread serves both its
clients and its device. It ends with an errno when it cannot start. The composition gives it the rest:
`devices`, `watches`, `serves`. `system/service/uart/uart.cc` is the full example, with interrupts, rights and
queues, over the loop it shares with the USB console, `system/service/console_service.h`; `user/apps/common/drvready/latecon.cc` is the smallest one, polled.

The class is written first and DEFINES the API; the service is a transport over that same API and
is not allowed to invent its own.

**The 1:1 rule is what stops it rotting.** The service request protocol MUST be a 1:1
serialisation of the class methods -- the endpoint is literally "the class API, over the wire". If
the two drift, two APIs must be maintained and the hardware-agnostic contract erodes. A new
capability on the class is a new message on the service, mechanically. The wire form of that rule
for SPI/I2C is `bus-service.md`.

The class API must therefore assume none of the things a service has: it does not own a thread (it
runs in the caller's thread inline, or in the service's thread when shared, and must work either
way), it does not own an endpoint (it is a synchronous transaction primitive, and any blocking is
the caller's wait rather than an IPC it initiates), and it assumes no exclusivity beyond the
peripheral capability it was handed.

**Two capability shapes, both first-class.** In the class model the cap IS the hardware -- the
MMIO region granted at spawn, "you hold the device", and holding the region is the authority, so
single-writer is free. In the service model the cap is an endpoint cap -- "you may ASK the holder"
-- and the client never touches the MMIO, holding only the right to send requests. Neither is the
"real" one, and one task may hold a device of each kind: it opens the one and connects to the other, and
uses both with the same calls.

**This is the microkernel dividend, stated concretely.** Because drivers live in userspace, the
CONSUMER chooses the coupling and pays only for what it uses: link the class and call it inline
for lowest latency and zero kernel tax, or talk to the service and pay the round-trip deliberately
in exchange for arbitration and isolation from the device. The kernel levies no driver tax at all
-- it only routes capabilities -- so the same peripheral is a private inline class in one image
and a shared service in another with NO kernel change. A kernel-resident driver cannot offer that
choice.

**Bus versus device (the SPI shape).** A shared bus needs a second split INSIDE the class layer: a
**bus class** owns the peripheral, its cap and the transaction engine, and a **device handle**
carries chip-select plus per-device config and is issued against a bus. A sole user of a bus holds
its own bus instance fully inline with no arbitration; when unrelated clients share it, a bus
SERVICE owns the bus class and arbitrates device-handle traffic. The one-block-many-modes parts
(XMC USIC, RX SCI = UART/SPI/I2C by mode) resolve the mode-select seam IN THE CLASS, not the
service. Multi-instance is thread-per-instance: one service thread per bus or device it fronts.

A **watchdog is a class by default**, and the exception proves the rule: it is single-owner
liveness proof, so it is instantiated in the thread that must prove it is alive and the kick
authority is the cap on its MMIO region. Routing the kick through a service would INVERT its
purpose -- if the service thread wedged, every client would fail to kick, which is the exact
failure a watchdog exists to catch. The one service case is a software-watchdog SUPERVISOR: N
threads check in, the supervisor owns the watchdog class instance and kicks the hardware only if
all checked in. Still built on the class.

**Class-driver leaf (shared register logic across the trust boundary).** Where the kernel and a
userspace driver run the same device register sequence, that logic is factored into a
**freestanding class-driver leaf** (`kickos_class_<chip>`, e.g. `xmc4800/class/usic_class.h`)
written to the kernel bar: POD state + free functions taking the instance context by **explicit
base** (`op(uintptr_t base, ...)`, never an internal instance index), **no** constructor/
destructor, **no** mutable static, no exceptions/STL -- so it links **unchanged from BOTH the
privileged TCB and an unprivileged userspace driver**. RAII-owning handles and STL ergonomics live
ONLY in the userspace service/inline wrapper above it; the class/service boundary IS the
constructor-freedom boundary. This is orthogonal to Rule 7: sharing the register *code* is a
link-time decision, refusing the resource *grant* is a runtime one -- sharing a block's register
code grants no instance of it, and a kernel-owned instance stays refused. The leaf's objects go
into the chip archive for the kernel and into `kickos_class_<chip>` for a driver
(`arch/CMakeLists.txt`), so one copy of a chip's register code serves the kernel console and the
userspace driver alike. The package installs the leaf's `class/*.h` beside its other headers, so
an out-of-tree driver links `KickOS::kickos_class_<chip>` and includes them by bare name.

**Consistency payoff:** identical driver code in the **sim** (IRQ = injected event) and on
**hardware** (real NVIC line). This is exactly the KickCAT path: the ESC SYNC0/PDI IRQ (real) or
an emulated ESC's event (sim) wakes a userspace EtherCAT driver task that services the ESC and
feeds the slave app.

---

## C++ decisions

- **Kernel**: freestanding C++ -- `-ffreestanding -fno-exceptions -fno-rtti
  -fno-threadsafe-statics -fno-use-cxa-atexit`. Bring-up runs only the KickOS-owned
  `.init_array` set before `kmain`; every other constructor runs from its image's first thread
  with the kernel live (`ctors-run-before-their-image-entry` in `invariants.md`).
  Of the usual ABI stubs only `__dso_handle` exists (`user/src/newlib_stubs.cc`, and it is in
  `tests/static/weak_allowlist.txt`): `-fno-use-cxa-atexit` removes the need for `__cxa_atexit`, and
  `__cxa_pure_virtual` is never emitted because nothing declares a pure virtual. **`operator
  new/delete` is not provided at all** -- the kernel's link takes no C++ library (`-nostdlib++`,
  `tools/image-link.py`), so a stray `operator new` is a LINK ERROR rather than a silent heap
  allocation; where the kernel shares the program's link, as on the sim, the allocation leg of
  `tests/static/check_kernel_got.sh`, run on every backend's kernel archives, refuses it
  (maintainer, 2026-11-25). No implicitly
  heap-allocating STL. `extern "C"` at asm/startup/syscall seams.
- **Userspace**: **full C++** (`-fexceptions -frtti`): every app links the toolchain's
  `libstdc++`/`libsupc++` over the **toolchain's own libc** -- the KickOS toolchain's newlib on every arch -- so the C++
  runtime rides its native libc, no cross-libc header/ABI collision (see the NuttX lesson above).
- **libc**: one freestanding KickOS libc for the kernel + freestanding userspace, identical on sim
  and target. Its ABI is kept **newlib-family-compatible** so newlib interop stays clean. The bottom edge is a syscall-stub porting layer
  (`_sbrk`, `_write/_read/_close/_fstat/_isatty/_exit/_kill/_getpid`, `_fcntl`, whose
  `F_SETFL`/`F_GETFL` carry one `O_NONBLOCK` for fds 0 to 2, which share one task-wide
  description (`console.md`, "Non-blocking stdout"), `_impure_ptr`/reent,
  newlib's retargetable locks, and C++ guard/lock hooks) routed to KickOS
  syscalls: one newlib seam fleet-wide.
- **Per-thread reentrant state**: on every board, every
  pool thread has its own `struct _reent` at the base of its own stack block, below its TLS block, so
  it can overlap no `thread_local`. It is primed by `thread_create`, beside the cell, from the
  image's copy of libc's process-wide state, as the image's `.data` holds it before any start;
  idle runs on image 0's live process-wide state. The carve ends in a cell of
  `KICKOS_REENT_CELL_WORDS` words that ends at the thread pointer: the user runtime's own words
  (thread keys and their generations, the onces it runs, the C++ exception state, the
  `thread_local` destructor list), then the state's address, then the thread's lock id, all
  written once by `thread_create` (`kernel/include/kickos/reent.h`). Under `KICKOS_REENT_PER_THREAD` (armv8a, rv64imac, lx6, x86_64
  and the sim, whose KickOS-toolchain newlib is dynamic-reent) libc calls `__getreent()`, which reads
  that cell, and no switch writes anything. Elsewhere libc reads one word, `&_impure_ptr`, and
  `kickos_switch_landed` (`kernel/time/time.cc`) rewrites it at every switch, under the incoming
  thread's regions, which is correct only while one core runs its readers. `errno` is that
  struct's first member, so this, and not a `thread_local`, is what makes `errno` follow the
  thread.
  `kos_thread_self` derives the caller's handle from the cell's lock id with one load and no
  kernel entry (read through `_impure_ptr` where libc reads that word). The kernel never reads it back: every kernel path takes the
  caller from the scheduler, so a thread that overwrites its copy misleads only itself.
  newlib's `_REENT_INIT_PTR` (its `sys/reent.h`) aims every copy's `_stdin`/`_stdout`/`_stderr`
  at the one global `__sf[3]`, so
  **stdio buffering stays process-wide** however many copies exist.
- **The libc locks**: each newlib static lock (malloc's, stdio's set-up, the exit handlers', the
  environment's, ...) and each `FILE`'s lock is a recursive lock of its own
  (`user/src/newlib_lock.cc`), so a `printf` that allocates nothing never waits behind an
  allocation. A stdio call that allocates still waits on malloc's lock while it holds its
  stream's. newlib takes malloc's lock inside the others and never the reverse, and a thread
  taking any other lock while it holds malloc's traps. Each is a mutex word (`kos_mutex_t`) in the
  static data of the heap's owner, beside a depth only its holder writes; the owner is the word
  itself, compared with the caller's seated lock id (`kickos_self_lock_id`), so neither a take, a
  recursion nor a release enters the kernel unless another thread waits. So priority inheritance
  holds. A holder that dies holding one leaves its dead id in the word and what the lock
  guards torn: a heap, a `FILE`, the environment, the exit-handler table or stdio's set-up. So the
  next take answers `-KOS_EOWNERDEAD` and traps its taker, ending its task; on a chip that holds
  one task, whose init shares the image's libc, it ends the whole image. A cancelled
  wait asks again through the contended entry alone (`kickos_mutex_lock_entry`), never the
  compare-and-swap, so the thread dies at that entry. A thread cancelled before an uncontended take
  dies at the first system call inside the section, holding the lock: inside stdio that is
  `_write`, and that lock's next taker traps. malloc's section makes no system call (`_sbrk`
  is a user bump), so a cancel never ends a thread inside it. The space's startup is the same case:
  a starter that is not its task's entry thread, cancelled before it takes a libc lock, dies at the
  first system call a constructor makes, and the lock's next taker traps, ending the task. A
  try-acquire tries the mutex with a zero deadline. There is one set of static locks per address
  space, which is one per heap, plus one lock per `FILE`: a translating board starts each space's
  copy of the image data at zero, so each task has its own; a region board's tasks share the
  image's, and any of their threads can take them, so one thread can stall every task's stdio and
  malloc. Being
  words, they cost no capability slot, no kernel object and no task budget, and
  `kos_libc_malloc_lock` and `kos_libc_file_lock` name each for a caller that must take one
  directly. The toolchain's newlib must be
  built with retargetable locking (KickOS toolchain 1.2 on): the TU refuses to compile against one
  without it, and a link forces its object in ahead of libc's no-op defaults. `std::call_once`
  is not one of these locks: its waiters park on the once's own word (`user/src/gthr_once.cc`)
  and lend the thread running the function no priority.

---

## Build system

- **CMake + Ninja.** Toolchain files `cmake/toolchain-*.cmake`, one per toolchain family plus
  the host's and the installed package's; presets in `CMakePresets.json` + `cmake/presets/*.json`.
- Board select `-DKICKOS_BOARD=<board>` plus `-DKICKOS_CONFIG_VARIANT=<variant>` (or a preset,
  which sets that pair, the toolchain file and test-shape knobs such as `KICKOS_TEST_SHAPE`);
  the board descriptor pins chip, arch,
  memory map, console driver, clock config, linker script, and the variant's defconfig
  states the configuration, the memory-protection posture included.
- Static libs link as two groups: the user side's RESCAN group (`kickos_user_<profile>`, one per
  newlib profile, `kickos_lib` and the libc) and the kernel's (`kickos_kernel` (TCB/scheduler),
  `kickos_chip_<chip>`, `kickos_arch_<arch>` and `kickos_lib`), since arch, chip and kernel
  reference each other. A clean split
  separates `kickos_kernel` (TCB/scheduler) from **`kickos_system`** -- the fleet-wide system
  layer: an INTERFACE header home for the syscall error taxonomy (`errno.h`), the
  capability-index convention (`cap_index.h`, renumberable downward only), the init seam
  (`init.h`); and the home of the
  class/service driver layer plus the composed init, both **populated**.
  `system/driver/<chip>/` carries the UART, SPI and USB device engines of
  each chip, which the `uart`, `spi` and `usbcon` programs (`system/service/`) run (shared ones in
  `system/driver/{espuart,ns16550,pl011uart,pl022spi,dw_ssi,dw_otg}/`), the engines of the I2C class, which the `i2c`
  program runs (`rx72m/i2c`, and `cv1800b/i2c` over the shared DW_apb_i2c engine in `system/driver/dw_i2c/`), and `system/init/compose/` carries the init, which
  walks the composition table.
  `kickos_system` carries no archive, so it links separately (never in a RESCAN
  group) and is propagated to every app via `kickos_core`.
- **Dependency-inversion packaging (the DX goal).** KickOS installs/exports a CMake package
  (config + libs + startup object + board linker script + flags). Consumption modes: **in-tree**
  (`add_subdirectory(KickOS)` or `FetchContent_MakeAvailable`, which leave the caller's scope
  holding the same `KICKOS_*` variables the package config sets, so the `kickos_*` functions and
  `KickOS::` names work alike) and **out-of-tree** (`find_package(KickOS)` / export tarball, a la
  NuttX `make export`). Warnings are errors only when KickOS is the top-level project
  (`KICKOS_WERROR` overrides).
- **Ergonomic bar: match NuttX's CMake export.** NuttX bakes the whole link recipe (flags,
  linker script, `_start` entry, `--start-group` of its libs) into the exported *toolchain*, so
  the app is a plain `add_executable`. KickOS offers the same feel two ways:
  ```cmake
  find_package(KickOS REQUIRED)              # or FetchContent
  add_executable(my_slave main.cc)
  target_link_libraries(my_slave PRIVATE KickOS::kernel KickOS::system_default)
  ```
  The exported `KickOS::kernel` INTERFACE target carries the component link group + flags
  with no init in its archive group, and is full C++ on every board. A project configures with the
  toolchain file the package ships, the sim's `toolchain-sim.cmake` as any board's. On the
  sim the package makes the image link the default linker launcher, so a plain executable
  linking `KickOS::kernel` is an image too, and any other link runs unchanged.
  `KickOS::kernel` links beside exactly
  one system target, which carries the init, the emitted table and the heap:
  `kickos_compose(<system> <composition.yaml>)` makes one, `kickos_compose(<system> PARTITION
  <node0.yaml>...)` one on a node of an AMP partition, and `KickOS::system_default` is the
  board's default composition's; the configure refuses a
  board with none. Every exported target
  is named `KickOS::<name>`: installed through the export's namespace, in tree through an `ALIAS`
  of the same name, so the package's own CMake names one target either way.
  A flag or link mode the kernel needs is set where inheritance carries it to a library added
  later, the kernel's interface target `KickOS::kernel`, never on a list of libraries
  (maintainer, 2026-10-07).
  Those two lines carry the whole link recipe **on MCU targets too**, not just the sim: the
  bare-metal link recipe, the chip linker script and -- via `INTERFACE_LINK_DEPENDS` -- a real
  build-system dependency on that script all ride the exported target, so an edited `.ld` relinks
  instead of leaving a stale image to flash. Every image but the sim's adds one line that is not
  optional, `kickos_emit_image(<target>)`, or `kickos_image_link(<target>)` for a link nobody
  emits: the kernel's link group opens on a flag only `tools/image-link.py` takes, and only that
  call makes it the linker launcher, so a cross link without it fails. No usage requirement can
  set a launcher, nor carry the `POST_BUILD` action that turns the ELF into `.bin` and `.hex`, and
  into the esptool `.app.bin` on a chip whose ROM boots that format. x86_64 writes the same lines: what
  firmware loads is a PE32+ UEFI application, which the compiler driver cannot link, so the
  installed `cmake/toolchain-x86_64-uefi.cmake` sets the executable link rule to
  `tools/x86_64-link.sh` and the suffix to `.efi`. That tool takes the driver's `-Wl,` spelling,
  runs the two guards over every input, links the kernel with `ld -m i386pep`, and writes
  `<image>.map` and `<image>.elf`, an ELF twin of the PE image whose DWARF a debugger can read;
  the section scripts and the boot and kernel-landing objects ride the exported leaves. An app
  whose sources open a device of a driver class
  adds `kickos_link_class_backends(<target> <class>...)` before its `target_link_libraries` line: an
  app names the class (it is already in its `#include` list), and gets the archive the chip's build
  selected with `kickos_select_class_backend`, linked ahead of the rescan group. That archive carries
  the opens of the class over the chip's one engine, for a device the task drives itself. An app that only
  connects to a UART or an SPI bus another task serves names no class: the connect and the calls are in
  the user library, so it carries no engine and links on a chip that has none. In tree, `user/apps` applies this tree's `-Werror` plus
  `C_STANDARD 11` posture to every app at directory scope. Switching sim<->MCU is a one-word
  `BOARD`/toolchain change.
  First-class acceptance criterion, gated both ways (`tests/integration/check_oot_export{,_mcu}.sh`)
  on one board per `KICKOS_ARCH` (`tests/integration/oot_arch_boards.txt`); these and
  `check_oot_mcu_run.sh` are the only things in the tree that read an installed package from
  outside.
  KickOS's own warning flags are **never** part of that interface -- they are this project's
  hygiene policy, applied `PRIVATE` to targets we own, and a consumer's diagnostics stay theirs.
- **Programs.** A composition's task runs `program: <target>`, a driver's too. A program is an executable whose
  `main(argc, argv)` is the task's entry, its return passed to `exit()`. `exit()` from any thread
  ends its task (maintainer, 2026-10-29). A signal whose default action ends a process ends the
  task with 128 + sig, so `abort`, a failed `assert` and `std::terminate` in any thread end it with
  134. A program links `KickOS::kickos` (`kickos` in
  tree): the user headers and runtime, without the kernel. A program's `main` stays `main` at
  compile; only the image link renames one where it must (below).
  `program: main` is the executable
  linking the system, or the target `kickos_compose(<system> <file> DEFAULT <target>)` names,
  which that call links the system into, and `kickos_emit_image(<system>)` then emits that
  target. `kickos_compose` resolves each other name to its target once the directory ends, so a
  program may be declared after the system. A program that is the executable linking the system
  runs from that link's own objects. Any other is linked through `tools/image-link.py --program`:
  its own link writes its relocatable link and records CMake's link command beside it, and the
  final link of each system running it replays that command for each task running it, with the
  task's declaration and header. On the sim a
  program's `main` is renamed `<task>_main` there. The table names the program each task runs, as
  the composition spells it.
- **Images.** An image is the user code of one link with its own copy of everything it links:
  its statics, its heap, its libc state, its constructors. The init is an image of its own, so an
  app is two: image 0, the init (`KickOS::init`, its own copy of the table and
  its header), and image 1, every other object of the link. On a translating board every space starts from its own copy of its image's data.
  Each image starts with a header (`user/include/kickos/sys/image.h`) that the final link fills
  in.
  The link that writes the headers checks each one, with the declarations it points at, and stops
  with a sentence naming the program and what is wrong (*The check of the headers* below). Before
  root is created the kernel tests each header for one thing, that it and the kernel are one build, and
  counts the programs and their declarations against its pools (`kernel/task/image.cc`). It panics
  otherwise: an update that stopped before a program's header leaves such a flash. One that stopped
  after it is not seen. Root starts from image 0's header and runs image
  0's code over image 0's window. Every other task runs the image that holds its declaration; its threads get that image's window as their data region, are primed
  from that image's libc state and return into that image's exit path. An image's constructors
  run once, in the first of its threads to enter it (`kickos_image_start_once`): the init's in
  root before the walk, the app's in the entry thread of the first task the init starts. Where no
  backend translates, each start of a task first copies its image's data from the first values the
  image keeps and zeroes its `.bss` (`kickos_image_crt0`), so its constructors run again. The sim
  does the same: its link puts each image's data, `.bss` and constructors between bounds of its own,
  and the kernel keeps each image's first values at boot. The app's
  header points at the image's declarations, one per task of the composition in its table order,
  which the composer emits beside the table: name, priority, ceiling, cores, stack, authority,
  and the device windows, port windows and lines; the declarations of every image are numbered in
  image order. A declaration is
  `start: init`, which only the init starts, or `start: on_request`, which any creator holding
  `AUTH_TASKS` starts.
- **Programs and their instances.** `kos_task_create("filter", &params, &task)` (`struct
  kos_task_params`) starts a declared task of the program `filter`: `params.instance` names it, or
  NULL starts the first one the kernel takes. The name is the composition's: a program, or `main` for
  the executable's own. The kernel knows no name. The library
  (`user/src/task_create.cc`) reads the table, which every image holds, and gives the kernel the
  declaration's number, which is the task's place in the table; `kos_instance_find` answers it for
  a `KOS_WATCH_INSTANCE` watch. The kernel refuses a number past the last declaration
  (`-KOS_ENOENT`), and checks every right against the declaration, so a caller that skips the
  library gains nothing. With no instance named the library asks for one after the other, so two
  creators at once may each get a later one than the first free. An instance is live from its create
  until its task is dead, and a second create of it answers `-KOS_EBUSY`. The create never waits: an
  instance whose last incarnation has ended but is not yet dead answers `-KOS_EAGAIN`, and a
  `KOS_WATCH_INSTANCE` watch reports when it can start again. A declaration with neither
  `restart` nor `start: on_request` starts once: a create of it after its first incarnation started
  answers `-KOS_EPERM`, on every board. The creator holds
  `AUTH_TASKS` and every authority bit the declaration names (`-KOS_EPERM`, never narrowed), and
  its ceiling and cores. The kernel builds the task with the declaration's ceiling and cores and
  starts its entry thread at the declared priority, with the declared authority; the caller's
  `params.caps` and `params.windows` go to the task, for each of its threads. The entry is the image header's
  `decl_start`, `kickos_program_entry`, and its argument is a `struct kos_task_args` at the top of
  its own stack: argc, the declaration's number, the shared block `params.block` names, the argv
  vector and its strings. The library packs argv into bytes, each string named by its offset, at most
  `KICKOS_MAX_ARGC` strings and `KICKOS_ARGV_MAX` bytes; with no argv it is the instance's name, then
  the `args` its composition states, which the table holds already packed. The
  kernel copies the bytes once, onto that stack, and refuses a string that starts or ends outside
  them (`-KOS_EINVAL`); the image's entry turns the offsets into addresses. A declaration naming a ready
  endpoint takes it from `params.caps`, so a `KOS_WATCH_TASK` watch reports a first receive on it
  whenever the watch is armed, and a watch armed after the task ended raises at once. A declared device,
  line or console asks the creator for `AUTH_MEMORY`, `AUTH_IRQ` or `AUTH_CONSOLE`.
- **A driver's start.** A driver is a program like any other, and the init starts it as it starts every
  task: it claims each line at the trigger its chip file states, on the core the task runs on, binds a line
  of a device the task watches to its bit of `/self/events`, and passes the windows, capabilities and pins
  the composition gives. The task that takes the console gets it by the init's own call ahead of the create
  (`console.md`, *Capability handover*). The init holds one task's lines while it starts it, which the
  composition tool counts in its budget. The kernel still reads the declaration's devices and lines, to
  know which authority the creator needs and which retiring line holds an instance watch back.
- **The image link.**
  `kickos_emit_image()`, or `kickos_image_link()` for a link nobody emits, makes
  `tools/image-link.py` the target's linker launcher, so an image link starts from CMake's own
  link command. On region and flat boards, the ESP32 and the RX, the tool links each image on its
  own first (`-r`) and makes every symbol local but the header, image `n`'s renamed
  `kickos_image<n>_header` past image 0. An object marked `KOS_IMAGE_INIT_OBJECT()` goes to image 0 alone, one
  marked `KOS_IMAGE_BOTH_OBJECT()` and every archive to every image, one marked
  `KOS_IMAGE_TASK_OBJECT(k)` (the table copy and header the composer generates for declaration
  `k`) to image `k + 1` alone, and any other object to the image of every declaration not
  running a program of another target, so declared task `k` runs
  image `k + 1`, which holds the whole app. A link holding no marked object is one image. One
  final link then places them with the kernel, each image's window sized from what it holds, its
  `.data`, its `.bss` and the composition's heap, rounded to the protection unit's rule, and that
  ELF is the one a debugger loads. The bounds the final link states for image `n` are
  renamed from `cmake/image_names.txt` to `__kickos_image<n>_*`, and no other reference of an
  image may resolve to the kernel or to another image. The images share the link's one
  thread-local segment: each image's part is its own span of it at its own offset, and its
  threads' thread pointer sits that far below their block. On armv8a, rv64imac and x86_64 each image is a program of its own
  link at the fixed user base, `<app>.image<n>.elf`, the same partition giving the init's and
  one per declared task, and the kernel's link embeds their loadable bytes (`cmake/embed_names.txt`
  names what the kernel takes from the programs): image 0's where its program was linked, every
  later image's text and window on pages of their own in `.kickos_images`, with the table of
  where each one's frames are (`__kickos_image_frames`). On x86_64 the PE32+ image holds image 0
  one section per part, at the program's own offsets, and the later images in `.kimgs`, wherever
  firmware loads it. A space maps its own image alone. `tools/gdb/kickos.py` loads the symbols of
  the program the stopped task runs beside the kernel's.
- **The check of the headers.** Every image link ends with `tools/image_check.py` over the file it
  wrote, in the tree and in an installed package alike, once per link and so once per AMP node. A
  refused program leaves no image. The message names it, says what is wrong, then gives the rule
  and the figures it read: "image-link: app: program `uart` (image 2): its heap is misaligned,
  overlaps its bss or lies outside its writable memory (HEAP: heap_start 0x...)". The rules
  are one table, `<kickos/sys/image_rules.def>`, whose conditions are both C++ and Python: the check
  reads them as Python, and the kernel compiles the first four for its boot test. A header is made of the target's
  words, which the check widens, so one host checks 32-bit and 64-bit images. What a program is held
  to comes from the linked image too: the memories its linker script states, the system's pools, and
  the kernel's own limits and device tables, which `kernel/task/image.cc` states in
  `.kickos_image_limits`, a section no board loads. A board that enforces no memory is held to every
  rule but these: where a program's code, writable memory and thread-local data lie, whether two
  programs overlap (`KOS_IMAGE_SPAN_RULE`, `KOS_IMAGE_PEER_RULE`), whether its declarations, their names
  and their grants lie in its code (`DECL_SPAN`, `DECL_NAME`, `DECL_GRANTS`), and which addresses a
  device window may cover (`DECL_DEVICE`, `DECL_RESERVED`, `DECL_BIT_BAND`, `DECL_REGION`). A device window is held
  to the same rules as `grant_device_window_admit`, but for the bus gate, and
  `tests/unit/grantaperture` asks both about the same windows.

  A loader of programs the build did not declare can compile the rows on a header's form, on its own
  spans and on its declarations. It has to bring the functions the conditions call, the order in which
  the rows are held, and `b`: no call gives a task those bounds yet. `BUILD_ID`, the thread-local rows
  and the pool in `WINDOW_KERNEL` cannot serve it as they are: each supposes a program linked with
  the kernel.

  Two questions stay with the kernel, which asks them each time a task is created with the window:
  whether the chip's bus gate opens it to this node (`arch_window_gate_open`), and on the sim whether
  the host mapped the device there. The interrupt controller's own lines (`arch_irq_line_kernel_owned`)
  are refused at the claim. The composition tool cannot emit a declaration that fails the first or
  the third.

  **The kernel trusts what the link checked.** It reads every other field of a header, and every
  declaration, as it is in flash. Nothing names damage there, and it is not always the damaged
  program that suffers:
  - `cas_start`, `cas_store` (armv6-M and RX): every switch compares the stopped address with these,
    whatever thread stopped. A wrong window moves any thread of the system that stops inside it, another
    program's or a kernel one, to the start the header states, where it runs on with its own registers
    and its own rights;
  - `window_start`, `window_size` (region boards): the program gets other memory than its own, another
    program's or the kernel's included, and the kernel takes addresses there for the program's own in
    its system calls. A window over a device stops the boot. A translating board maps the spans of
    the kernel's own table instead;
  - `init_args`, `reent_*`, `tls_*`, `data_*`: the kernel itself reads or writes there (`tls_offset`
    becomes a thread's own pointer to its data, which the thread then follows), at boot, when a
    thread of the program is created, or at every switch to it (`reent_seat`). A wrong place or size
    changes the kernel's memory or another program's, hands the program a copy of what lies there, or
    stops the system with a kernel fault. The init's `reent_template` is also the state idle runs on;
  - `stamp`: the banner prints what lies there, or the boot stops with a kernel fault;
  - `start`, `decl_start`, `task_start`, `thread_return`: the program's threads run from a wrong address
    with the program's own rights, and mostly fault. For the init that ends the system;
  - `decl_count`: a higher one stops the boot, since the pools hold no such task. A lower one gives each
    declaration after it another number, so a create starts another program's task, or finds none;
  - `decls`, and a declaration's offsets: the kernel reads the declaration, its name or its devices
    elsewhere, and may stop with a kernel fault;
  - the rest of a declaration: the task gets another priority, right, budget or start rule. The kernel
    still holds it to what its creator has, and the init has every right. A larger budget takes
    room the pools count for other tasks.
- **A driver class on a chip.** `kickos_add_class_engines(<class> [SOURCES] [CLASS] [REGDIR])` builds
  `kickos_<class>`, the class front over the chip's engines, a freestanding,
  exported library linking `kickos_user`, its `.data`/`.bss` landing app-side. A program that opens a device
  of the class links it (`kickos_link_class_backends`). The `KICKOS_BOARD` cache-var help is
  **derived from a glob** over `boards/*/board.cmake`, so it does not go stale against the fleet;
  a cross build never shows it, its toolchain file having made the cache entry first.
- **Declaring a QEMU test.** The test helpers are the tree's own, in the uninstalled
  `tests/cmake/kickos_tests.cmake`: `kickos_add_qemu_test([NAME] TARGET SCRIPT ...)` is a QEMU
  boot gate (exit 77 = SKIP) that keeps the per-board QEMU env prefix in exactly one place.
- **CTest** runs the sim ELF natively in CI.

---

## Object model, capabilities & IPC

The object/credential model layered on the MPU enforcement. Enforcement is only meaningful once
hardware constrains unprivileged userspace, so this model is designed against *all* object types
that exist (endpoint, notification, IRQ handle, memory grant), not over-fit to one. **Status:
every `CapType` is live**: `CAP_ENDPOINT`, `CAP_IRQ` (a tier-1 interrupt-line binding, minted by `irq_claim` -- see
*Drivers & interrupts* above), `CAP_NOTIFY` and `CAP_WATCH` everywhere, and
`CAP_FRAME` (a RUN of physical frames) and `CAP_ASPACE` (an address space, named by a
generational domain handle) only where the board translates. `CAP_KIND_MAX` is checked against
the entry's 4-bit type field, which holds 16 values. Each object pool was added additively
via the recipe in Book ch.8.2, and `CAP_ASPACE` adds none and holds no reference: its handle goes
stale at its task's end, and the space gives back every run it maps at its task's death. A frame run is charged to the
task that minted it for the run's whole life (`invariants.md`,
`task-within-its-budget-finds-its-slot`). When the minter dies, a task that holds a capability
to the run or maps it keeps the run and is charged nothing for it; its capability table, its range
list and the run pool bound what it can keep. The per-task admission walks the asking task's
table with interrupts masked, in time linear in its capability slots:
each charged entry costs a `SlotPool::live_index`, and each IRQ binding's notification a
`SlotPool::index_of`, which divides on the 64-bit targets, where `sizeof(Notification)` is 24,
and not on the 32-bit ones, where it is 16. On an AMP node a notification holds one word more for each node
of the partition, so it divides there too unless the size is a power of two. An IRQ binding's attach to a notification (a
`kos_watch` of an IRQ line) and a console publish run that admission for
every task instead, still masked, in time linear in the capability slots of every task.
The contract below is code-synced to `kernel/include/kickos/cap.h`,
`kernel/syscall/cap.cc`, `kernel/syscall/syscall.cc`.

**Task budgets.** Every task has its own budget of each kind `KOS_BUDGET_KINDS` lists: threads,
RAM bytes, RAM blocks, pages, endpoints, notifications, IRQ bindings, frame runs and capability
slots. The budgets are fixed when the SYSTEM is built, by the composition on the host, one set
per task: a task's figure is the one its declaration states, refused when it is below what the
composition shows the task holding; else the composition's `budgets`, else the kernel build's Kconfig default
(`KICKOS_BUDGET_*`), either raised to at least what the composition shows the task holding;
root's are the init's. Each kind that names a pool sizes
that pool, at the same build, to the sum of every task's budget, the init's and the
composition's `reserve`, with one endpoint more where a console may be published and one frame run more per
device with DMA memory, so **a task within its budget always finds its slot, whatever the other
tasks hold.** RAM bytes and pages name no pool. Pages, and RAM bytes on a translating board, bound the
task and size nothing; on a region board RAM bytes are a range of the arena set aside for the task. A take
past the budget is refused before any slot is claimed (-KOS_EAGAIN, or NULL from
`kos_ram_alloc`). Nothing changes a budget or a pool size at run time. What a task uses is read
off what it holds at the moment it asks, never counted beside it, so a close or a
death gives it back with nothing to refund. Capability slots are the exception to a close: they
count the task's table, which only the end of its death sweep gives back. One object counts once
however many capabilities name it. The standard output is in no task's table and counts against none: the kernel's entry
keeps its endpoint, in that one slot more. A capability delegated into a task, or seated by the
kernel, counts against the task that holds it, and a create's grant list is checked against the new
task before it lands. A
notification also counts while a held IRQ binding raises into it,
since the binding keeps its slot allocated, and attaching a binding is checked against every task
holding the line. A client that keeps a capability on a dead endpoint keeps paying for that slot
until it closes it. A dying thread counts until its capability sweep is done, so a sibling
cannot take its share early. A frame run counts against the task that minted it for its whole
life, wherever it is mapped and whoever holds it.

**Every budget is a ceiling, and a pool's budgets sum to at most the pool**, checked on the host
by the composer (maintainer, 2026-10-22; `tools/compose/kickos_compose/supply.py`).

**A task's RAM on a region board.** `ram_bytes` is RAM set aside, used or not: the boot carves one range of
the arena for each declaration that states some, and it is that task's for the life of the system
(`kernel/mem/ramown.cc`). A figure larger than what the task reserves costs the difference.

- *Placement.* The ranges come off the top of the arena, those on the largest alignment first; the boot
  stacks, the init's blocks and the default stacks grow from its bottom. A range is cut to whole units of a
  region. Where a region is any run of a granule it sits on the granule. Where a region is a power of two it
  starts on the largest power of two it holds, and is not rounded up itself. So a range loses only the
  bytes between its end and the range above it, less than that power of two, and the largest such piece is
  kept for a later range that fits it.
- *Inside.* A block is a region: its size counts as the hardware rounds it. Blocks are placed from the top
  of the range down. Where a region is a power of two, blocks whose rounded sizes add up to the budget
  always fit, in any order.
- *Reset.* No call frees one block. All of a task's blocks go at once when its next incarnation is
  created, which waits until every thread of the last one, and every task it owned, is gone. Nothing
  can then reach the range: a memory window is lent only at a create, to a task the lender then owns, a wait or a
  message that names a byte of the range belongs to a thread of one of those tasks, and the kernel writes
  there for one of those threads, under the lock or in the thread's own call. The reset is a walk of the
  task's block records, bounded by its RAM blocks budget.
- *Clearing.* A block is cleared when it is handed out, with interrupts open, and names nobody before it is
  cleared. So no life of a task reads what an earlier one left, and no large clear runs at a death or a start.
- *The init* never starts again. It has no range, and its blocks come from the arena for the life of the
  system: the stacks, rings and shared regions it lends are counted there.
- *A device left running.* When a driver dies the kernel stops only the bus masters whose one gate is their
  own reset (`arch_periph_disable`): ETH0 of the XMC4800 and the USB core of the CV1800B. Every other goes on, and no
  driver may count on it. A device's DMA memory (`dma.md`) is made
  for that: it is carved with the ranges, in none of them, and belongs to the device for the life of the
  system. A device given any other block may still write to it. That block is in the range of the driver, or
  of the creator that lent it, and never
  another task's. The next life of the driver finds the device still writing, and any block it reserves may
  lie where the device writes: it stops the device before its first reservation, or a clear is overwritten.
  A creator that lent the block and starts again is exposed too. Its new blocks may lie there, it holds no
  window to stop the device with, and the writes end only once the driver is back and has stopped it.

The composer places the same ranges, and refuses with the figures a composition whose `ram_bytes` or `dma`
pass the arena (`supply.ram-bytes`, `supply.dma`) or leave its stacks no room (`supply.arena`); the link
repeats them against the image's real static footprint. A translating board sets aside the devices' DMA memory
alone: a task's blocks are frames of its own space and go with it. A device a dead driver left writing to one
of those then writes to whatever task holds the frame next, so a driver gives its device the memory
`kos_dma_get` answers and no other.

- **A typed handle table per task, not global ids or fds.** A global object id every thread can name
  is ambient authority -- the opposite of the isolation pillar. Each `Task` holds a `CapTable`:
  a row of pointers to fixed-size `CapEntry` chunks, reserved from one static slab when the task is
  CREATED -- every chunk or the create fails, and `cap_install` never allocates. The table does not
  grow. The slab is the sum of every task's slots. Do not recompute the `.bss` cost: the composer's
  widths and the slab size it emits are the authority (`tools/compose/kickos_compose/supply.py`). A `CapEntry` is
  16 bytes and **fully spent**: the global object handle and the whole 32-bit generation of the
  pool slot it names, checked on every lookup (`cap_resolve_e`), `CapType`, the rights bits, the
  cap-gen, a `CAP_WATCH`'s declaration (`CapEntry::watch_decl`), and
  the 32-bit badge of an endpoint or a notification capability (`cap_badge_seat`).
  Even an empty slot's spare word is spoken for: a DEAD entry's `obj` holds the run's free-list
  links. That is why there is nowhere to put a parent link. Handles are **opaque** to
  userspace (never assume an array index). The table is a pure per-task naming+rights layer that
  WRAPs the unchanged global object pools (`slotpool.h`), it does not replace them: object
  liveness is a global property (the pool + its refcount), capability possession is per-task: every thread
  of a task reaches the same capabilities under the same handles, and a close by one is a close for
  all. Cost, stated honestly: per-task table RAM + a resolve indirection per syscall + refcount traffic -- an
  isolation trade, not a free win.
- **One resolve chokepoint (`cap_resolve_e`).** It validates index / liveness / type / rights
  (`(rights & need) == need`), then WRAPs to the object pool, which re-checks the object-gen. Its
  precondition is the resolve contract: **the caller holds `IrqLock`, and the resolved pointer is
  used under the SAME continuous lock** -- so a concurrent `handle_close` cannot free the object
  between resolve and use. Two independent generations guard it: the table slot's **cap-gen**
  (use-after-close, `uint16_t`) plus global **object-gen** (use-after-destroy), the pool slot's
  32-bit generation, of which a handle carries the low 16 bits.
- **Rights are four bits, each enforced at a real site (no dead field):** `CAP_WAIT` (endpoint
  receive, notification wait, a line's attach to a notification, IRQ ack, discard and bind), `CAP_SIGNAL` (endpoint send, notification signal, IRQ raise),
  `CAP_TRANSFER` (may be delegated), `CAP_HANDOUT` (endpoint only: a delegation or a console
  publish may seat WAIT from it although it holds none, and a badge mint needs it).
  Memory R/W/X is NOT a cap right --
  it lives in the MPU region descriptor and is enforced by hardware; duplicating it in the cap
  would be the forbidden checked-twice field.
- **Lifecycle: refcounted destroy-on-last-close.** `endpoint_create` allocates the object (refs = 1)
  and returns a full-rights (`CAP_RIGHTS_ALL`, all four) cap handle into the creator's table.
  `KOS_SYS_HANDLE_CLOSE(cap)` (type-agnostic) drops the task's handle:
  bump the slot cap-gen, empty the entry, `refs--`; the object frees only at the LAST close
  (refs -> 0). A thread that ends closes nothing: what it opened stays open for its task, as a file
  does in a process. The last thread to leave closes what is left (`cap_teardown`, called from
  `exit_current`), a few slots at a time with interrupts let in between. A long-lived task whose
  workers forget a close loses a slot each time, and gets `-KOS_EMFILE` or `-KOS_EAGAIN` in the end.
  A close can meet a sibling that waits. The one that leaves no capability to receive on an endpoint
  wakes each receiver there with `-KOS_EBADF`, and the one that leaves nothing to serve it refuses its
  senders `-KOS_ECONNREFUSED`, so no waiter is left on an endpoint that goes. The one that leaves no
  capability to wait on a notification wakes each of its waiters with `-KOS_EBADF`. No other wait ends:
  a wait for a reply does not need the endpoint. The entry is emptied before any of them is woken, and the switch is the close's last act.
- **Well-known reserved cap indices (`system/include/kickos/sys/cap_index.h`).** Indices
  `[0 .. KICKOS_CAP_FIRST_DYNAMIC)` (today `[0..1)`) are reserved well-known slots: index 0 =
  `KOS_CAP_STDOUT` (the standard output, send-only: the task's own where its create gave one, else the
  system's; [console.md](console.md), "A task's own standard output"). A service is reached by
  path, never by a well-known index. Axis-3 authority is deliberately **not** one of them: the
  authority word names no pool object, holds no refcount and bumps no generation, so it lives in
  the task record as `Task::authority` (one 32-bit word) and costs no index on any board. A check
  reads it without the lock: it is written before the task's first thread runs, and only cleared
  after, so a call that began before a sibling gave up a bit may still use it.
  `KOS_CAP_AUTHORITY` survives as a **pseudo-handle** -- `0x7FFFFFFF`, whose index field is the
  all-ones value the codec's capacity rule keeps out of every table, pinned by a `cap.h`
  static_assert -- so `kos_cap_narrow` still has a name for the word without the word owning a
  slot. **The authority width is 32 bits**, and ten bits are defined. An
  **own-create** (endpoint or notification create) takes the head of the run's free list in O(1)
  (`cap_install` -> `cap_run_peek_free`) and **allocates nothing**, refusing `-KOS_EMFILE` when the
  table is full. It can **never alias a reserved slot**, and not because of a scan floor: the
  reserved plane is simply never THREADED ONTO the list -- `cap_run_free_build` starts at
  `KICKOS_CAP_FIRST_DYNAMIC`, and nothing ever fills a slot below it --
  so no pop can hand back a well-known index. A release goes to the list **tail**, never the head,
  so with `F` free slots each slot's cap-gen advances once per `F` mints instead of one counter
  taking every mint. No table holds the standard output: `cap_lookup` answers `KOS_CAP_STDOUT` with one entry
  of the kernel's, the same for every thread, and with nothing for a member of the console's own task.
  Userspace only *names* a reserved slot by these constants -- it never chooses the index. The
  range is not frozen, but either direction is an ABI break: renumber **downward** only for a
  slot nothing seats -- every table gains it as a dynamic slot; **append**
  by raising `KICKOS_CAP_FIRST_DYNAMIC`, which may widen every default table and takes a dynamic
  slot from each stated one -- so weigh it
  first against putting the state in the task record, as the authority word does. A static_assert in
  `kernel/include/kickos/pool_storage.h` keeps the init's table above the reserved range, one in
  `kernel/syscall/syscall_thread.cc` pins `KOS_CAP_FIRST_DYNAMIC == 1` (an append lifts it), and
  `abi.h` defines the default delegation index as `KOS_CAP_FIRST_DYNAMIC`.
- **Where a grant lands (every in-tree app that builds a grant list depends on it):** only a task's
  create delegates. A new thread is handed nothing: it reaches what its task holds, and its creator
  passes it the numbers, in its argument or in a variable. A fresh
  table has cap-gen 0 in every dynamic slot, so
  on a fresh table `handle == index`; delegation places delegated cap `i` at the new task's index
  `KOS_SPAWN_DELEGATED_CAP0 + i` (`KICKOS_CAP_FIRST_DYNAMIC + i`, today `i + 1`, so a default grant
  list fills the first dynamic slots and the task's own-creates follow it). `KOS_CAP_STDOUT` answers while a console is published, in a thread
  created before that as in a later one (`console.md`). Before any publish, and once the published console is gone
  for good, it names nothing, and output goes to the kernel console through `kos_kconsole_write`. A plain app
  needs no manifest.
  Delegation rides
  `kos_task_params.caps` (each entry `(source_cap, rights_mask)`),
  requires the source cap carry `CAP_TRANSFER`, and NARROWS rights subset-only (`copy.rights =
  source.rights & mask`; a mask adding a bit the source lacks is rejected, never widened); the
  WHOLE list is validated before the entry thread's slot is claimed (no half-populated table, no
  dangling ref bumps). An endpoint's HANDOUT is the one right that lets a delegation seat WAIT the source
  lacks, so a publish seating WAIT on its HANDOUT-only publisher amplifies nothing:
  that holder could already seat WAIT in any task it creates.
- **Resolution is cold-path.** A handle is bound to its target at arm time; an ISR **never**
  resolves a cap -- `irq_claim` allocates the `IrqBinding` ONCE and hands `irq_event_isr` that
  binding's own address as its pre-bound argument, so the ISR reaches it with no lookup at all
  (an ISR would search the table of whatever task it interrupted, so `cap_resolve_e` from ISR context is
  meaningless). Capabilities are an arm-path concern only.
- **Authenticated grant ownership** is the memory-side twin: a task may grant/share only a
  block it reserved. Same problem as handles, applied to RAM instead of objects; designed
  together, and the reservation carries the owning task's generation for the same reason a
  handle does.
- **Low-barrier is a hard constraint.** A plain app never writes a capability manifest: its
  standard output is `KOS_CAP_STDOUT` while a console is published, whoever created it, and
  nothing is there before, nor once that console is gone for good -- `write`/`printf` reach the console service
  through it where it names one, and the kernel console through its syscall where it names nothing
  (`console.md`). Customization is opt-in
  delegation. Do not resurrect CapDL-manifest-to-boot friction -- the exact seL4 pain KickOS
  exists to avoid.

**Synchronization surface: one keyed word pair, not an object zoo.** The kernel exposes the
minimum that genuinely needs scheduler involvement: a **wait and a wake keyed on a word of user
memory** (`KOS_SYS_WORD_WAIT` / `KOS_SYS_WORD_WAKE`, `kernel/sync/sync.cc`), with no object,
capability or budget, the kernel keeping a record keyed on the word's physical address only while
a thread waits. The wake carries units it hands to the highest waiters and adds to the word only
where none is left, so the counting semaphore (`kos_sem_t`, `user/src/sem.cc`) is a word whose
uncontended wait and post never enter the kernel, and a contended post is one entry that hands its
unit over. A last waiter that times out or is cancelled leaves the word as it is, its waiters bit
included, so the next post enters the kernel once, finds no record and clears the bit.
A shared word trusts every thread that can write it: one that clears the waiters bit under a parked
waiter leaves the next posts in user mode, and that waiter waits for its deadline or a wake.
Everything richer is built in userspace on the same pair (condvar / event / once =
userspace state + a wake with no unit). A narrow-rights, one-way signal across domains is a
notification, which stays a kernel object. Admission test for any *new kernel* sync primitive: does it require kernel state or a
scheduler action userspace cannot safely perform? If not, it stays in userland. The
**priority-inheritance mutex** passes it only on contention: it is a word in user memory
(`kos_mutex_t`) holding its holder's lock id, taken and released by a user-mode compare-and-swap
with no kernel entry, and the kernel holds no object, capability or budget for it. The kernel is
entered only to wait or to hand over, since PI *is* a scheduler action (boost the holder to the
highest waiter's priority, restore on release), and keeps a record keyed on the word's physical
address only while a thread waits (`KOS_SYS_MUTEX_LOCK` / `KOS_SYS_MUTEX_UNLOCK`, `kernel/sync/sync.cc`).
It reads the owner from the word, resolves it to a live thread that could have written that
memory, and treats anything else as a dead holder; the contract is the invariants
`mutex-word-is-keyed-on-its-memory` and `mutex-owner-death-reaches-the-next-taker`. **ISR
asymmetry:** an ISR readies a thread by raising a notification; the word pair and the PI-mutex
lock/unlock are thread-context only (an ISR owns no thread identity), and no interrupt handler
writes a user word.

**What the mutex word reports, and to whom.** A holder's death reaches the next taker through the
id the dead holder left in the word, with no robust list. The id carries the low 23 bits of its
slot's 32-bit generation on every system, the slot taking 8 bits for the thread-slot ceiling of
254 (`kernel/include/kickos/lock_id.h`), and `ThreadPool::alloc` reclaims the slot that exited
last first, so a word left untaken after its holder died names a live owner again once a later
occupant of the same slot reaches the same truncated generation: 2^23 reuses of one slot, about
2.3 hours for a loop that spawns and joins 1,000 threads a second. Waiters then park behind that thread and boost it, the libc locks, which
have no timeout, hang their later callers, and that thread's own libc take sees itself as the holder
and runs on the dead holder's depth. On a flat board, which enforces nothing, any task can write a
word naming a live thread of another task. A lock of that word boosts the named thread to the
waiter's priority, possibly above its own task's ceiling, for as long as the waiter waits; a forger
that also holds a lock the named thread then takes closes a false cycle, so that take answers
`-KOS_EDEADLK`, which the libc locks turn into a trap; and a try of the word tells the forger
whether the thread lives (`-KOS_EBUSY`) or not (`-KOS_EOWNERDEAD`).

**What `std::mutex` and `kos::Mutex` do with a dead holder's mutex.** They share one take
(`kickos_mutex_lock`). It gives the mutex back unrepaired (`KOS_SYS_MUTEX_UNLOCK` with `dead`): the
next waiter is handed it with `-KOS_EOWNERDEAD` and does the same, and the last leaves an id whose slot
field is 0, which no thread has, so this mark never reads as live. `lock()` throws
`std::errc::owner_dead`, a try answers false, and `kos_mutex_lock` on `native()` or `native_handle()`
takes it to repair. `std::condition_variable`'s wait calls `std::terminate` when it is refused or
cannot return with the mutex held: the standard asks for the mutex held or for that, and `wait` has no
answer to give. The C library's own locks and the thread registry in `user/src/gthr.cc` end the task
instead, since no program can repair them. A mutex the C++ library keeps for itself stays refused.

While a dying holder's window unmaps run, its words stay held at the inherited priority: a
waiter waits for those passes, and the dying thread keeps its boost until the hand-over
(`invariants.md`, `mutex-owner-death-reaches-the-next-taker`). That is accepted, the ownership
of a shared word being shared.

**Syscall-argument validation (the soundness floor).** Enforcement is only sound if the kernel
never trusts a user pointer: copy-in user structs via a checked read, bound-check writable
out-pointers and buffers against the caller's granted regions, and copy user strings into
fixed kernel buffers rather than aliasing (a fault reporter that `%s`-prints an aliased user
pointer is an info-leak oracle). Handles then resolve at that already-checked boundary. This
closes the confused-deputy path a whole-arena syscall raise would leave open.

**Console device handover.** The kernel owns the buffered debug console at boot, on the UART the
board file names (a composition reaches it as `/raw/console`). Because two
drivers cannot share one peripheral, an ownership axis `g_console_state`
(KERNEL_OWNED / HANDING_OFF / USER_OWNED / RECLAIMED / PANICKED) gates `console_emit` ahead of its buffered-vs-sync
decision: in USER_OWNED the kernel touches the device on no path (RTT still carries kernel
output). From the publish on, a user write to the kernel console is refused (`-KOS_EBUSY`), until the
kernel has the device back from a dead driver or the hand-over is undone. Any thread may then write there, up to
the next publish, and standard output goes back there once nobody can start another driver. The driver's creator
hands the console over by its own call, `kos_console_publish`, gated on `AUTH_CONSOLE`, and then
creates the driver: the call **relinquishes** the buffered
path via `console_tx_deinit` (flush, disable the TX interrupt, detach/NVIC-mask, disarm), takes a
kernel ref on the userspace driver's stdout endpoint, and drains the chip writers already counted
(`g_chip_writers`, the publisher parked on the console until the last one's leave wakes it). The
start of the driver's task then stores USER_OWNED, before its entry thread can run. A refused
create of the driver, or the end of the publisher's task before a create, undoes the publish, and the console
is what it was before it, for users too. The publisher names the endpoint through a capability
holding HANDOUT, and the publish seats WAIT on it when it is missing, so the init creates a
restarted console driver again and repeats the first handover (see [console.md](console.md),
"Capability handover"). The **field panic path reclaims** the UART:
`kpanic_enter` calls `arch_console_reclaim` and flips to PANICKED, and `kickos_isr_fault`
funnels through `kpanic_enter` so a terminal fault in the driver still reclaims and polled-prints.
The diagnostic LED the board file names is the 1-bit last resort: a task may hold its pin like any
GPIO, and the kernel takes the pin back (on an ESP32-C6 board whose LED is RMT-driven, the RMT
too) only at the terminal panic, to blink it. A chip `arch_console_reclaim` body
force-retakes the peripheral and rewrites every in-window register to a known baud/state, since
userspace config is untrusted; every chip has one except `an505`, `imx8mp`, `mps2`, `nrf51`,
`q35`, `sam3x8e` and the three `virt_*` machines (the live set is
`grep -rn "^void arch_console_reclaim(void)" arch/*/chip`; the
`arch/arm/chip/xmc4800/usic_uart.cc` one is silicon-witnessed), and those take the seam default
(`arch/seam_defaults.cmake`), whose body does nothing, so on them the reclaim is wiring
with nothing behind it (see [console.md](console.md)). Routing userspace output through a kernel syscall to "share" the device is
rejected -- an ambient-authority console service contradicts the microkernel split.

**Service publication.** A published userspace driver = **endpoint capability (control) +
shared-memory grant (data)**. How a client finds and may invoke a server across domains: (1)
**naming/discovery** -- static-first, the root task distributes endpoint caps per a boot manifest
(a dynamic name server is an optional later layer); (2) **capability delegation** -- IPC that
carries a capability hands the client its endpoint cap; (3) **badged endpoints** -- a distinctly
badged cap per client lets the server authenticate callers without a separate identity path (the
object-side twin of authenticated grant ownership): `kos_endpoint_badge` mints it, every message
delivers it in `kos_recv.badge`, and the init mints the badges a composition declares
([ipc-call-reply.md](ipc-call-reply.md), *The sender's badge*); (4) an **interface convention** -- message
structs or a tiny IDL.

---

## Verification

**Sim (automated, CI -- `cmake --preset sim && ctest`):**

- Two-thread FIFO ordering; higher-priority thread preempts on ready.
- A word wake (thread-ctx) and a notification raise (IRQ-ctx) trigger a switch **with the tick disabled**.
- RR round-robins equal-priority threads only when enabled.
- `sleep`/timed-wait ordering via the tickless timer queue.
- User-thread SVC roundtrip returns correct results.
- MPU violation caught and reported (via `mprotect`/`SIGSEGV`).
- **Dependency inversion**: an out-of-tree app builds against the exported KickOS sim package
  (`find_package` + plain `add_executable` linked to `KickOS::kernel` and
  `KickOS::system_default`), runs, and ends with its `main`'s status.

**Silicon (bench steps):**

- **Privilege boundary** -- flash; UART output matches the sim.
- **Enforcement** -- the MPU regions of a thread's task and stack are loaded on every switch-in, and a wild
  cross-domain user write **traps**: MemManage on the ARM PMSA parts (XMC4800, i.MX RT1062,
  RP2040 v6-M, RP2350 v8-M), a SYSMPU-reported bus fault on K64F, the access exception via
  MPESTS/MPDEA on RX72M, and `mcause=7` under PMP on ESP32-C6. Proving the *negative* is the
  point: `mpu_fault` is a dedicated binary whose deliberate cross-domain store must NOT
  complete, because "the MPU is on" is not "the MPU protects" (Book ch.7.4), and
  `tests/integration/check_mpu_fault.sh` judges its capture.

**A stub is a weaker environment than the real thing.** An arm that will one day face the real
participant is NOT validated by passing against a stub, a fake, a loopback or a body. The weaker
environment does less: it generates no traffic of its own, holds no state between calls, never
blocks, and never becomes unavailable partway through. So an arm that would break against the
real thing is SOUND against the stub and STAYS sound for exactly as long as the real thing does
not exist, which makes its green run a statement about the environment rather than about the
claim. Two ways this is paid: an arm whose environment is about to be replaced is re-run against
the replacement before it is believed, and an arm held because its environment does not exist
yet is a debt rather than a pass. This holds for every arm whose counterpart is stubbed, forged,
looped back or simulated: a forged publication, a host seam standing in for a backend and a
loopback console are the same shape as an AMP peer.

Per-chip evidence is in `boards.md`, and so is which of this CI checks on each push and
which stays a bench step ("CI coverage & cross toolchains").

---

## Sim end-goal (forward-looking -- not built yet, but constrains the sim design now)

The eventual purpose of the sim is to run a **KickCAT EtherCAT slave** (`../KickCAT`) against a
software-emulated ESC as an in-repo example -- full-software EtherCAT testing. The north star is
one slave app running on KickOS/K64F (a real SPI ESC) *and* on KickOS/sim (the emulated one).

What a slave needs from the OS is modest: a single-threaded event loop, an optional
timer/condvar, and the ESC's read/write pair. An emulated ESC is pure software, so an in-sim
slave needs no hardware bridge; the out-of-scope integration is a KickOS backend for KickCAT's
OS-abstraction layer.

Hosting shape: one process per slave, each a simulated board (`KICKOS_SIM_INSTANCES`), and the bus
between them through shared memory (`../design-m5-kickcat-reality-check.md`, section 5; planned for
M12, not built).
