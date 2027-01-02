<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# KickOS porting guide

This is the practical companion to `architecture.md`: how a new target implements
the `arch.h` seam. It also records the **M1 ARMv7-M spike** -- the design and
feasibility conclusion for the one mechanism the roadmap flagged as make-or-break.

The porting seam is `arch/include/kickos/arch/arch.h` (authoritative). A target
provides two halves:

- an **arch** backend (`arch/<arch>/`, e.g. `arch/arm/armv7m/`) -- the ISA-generic
  machinery: context switch, syscall trap, critical section, core timer/clock, NVIC;
- a **chip** backend (`arch/arm/chip/<chip>/`) -- the hardware edges: reset/startup
  + vector table, clock tree, UART console, `arch_init`/`arch_shutdown`, the
  linker script (which defines the user-RAM region `__kickos_ram_start/_end`), and
  `SystemCoreClock` (defined in the chip C, not the linker script). Optionally a
  chip may override `arch_diag_led_init`/`arch_diag_led_set` (the diagnostic LED), driving the
  LED they are handed: one of the board file's `leds`, which the image's composition names (`panic_led`) or, when it
  names none, the `diagnostic: true` one (`<kickos/panic_led.h>`). The kernel drives that LED only for the
  terminal panic's blink in `kfault_terminate`. Until then the pin is a task's GPIO like any
  other (ruled 2026-11-25). So the init runs on the panic path with interrupts masked and no
  lock. It re-asserts the pin's clock gate, mux and direction, and writes only that pin's bits:
  per-pin set/clear registers where the chip has them, a read-modify-write only where the chip
  has none and one core. The chip file's `c: { led: [...] }` lists the kinds (`level`,
  `addressable`) its code drives, none when absent, and `led_cluster` the one cluster that has the
  code where not every one does. The ESP32-C6 drives an `addressable` LED through its RMT, a
  device that is grantable too. The kernel takes it back at the blink only in an image whose
  panic LED is addressable (ruled 2026-11-25): it resets the whole block, which ends every
  channel's transmission, then drives channel 0. For a plain level LED, or none, the
  kernel never touches the RMT.
  Both seams have no-op fallbacks, rows of `arch/seam_defaults.cmake`, so a board with no known
  LED just leaves them out.

  **What the blink does not take back.** It rewrites the pin's configuration, not its bank. A
  task, or another AMP node, holding the pin's GPIO bank on a core the blink did not stop can
  drive the pin during the blink. The console reclaim re-inits only the UART's registers: where a
  task holds the console's pins, which its composition must name, and routed them elsewhere, the
  reclaim leaves the pads so and the panic text does not reach the wire.

`arch/<family>/common/` is not a third layer. It holds what several backends of ONE ISA family
share and would otherwise copy (`arch/arm64/common/`: the GIC backends, the architected-timer and
semihosting seams, the VMSA constants its startup assembly reads), and those translation units go
into the ARCH archive answering the same `arch.h`. Two things differ from a chip directory. It is
NOT globbed, so a file added there needs an explicit entry in the arch source list
(`arch/CMakeLists.txt`). And a backend that answers a seam here shares an archive with that seam's
fallback, where the first member that defines the symbol is the one the link takes:
`arch/CMakeLists.txt` lists the fallbacks last.

No KickOS seam is a weak symbol. An optional seam's fallback body lives ALONE in a
translation unit named `<symbol>_default.cc` that defines EXACTLY ONE global symbol (a
one-definition body is a row of `arch/seam_defaults.cmake`, written to that file at configure
time). A chip's own definition may sit in any member of its archive, which the link takes whole.
The rule is stated in `arch/CMakeLists.txt` ("Seam fallbacks: the lone-TU rule") and detailed under
*Privileged register write* below.

### The panic reporter runs on a stack of its own (`kickos_panic_stack_enter`)

`kpanic`, `kpanic_refuse_unlocked` and `kpanic_refuse_unlocked_hex` do not print on the stack
they were called from. They call
`kickos_panic_stack_enter(msg, file, line, top)` with `top` in this core's slice of the reporter
array, and every backend implements that entry in ITS OWN `switch.S`. The body owes four things,
in order: mask interrupts; move the stack pointer FROM THE FOURTH ARGUMENT REGISTER; leave
arguments one to three alone; branch, never call, into `kickos_panic_report`.

**EVERYTHING TRAVELS IN REGISTERS AND NOTHING IN `.bss`**, and that is correctness rather than
taste. The array is per core, so two cores of a shared kernel panicking together must each carry
their own seat and their own message: a shared word holding either would let the second core's
write decide where the first one lands.

**IT IS A MANDATORY SEAM, with no `_default.cc` fallback**, so an unported backend fails to
link. That is deliberate: the red-zone figures every arch enforces no longer reserve for the
PANIC console tail, and a backend that silently kept the old reporter would spend a descent
nothing reserves for. The FAULT reporter is a different chain and is not on this seam: it runs
in thread context on the dying thread's own block and is what the gate's `EXITK` (and `EXIT`)
class still measures, which is why its line array is bounded by `KDIAG_FAULT_LINE_MAX` rather
than by the 256 bytes an ordinary `kprintf` gets. `ARCH_SIM` is the one backend that does not switch, and `KICKOS_PANIC_STACK_SIZE`
is 0 there to say so; on every other arch a zero there is refused by
`tests/static/check_trap_redzone.sh`.

**Why a `.S` body and not `__attribute__((naked))`.** A function cannot move its own stack
pointer and then continue in C, so the move has to end in a branch; and the callgraph walk that
measures every red zone stops at a body no `.ci` file describes, which is what takes the
console out of those figures. Assembly gives both. It also dodges the Xtensa windowed ABI,
where a callee that skips `entry` cannot write the stack pointer its callee will see, which is
why the lx6 body is the one that opens a 32-byte frame on the stack it is leaving.

**What checks the body, and what does not.** `check_trap_redzone.sh` reads the callgraph, so it
cannot see whether a body moved the stack pointer at all: a shim that branches without moving
passes every figure while the reporter runs on the caller's stack.
The move is read back on the run instead: the reporter prints `PANIC STACK NOT SEATED` when its
frame is off its core's panic stack, and the qemu `panicgate` cases refuse that line on armv7m,
armv6m, rv32imac, rv64imac, armv8a and x86_64. On rxv3 and lx6 a capture of `panicgate` shows it.
No run reads the mask: `kpanic_enter` masks again before the reporter can tell.

`KICKOS_PANIC_STACK_SIZE` is a Kconfig default per arch: the next multiple of 64 strictly above
the gate's PANIC class reading. A new arch owes that reading before its figure means anything,
so take the class's printed depth on a real board rather than copying another arch's number.

### Chip-family units (two chips, one body)

Two chips of one vendor family may share a translation unit. It sits in a family directory
beside the chip directories, named for exactly the parts it covers
(`arch/arm/chip/rp2xxx/`, shared by `rp2040` and `rp2350`), and each chip opts in
by naming it in its chip file, `family: { dir: <dir>, sources: [<files>] }`, each path below
`arch/`.

Three rules make it safe:

- **It is compiled into the CHIP archive, once per chip, never into an archive of its own.**
  A chip linker script selects `.data`/`.bss` by `archive:member`, so a new archive falls
  through to the `.appdata`/`.appbss` catch-all and lands writable by every unprivileged
  thread, which is what `tests/static/check_appdata_no_kernel.sh` exists to catch.
- **A chip's contribution is a compile-time constant or an inline accessor in its own
  `family_map.h`, never a callback.** The family unit is compiled per chip with that header
  visible, so a shared body folds to the code the chip's own unit emitted before. A function
  pointer would instead add a call frame on paths the red-zone gate measures, and on armv7m
  the EXIT class has no margin at all.
- **A body is family-generic when the family's silicon determines it and only per-part
  constants vary** (the RCC/FLASH/TIM/USART contract). It stays chip-local when the parts
  differ in kind (the GPIO configuration model, which timers exist, which pins the board
  owns), when the fact is per-part rather than per-family, or when the build names the file
  by path (`kickos_split_image_tu` is applied to `chip_<chip>.cc`, so `Reset_Handler` stays
  there).

What moves out of a chip unit owes two record updates: `tests/static/trap_redzone_indirect.txt`
names a file-scoped callee as `<basename>:<name>`, and a markdown citation into the chip file
carries a path.

### Fault-reporter contract (panic must survive console handover)

A chip's fault/exception reporter MUST, before ANY console output: call
`kpanic_enter()` first, and emit only via `kprintf`/`console_emit` -- NEVER
`arch_console_write_sync` directly. Both are load-bearing once a board enables
console *device handover* (a userspace driver takes the UART): `kpanic_enter`'s
reclaim branch re-seizes + re-inits the relinquished UART (`arch_console_reclaim`),
and `console_emit` honors `ConsoleState` (drops the chip path while USER_OWNED,
routes to the polled writer once RECLAIMED). A reporter that prints before
`kpanic_enter`, or pokes the sync writer directly, would emit to a relinquished
(possibly dead) UART and SILENTLY lose the panic banner -- the worst failure mode
in the system. All six current fault reporters satisfy this; a new arch port must
too. Additionally, before a board turns on handover it must supply a real
`arch_console_reclaim` body (the generic fallback in
`arch/seam_defaults.cmake` is a no-op -- a silent
reclaim failure otherwise). Every chip in the tree has one except `an505`, `imx8mp`, `mps2`,
`nrf51`, `q35`, `sam3x8e` and `virt_rv32`;
the current set is whatever
`grep -rn "^void arch_console_reclaim(void)" arch/` reports, minus the declaration in
`arch/include/kickos/arch/arch.h`.

`kpanic_enter()` prints `=== FATAL ===`, the one line by which a test script knows that the system
died (`tests/lib/panic.ere`). A reporter that runs with no kernel, as x86_64's raw one can, prints
`KDIAG_FATAL` itself. A boot refused before the kernel's code runs prints its own message without
the line: the startup assembly of the RV64 chips and of `virt_arm64`, and x86_64's processor check.

A terminal fault report calls `kickos_fault_report_begin()` before it prints. A fault inside the
report re-enters the handler, and the guard sends that second arrival on the same core to
`kfault_terminate` instead of a second report. **On ARMv6-M the guard cannot act:** the core has
only HardFault, and a fault inside the HardFault handler locks the core up. That is
architectural, and no software recovers from it.

**Reclaim depth is a full in-window REWRITE, not a re-run of `*_init`.** A body must drive
EVERY writable register inside the driver's granted window to a known polled-ready value,
including the ones `*_init` never writes because it relies on their reset defaults -- which is
exactly the set a buggy or hostile driver reaches, and therefore the true silent-loss source.
On `mk64f` those are `MODEM.TXCTSE` (a bounded polled writer waits forever on an absent CTS
and drops every byte), `C3.TXINV`, `C5` (the peripheral DMA request enables), `S2`, `IR`,
`C7816` and the FIFO pair; on `xmc4800` it is `KSCFG.MODEN` (a gated channel clock); on `esp32` they
are `FLOW_CONF.FORCE_XOFF` and the FIFO sizes in `MEM_CONF`. Write the
body as straight-line ABSOLUTE stores with no read-modify-write: the reclaim is re-entrant from
a nested fault, absolute writes are safe to repeat and an RMW on a garbled value is not
(`arch/arm/chip/mk64f/chip_mk64f.cc`, `arch/arm/chip/xmc4800/usic_uart.cc`). A body MAY trust
everything OUTSIDE the window -- pin mux, SCU/SIM clock gates, the clock tree -- because the
MMIO grant is exact-window and those live in privileged-only peripherals the driver could never
reach. The idempotence is load-bearing rather than incidental: the panic gate is
`state != RECLAIMED`, so the body runs on devices no driver ever touched
(`invariants.md`, `panic-console-probe-independent`).

**A board's `KICKOS_DIAG_LINE_MAX` bounds the console's masked work on a held record.** The ring
is derived from it, and a thread-fault record held for a published console's driver is committed
under IrqLock in at most L + 6 passes over that ring, L the record's lines, while a held line
walks it at most once per open record, plus three (`console.md`, "A fault record while a driver owns the
console"). No task can grow either figure: a board that needs a shorter masked span lowers the
line bound.

**Decode BOTH fault banks, and print the address.** An ungranted device access does not
reliably surface as the MPU's own fault: on some Cortex-M a peripheral-bridge error response
arrives as a **BusFault** rather than MemManage, and on SYSMPU it arrives as an imprecise bus
error with the MPU's own registers carrying the real story. A port's reporter must therefore
decode both and name the faulting address. The shared ARMv7-M reporter is the worked example
(`arch/arm/armv7m/arch_armv7m.cc`, `kickos_armv7m_fault_report`): a set MMFSR byte
(`CFSR[7:0]`) selects the `MPU FAULT` label, `MMFAR` is printed only when `MMARVALID`
(`CFSR` bit 7) is set and `BFAR` only when `BFARVALID` (bit 15) is set -- both hold stale
contents otherwise -- `BFSR.IMPRECISERR` (bit 10) is called out so a reader does not read the
stacked PC as the culprit, and then the `arch_fault_report_extra()` chip hook runs. That hook
is where a bus-side unit reports: `mk64f` reads SYSMPU `CESR`, decodes the per-slave-port
`SPERR` nibble, and says so explicitly when NO protection error is latched -- which is the tell
for a peripheral-bridge fault rather than an MPU one. A thread's fault is not a panic and runs
no reporter, so the kill path asks `arch_fault_chip_addr()` instead: it hands the thread's fault
record the latched address where neither `MMFAR` nor `BFAR` is valid, and clears the latch
whatever the core recorded, since a latch left set labels the next thread's fault. An
instruction-fetch fault (`IBUSERR`, as `IACCVIOL`) carries no latched address: its stacked PC names it.

### Fault-isolation contract (a faulting thread takes its task and nothing beyond)

**The rule.** A fault taken in unprivileged thread context, in a thread that is not already
dying, kills that thread and its TASK; every other fault panics exactly as before. The scope
is the task because siblings share the address space the faulting thread was writing, and a
plain spawn is a thread of the caller's task. A backend implements no part of that scoping: it
decides only WHETHER the fault is a thread's own, and `sched::exit_current` draws the rest. The
core half is `kernel/init/fault.cc`: a backend's fault handler calls
`kickos_fault_kill_thread(frame)` BEFORE it starts its dump and simply RETURNS when that
answers true, and the exception return then lands in `kickos_thread_fault_exit`. The
reasoning is in archived `M4_fault_isolation_record.md` (sections 3 and 4).

**The two seams**, both declared in `arch/include/kickos/arch/arch.h`, both optional. Their
fallback bodies (in `arch/seam_defaults.cmake`) decline and do nothing, so a backend
that has not been ported keeps today's panic path with no edit at all.

- `bool arch_fault_is_user_thread(void* frame)` answers whether the CPU was **unprivileged**
  and in **thread context** at fault time. The thread's identity is NOT the answer, and
  neither is `ctx.resting_npriv`: syscall dispatch runs PRIVILEGED on a stack the calling
  thread itself owns -- its own kernel block where `KICKOS_KERNEL_STACKS` is 1, its own
  thread stack where it is 0 (`invariants.md`, `syscall-in-priv-thread-context`) -- so a
  fault there is a kernel bug in code the thread merely called and it must still panic.
  armv7m and armv6m read
  `CONTROL.nPRIV` (exception entry does not modify `CONTROL`, so the read gives the privilege
  at fault time), and thread mode on the PSP is the reporter's `EXC_RETURN` test, never the
  stacked IPSR, which a task-mate can write; rv32imac reads `mstatus.MPP`,
  the privilege before the trap, out of a CSR; the sim has no ring and reads its own
  `raised` / `isr_depth` pair, which carries the same fact.
- `void arch_fault_redirect_to_exit(void* frame)` rewrites the resume context so the
  exception return lands in `kickos_thread_fault_exit`, privileged, in thread mode, on the
  faulting thread's own stack, and hands the fault facts to `kickos_fault_record`. It is
  called ONLY after the predicate returned true. The thread is dying, so its register values
  need not be preserved and the stub takes no arguments. Concretely: ARM never reuses the
  frame the fault left. It builds a basic frame whole at the top of the thread's kernel block
  (`arch/arm/common/fault_resume.h`): zeroed registers, the stub's PC, and an xPSR with the T
  bit alone, so no IPSR, IT/ICI or realign bit survives. It then clears `CONTROL.nPRIV`, which
  exception return does not restore. Where the frame test refuses the fault's frame (a wild or
  overflowed SP), the kill still runs on register state and records no PC. RISC-V writes `mepc`
  and sets `mstatus.MPP` to M. A backend whose fault-status registers are sticky and
  write-1-to-clear must also clear them here: unlike the panic path this fault is not the
  last, so a bit left set mislabels the NEXT thread's fault with this one's status.

**A thread's fault taken over a handler's entry (armv7m).** A store's error can come back as an
imprecise BusFault with no fixed place relative to the store (ARMv7-M ARM B1.5; every Cortex-M7
store faults this way, TRM 5.3), so it can land after a later exception has started, where
`EXC_RETURN` names handler mode and the rule above would panic. Every exception below the
faults' priority therefore starts with `dsb`, which completes the thread's stores before the
handler runs anything else: `SVC_Handler` and `PendSV_Handler` inline, and every other vector
from SVCall on through `KICKOS_VECTOR(<handler>)` in the chip's `startup.S`, which names the
`<handler>_dsb` stub `KICKOS_ENTRY_STUB <handler>` emits (`arch/arm/common/core_vectors.inc`). A
new vector names its handler the same way, and `check_trap_redzone.sh` refuses a table entry
from SVCall on that does not start with the barrier. The reporter then asks
`armv7m_entry_fault_is_threads`: an IMPRECISERR and no other status, `CONTROL.nPRIV` set, the
preempted handler's stacked `EXC_RETURN` naming Secure thread mode on the PSP, and its stacked
PC on the barrier at its vector. Such a fault is recorded against the running thread
(`taken at exception N's entry` in its record) and its kill is deferred
(`kickos_fault_defer_kill`): the handler resumes and finishes, PendSV is pended, and once
`PendSV_Handler` has saved the thread's context it fires the claim
(`kickos_thread_claim_deferred`), whose exit (`kickos_thread_slay_exit`) is the fault exit. An SVCall preempted this
way never dispatches: its fastpath refuses on `PENDSVSET` and its slow path's trampoline takes
the pended PendSV before `syscall_dispatch`. The limit: no barrier sits before an exception
return, so a kernel handler's own imprecise store fault that lands at a tail-chained handler's
entry barrier passes the same test and is blamed on the interrupted user thread. KickOS does not
guard against its own bugs there.

**The handler MUST NOT PRINT.** Printing from a fault handler forces `kpanic_enter`, which
masks interrupts and reclaims the console permanently (the contract above, and
`invariants.md`, `panic-console-probe-independent`), and a system that is meant to survive
this fault cannot pay that. The facts go to `kickos_fault_record` and are printed later by
`kickos_thread_fault_exit`, in thread context, through the ordinary `kprintf` path. That is
why the kill test sits ahead of the first output AND ahead of `kpanic_enter` in
`kickos_armv7m_fault_report` and `kickos_rv_fault_report`.

**Proving the frame is trustworthy.** A port must know which of its fault facts it may
believe before it reads them, and this is the part that is easy to get wrong.

- A fact read from a REGISTER (privilege, cause, fault-status, fault-address) is always
  valid: nothing the thread did to its stack can forge it.
- A frame that lives in MEMORY on the faulting thread's stack must be gated by
  `kickos_fault_frame_trusted(frame, bytes)` BEFORE a single word of it is read. A wild SP
  hands the handler a frame the thread never legitimately produced; the test is that the
  whole frame lies inside the running thread's own recorded stack, and it fails closed on no
  current thread, on idle, and on a thread with no recorded stack.
- On a STACK OVERFLOW the abort happens during HARDWARE STACKING: the stacking decrements SP
  before the writes, so on an abort the frame pointer names memory that was never written.
  armv7m therefore ALSO refuses the frame on the CFSR stacking-error bits MSTKERR/MUNSTKERR
  (bits 4/3) and STKERR/UNSTKERR (bits 12/11), mask `0x1818`, read out of the register before
  the frame is touched. `MLSPERR` and `LSPERR` are deliberately EXCLUDED: lazy FP preservation
  leaves the integer frame valid. On ARM a refused frame still stops only its task: the kill
  rests on registers alone and records no PC (`fault-frame-untrusted-until-proved`). The
  ARMv6-M limit is the hardware's: a fault while the HardFault handler itself runs is a LOCKUP,
  which no software recovers from.
- The two tests do NOT subsume each other and a port needs both wherever both apply. The
  CFSR bits catch a stacking abort whose SP was still in range; the bounds test catches a
  frame the hardware wrote in full at an SP the thread had no business holding, which sets no
  CFSR bit at all. A core with no fault-status register (v6-M) has only the bounds test.
  The panic reporter, which only prints, asks the narrower question of whether the read
  itself can fault again (`invariants.md`, `fault-frame-untrusted-until-proved`).
  rv32imac has no stacking abort to detect (its trap prologue is software and runs M-mode,
  which bypasses the unlocked PMP entries), so on that backend an overflowed thread's frame
  is written SUCCESSFULLY below its own stack and nothing on the fault path would say so.
- **THE FAULT-PATH TESTS ARE THE SECOND LINE, NEVER THE FIRST, AND A PORT THAT STOPS HERE
  SHIPS A PRIVILEGE ESCALATION.** Everything above runs AFTER a write has landed, and only
  when the trap was a fault. A software prologue also stores on the ecall and interrupt
  paths, where nothing faults and none of these tests run. So a port whose prologue is
  software owes an ENTRY-path check, before its first store, and it owes three things the
  fault-path tests do not:
    1. the interrupted stack pointer must be in the running thread's stack AND aligned;
    2. the check must be an EXTENT in the direction the frame grows, not a pointer test.
       `sp == stack_lo` passes a range test and then puts the whole frame outside the grant,
       and a bump allocator with no padding puts a NEIGHBOUR thread's granted region there;
    3. the extent must cover the kernel's own descent and not just the frame, because
       `syscall_dispatch` runs on the caller's continuation (`arch.h`, the `arch_syscall`
       contract). That figure is measured per build, never written by hand: see
       `tests/static/check_trap_redzone.sh` and the per-arch trap-stack headers.
  Order the arithmetic so it cannot wrap, which means taking the subtraction only after the
  lower bound is proven; `kickos_fault_frame_trusted` in `kernel/init/fault.cc` is the shape
  to copy. A core that stacks in HARDWARE at the pre-exception privilege gets leg 1 free for
  the hardware frame only: any registers the port pushes itself go BELOW the checked range
  and need the same treatment. See `docs/book/whoever-stacks-the-trap-frame-owns-the-bounds-check.md`.
- **A core whose exception CANCELS the faulting instruction has NO moved SP to read, so the
  redirect must not run the stub on that SP.** RXv3 restores the architectural state of the
  cancelled instruction (RXv3 ISA UM sec.5.3.1), so after an overflow the USP is wherever the
  last completed instruction left it, in bounds or not, and its frame is on the kernel ISP,
  which no thread can invalidate. rxv3 therefore tests neither: its redirect seats the stub on
  `kickos_fault_stack_top` (the thread's kernel block), so an overflow or a wild USP ends the
  thread's task and not the system, and it declines only where that answers 0. A port on any instruction-cancelling
  ISA should do the same rather than judge the faulting address against the stack base, which
  misreads a cross-domain access below the stack as an overflow.
- Worth one line of history: an earlier implementation read the stacked IPSR field straight
  out of that stale RAM and declined only BY ACCIDENT, because those bytes happened to be
  non-zero. Had they held zero, the kernel would have rewritten and resumed a fabricated
  context, privileged.

**A RETURN INTO A THREAD NEVER TAKES ITS PRIVILEGE FROM MEMORY THAT THREAD OR A SIBLING CAN
WRITE.** Privilege state is whatever the return reads to choose the level and the resume point:
`EXC_RETURN`, the stacked PC and xPSR, `mstatus`, the PSW. A frame that carries it sits in memory
no unprivileged thread can write, or the return takes it from the kernel's own context. A
software or hardware trap that saves a thread's frame on its user stack is no exception: a
task-mate can rewrite that frame while the return is pending. How each arch meets it:

- armv7m keeps `EXC_RETURN` in `ctx.exc_return`, never a stack word; armv6m's epilogue builds it
  from a literal. Both run the SVC trampoline and build the fault exit's frame on the thread's
  kernel block where one is seated, and save a context off that block at its resting privilege
  (`ctx.resting_npriv`), so no privileged context rests in memory a task-mate writes. On ARMv6-M
  the switcher also clears a parked frame's IPSR and PC bit 0 before it returns through it
  (`SCRUB_FRAME`, `arch/arm/armv6m/switch.S`), since a return to thread mode with either set is
  UNPREDICTABLE.
- rv32imac seats an unprivileged thread's first frame, whose `mstatus` and `mepc` pick the
  `mret`'s privilege and pc, on its kernel block (`arch_context_init`), and its trap entry puts
  a U-mode thread's frame there too.
- rxv3 keeps a thread's PC and PSW in its context, never on its stack: the PSW carries `PM`.

The witnesses are the selftest's `parked_frame_exc_return`,
`parked_frame_ipsr` and `svc_in_it_block` arms, `privwindow`, `faultsurvive` modes `swtrap`,
`forge`, `mppforge` and `wildspin`, and `svcfp`.

**A divide by zero kills the thread where the core or the run-time ABI traps it, and returns a
value elsewhere.** The thread then dies as on any other fault of its own, and the record names
the division:

- armv7m (v8-M Mainline included): bring-up sets `CCR.DIV_0_TRP`, so a hardware divide faults
  with `UFSR.DIVBYZERO`. libgcc's 64-bit helpers call `__aeabi_ldiv0`, which
  `arch/arm/common/aeabi_div0.cc` defines to divide by zero in hardware and end in a `udf`.
- armv6m has no divide instruction: libgcc's helpers call `__aeabi_idiv0` or `__aeabi_ldiv0`,
  which end in the `udf` that the fault record names as `DIVBYZERO`. That object is linked into
  the kernel and every image ahead of libgcc, whose own hooks return a value.
- x86_64 takes the divide error, and the sim the host's `SIGFPE`.
- The ISA defines a quotient and the thread runs on: armv8a `SDIV` and `UDIV` answer 0, and the
  RISC-V M extension's `DIV` answers all bits set (rv64imac at both widths, rv32imac at 32 bits).
- The quotient is undefined: rxv3's `DIV`, and rv32imac's 64-bit division, which is libgcc's
  software routine.
- lx6 takes its integer-divide-by-zero exception, but it has no privilege ring, so the fault
  panics.

`check_faultsurvive.sh`'s `div0` and `ldiv0` arms hold each arch to its row
(`tests/integration/gates/faultsurvive.cmake`).

**The classification a new port must state** (top-level `CMakeLists.txt`).

- `KICKOS_HAVE_PRIV_RING` answers whether the core has a privilege ring to read at all.
  Every discriminator above is one, so a core without one can never tell a thread's own fault
  from a kernel bug in code it called and MUST keep panicking. It is the chip file's
  `protection` `privilege` (absent is read as `true`), which the generator carries as
  `KICKOS_CHIP_PRIVILEGE`, and not an arch fact, because the ARMv6-M Unprivileged/Privileged
  Extension is OPTIONAL and separate from the MPU extension: Cortex-M0 omits it, Cortex-M0+
  implements it, and both are `KICKOS_ARCH=armv6m` with no predefined macro between them. A
  chip whose core has no unprivileged mode states `privilege: false`.
- `KICKOS_FAULT_ISOLATION` is the derived flag, and it does two jobs from one fact. It
  selects the backend seam TUs (`arch/CMakeLists.txt` drops the two declining fallbacks from
  the shared list, and `arch/arm/armv6m/sources.cmake` adds
  `arch/arm/armv6m/arch_armv6m_fault.cc` only where it holds), and
  spelled as `KICKOS_FAULT_OUTCOME` (`panic` or `thread-kill`) it is the token the fault
  gates parse. The link and the test therefore assert the same fact, and no gate re-derives
  the posture from an arch name of its own. `tests/integration/check_faultsurvive.sh` is the witness.
- It is NOT gated on `KICKOS_HAVE_MPU`. Privilege comes from `arch_context_init` and `kmain`
  spawns root unprivileged in every posture, so a FLAT board kills a faulting thread exactly
  as an enforcing one does. What differs on a flat board is only which accesses fault at all:
  a cross-domain write completes there instead of trapping.

**Why lx6 declines, and what rxv3's opt-in costs.**

- lx6 CANNOT. `PS.UM` is 1 for kernel and thread alike and `arch_context_init` discards
  `privileged`, so it has no privilege ring and its chip file states `privilege: false`. This is a
  HARDWARE fact, not an unported feature: there is no unprivileged thread to kill, so the rule has
  nothing to discriminate and no amount of backend code would give it something.
- **rxv3 opted in during M4.8.3 and is witnessed on SILICON ONLY.** It has an exact discriminator
  (`PSW.PM`), its exception frame sits on the kernel ISP, and the redirect is the syscall trap's own
  PSW rewrite: clear `PM`, set `U`, so the `rte` lands supervisor-on-USP exactly where
  `svc_trampoline` runs. It declined until M4.8.3 because that `rte` had never executed -- there is
  STILL no RXv3 emulator anywhere in this tree and still no CI gate -- and what changed is that
  `rx72m` was on the bench. Treat every rxv3 claim here as unfalsifiable off that board.
- rxv3 also needs a cause filter that the register-only backends do not. The fixed-vector offset is
  the only thing that names the exception, no register carries it, so the backend's `frame` is a
  small struct pairing the saved PC/PSW with that offset. Only the five instruction-cancelling
  causes (`0x50` privileged, `0x54` access, `0x5C` undefined, `0x60` address, `0x64` FP) may kill a
  thread; the `_rx_trap` catch-all is cause `0`, and it carries the NMI, which is accepted at an
  instruction boundary with `PSW.PM` still set. Without the filter a chip-level NMI would kill
  whichever thread happened to be running. x86_64 filters the same way: `trap_frame_from_ring3`
  refuses the NMI (2), the double fault (8), the machine check (18) and the virtualisation and
  security exceptions (28 to 30) as it refuses every vector from 32 up, so each reaches the panic
  report whatever level it lands on.
- The sim's seam rewrites the host `ucontext` register file directly, on the x86-64 host its
  toolchain file requires.

### Thread pointer and kernel stacks (what a new arch owes)

Two mechanisms are ARCH facts before they are board ones, declared as capability symbols
in `arch/Kconfig`. **That help text is the authority**; what follows says only which
question each symbol answers and who answers it.

- **`ARCH_HAS_TLS`** -- the arch can hand a thread its own thread pointer from
  UNPRIVILEGED code, with no syscall and no kernel read: a register the kernel writes at
  restore, or a leaf the kernel provides. `arch/Kconfig` names which arch answers how, and a
  new arch must state which of the two shapes it has before writing any of it. Where the ABI puts
  the thread_locals below the thread pointer, as x86-64's does, the arch's `context.h` states
  `KICKOS_ARCH_TLS_ABOVE`, the bytes above them that its `arch_context_tls` fills
  (`kernel/thread/tls.cc`).
- **`ARCH_TLS_REGISTER`** -- the thread pointer is a register the kernel seats from the context at
  every switch-in: armv8a (`TPIDR_EL0`), lx6 (`THREADPTR`), rv32imac (`tp`) and the sim (the FS
  base). Such an arch carves idle too, so it owes `<kickos/arch/idle_floor.h>`:
  `KICKOS_ARCH_IDLE_FLOOR`, what an interrupt needs on idle's own stack, which the link checks above
  idle's thread-local block. armv6m, armv7m and rxv3 have no register that differs per thread for
  unprivileged code and select nothing here. There `__aeabi_read_tp` and the emutls anchor read
  `_impure_ptr`, the word of the image that holds the base of the running thread's stack block, which
  the kernel writes at every switch-in. That word is right only while one core runs the threads that
  share it, and a program must not write it. Idle's names image 0's shared state, so idle carves nothing and must read no
  `thread_local`.
- **`ARCH_HAS_KERNEL_STACKS`** -- the arch's trap entry can transfer to a per-thread kernel
  stack, and its `arch_context` carries the `kernel_sp` that entry loads. NECESSARY AND NOT
  SUFFICIENT: whether a given board actually carves the blocks is `KICKOS_KERNEL_STACKS`,
  which asks this AND the chip's `HAS_MPU`.
- **`ARCH_KERNEL_STACKS_MANDATORY`** -- stronger, and deliberately NOT implied by the one
  above: the arch's `switch.S` compiles the transfer with no red-zone path beside it, and
  its backend `static_assert`s the knob non-zero. An arch that writes only the transfer
  selects it; one that writes both paths does not, and then the red zone is what its
  unconverted boards depend on. armv7m is the one arch carrying both.

**A kernel stack belongs to a thread, not to a core.** One stack per core would change how a call blocks,
unwinds and frees its stack across the scheduler. It was compared and refused.

**The kernel-block depth witness reads a block on the run, and only on QEMU.** A kernel built
with `KICKOS_WITNESS_KSTACK` prints the block's high-water line at a panic. Configure refuses that
option unless `tests/integration/check_stackdepth.sh` sets it in its own scratch tree, so no
ordinary build carries it. The gate, `<tag>_stackdepth`, exists where `KICKOS_KERNEL_STACKS` is 1,
with no address space, on a board with a QEMU machine. It boots two images and reads the depth
each reached, against a declared floor of 256 bytes of slack. The figure covers only the paths
those two images drive; it is not a bound, and the static walk in `tests/static` covers the rest.
Every `KICKOS_WITNESS_*` option in the root `CMakeLists.txt` (`UACCESS`, `REWIND`, `DOORBELL`,
`TXIDLE`, `KSTACK`) follows the same rule: its gate's scratch tree only, refused at configure
anywhere else.

**`errno` is neither of these.** It is a member of newlib's reentrant state, and each pool
thread's `struct _reent` is the base of its own stack block, below its TLS block. The carve is
`KICKOS_REENT_CARVE` bytes, set per arch and newlib profile in the root `CMakeLists.txt`, and
`user/src/newlib_reent.cc` refuses a value that is not the linked newlib's `struct _reent` plus the
cell, rounded to the stack alignment. The cell is the carve's last `KICKOS_REENT_CELL_WORDS` words,
ending where the TLS block starts: the user runtime's own words (the thread keys, the running once, the
C++ exception state and the `thread_local` destructor list), then the state's address, then the
thread's lock id. The kernel writes the cell when it creates the thread, the runtime's words zero
(`reent_cell_seat`), and copies the image's pristine state into the carve under the map that
admitted the stack (`reent_prime`, `kernel/thread/reent.cc`). Every arch puts its thread pointer
there: armv8a, lx6 and rv32imac seat it from the context, rv64imac seats `tp`, and x86_64 and the sim
the FS base, and on armv6m, armv7m and rxv3 `__aeabi_read_tp` and the emutls leaf add
`KICKOS_REENT_CARVE` to the state's address, `_impure_ptr`. So no state
overlaps a `thread_local`, whatever the arch's TLS variant. Idle's stack carries no state: idle
runs on image 0's.

Every cross image links the KickOS toolchain's own newlib, and `cmake/cross_newlib.cmake` refuses one
that is not dynamic-reent: each of its members reaches the state through `__getreent()`, which
`user/src/newlib_reent.cc` defines. With `KICKOS_REENT_PER_THREAD` (lx6, armv8a, rv64imac,
x86_64 and the sim) it reads the cell below the thread pointer, x86_64 at `%fs:-16`, and the sim below
the image's thread_locals, which lie between the two. Elsewhere (the Cortex-M,
RV32 and RX builds) it reads `_impure_ptr`, one word per image, which the image header names
(`reent_seat`). The kernel writes the incoming thread's state into that word on every switch, where
the switch lands, after the incoming thread's regions are loaded (`reent_seat`, called from
`kickos_switch_landed`): the outgoing thread's map may hold the word read-only. So the word is
correct only while one core runs the threads sharing it, and `kernel/thread/reent.cc` refuses the
build on an arch that does not define `KICKOS_ARCH_SWITCH_LANDS_LATER` or that translates. **A new
arch running one kernel on several cores owes a per-thread answer**, and `reent_per_thread_cores`
is its witness. A new arch owes its `KICKOS_REENT_CARVE` and a thread pointer at the top of the
carve.

**The thread's own lock id rides with that answer**: `kos_thread_self` reads it with one load and
no syscall (`kickos_self_lock_id`, `user/src/newlib_reent.cc`). It is the cell's last word, just
below the TLS block; at `KICKOS_REENT_PER_THREAD` 0 it is read through `_impure_ptr`, at the end of
the carve that pointer names, with the same one-core limit. A prime copies only the image header's
`reent_width` bytes, and the link refuses a width that runs into the cell
(`<kickos/sys/image_rules.def>`, `REENT_WIDTH`).

**A thread that ends through `kos_thread_exit` frees the scratch libc built on the heap into its state**
(`kickos_reent_release`, `user/src/newlib_reent.cc`), and a thread that returns from its entry
function ends that way. The release is armed by the heap seat before the image's first allocation
(`kickos_reent_heap_used`, `user/src/newlib_sbrk.cc`), so an image that never allocates links no
`_malloc_r` or `_free_r` for it. The kernel reaches neither the heap nor the allocator, so a
thread that ends without `kos_thread_exit`, killed or ended by a fault, leaves its scratch (the dtoa
lists, the conversion buffer, the signal table) allocated in its task's heap.

### Adding a board/chip (the eight edit points)

1. `boards/<board>/board.cmake` -- the board descriptor: one file setting
   `KICKOS_ARCH` and `KICKOS_CHIP`, plus a CPU flag
   (`KICKOS_MCPU` / `KICKOS_MFLOAT_ABI`) only where the board genuinely differs
   from its chip's baseline (a float ABI, or an emulated core on the mps2 QEMU
   boards). The build's board resolver (`cmake/kickos.cmake`,
   `kickos_load_board_descriptor`) and the ARM cross toolchain
   (`cmake/toolchain-arm-none-eabi.cmake`) both include this file pre-`project()`,
   so arch/chip/CPU can never disagree between the two.
2. `arch/arm/chip/<chip>/cpu.cmake` -- the chip's own CPU baseline (`KICKOS_MCPU`,
   `KICKOS_MFLOAT_ABI`): the core and its FPU are a **chip** fact, not a board
   one, so this is where `-mcpu`/`-mfpu`/`-mfloat-abi` actually live. The
   toolchain file includes it right after the board descriptor and only fills
   in what the board left unset (`if(NOT DEFINED ...)`); a bare-metal board that
   resolves neither value here nor in its own `board.cmake` is refused at
   configure. A new chip must ship one.
3. `cmake/presets/<family>.json` -- add a configure + build preset (only for boards that
   actually build/link today). `CMakePresets.json` only includes the family files.
4. `arch/arm/chip/<chip>/` -- the chip sources (`*.cc`, `*.S`, auto-globbed), a
   linker script named exactly `<chip>.ld`, which must `#include <sections.ld.h>`
   and invoke `KICKOS_CODE_DEBRIS_SECTIONS`, `KICKOS_NONALLOC_SECTIONS`,
   `KICKOS_STATIC_RELOC_ASSERT`, `KICKOS_TLS_TEMPLATE` and `KICKOS_TLS_FIT_ASSERT` alongside
   the two arena asserts, plus its arch's own: `KICKOS_TLS_EMUTLS_ASSERT` on rxv3,
   `KICKOS_TLS_IDLE_ASSERT` where `KICKOS_TLS` is on and the thread pointer is a register,
   and `KICKOS_KERNEL_CTORS_NONE_ASSERT` on armv7m. Every cross link passes
   `-Wl,--orphan-handling=error`, so an input section no rule names is a LINK failure
   printing a section name and no hint of what is owed, and configure refuses a script
   missing any of these by name instead (`arch/CMakeLists.txt`). A chip that links an image per
   declared task also owes an image template, `<chip>.image.ld` beside its script or its
   family's `common/image.ld`, and configure refuses a chip with neither. A section only the kernel may supply (the vector table,
   a boot block, `.init`, `.fini`) is kept through `KICKOS_KERNEL_KEEP(<name>)`
   (`arch/common/sections.ld.h`), never a bare `KEEP(*(<name>))`: it selects the kernel's
   inputs alone, so an image's section of the same name is an orphan and the link refuses it.
   A chip that runs the kernel from flash behind a cache, or through an instruction cache of few ways, puts
   `KICKOS_KERNEL_HOT_TEXT` (`arch/common/sections.ld.h`) ahead of the kernel's `.text`, as `cortexm.ld.h` and
   `rv64imac.ld.h` do. The arch's and the chip's own functions on those paths need the mark too. On the
   milkv-duo, whose cache has two ways, an unrelated change of the kernel used to move a call and its reply between 6.3
   and 7.7 us, and a thread switch between 3.5 and 5.7. They now stay at the lower figure. What still moves is the kernel
   against the program's own code. So a time taken on such a board needs the kernel's code at several places
   before two versions are compared.
   A chip whose core fetches from a RAM without waiting for its data runs that code from there instead, which ends
   that question: the hot functions and the system call dispatch where programs share the RAM
   (`KICKOS_KERNEL_CODE_HOT_RAM`), the whole kernel where nothing else uses it (`KICKOS_KERNEL_CODE_RAM`, both in
   `arch/Kconfig`). On Cortex-M, `KICKOS_CORTEXM_KERNEL_CODE(<region>, <address>)` (`cortexm.ld.h`) ahead of
   `.text` in the chip's script does either, and `kickos_ranges_init` copies
   the code with the other ranges. Two kinds of code stay in flash: what runs before that copy ends, each
   function marked `KICKOS_BEFORE_COPY` (`arch/common/before_copy.h`), and the last instructions of a
   system call, which may run unprivileged. The `before_copy` rule of `tests/static/check_image_rules.sh`
   refuses an image where a function called that early lies in RAM. The RAM pays only if the core fetches
   from it without waiting for its own data: on the STM32F411, whose one SRAM shares a bus with the data, a
   wake is 12 % longer than from flash.
   The chip's constants and peripheral base addresses go in its chip file
   `platform/<chip>/chip.yaml`, from which configure writes `kickos/chip_limits.h`,
   `kickos/chip_mmap.h`, `irq.h`, `chip_layout.h`, `chip_tables.h` and `chip.cmake`
   into the build tree. **The chip code names no
   board pin.** Configure also writes `board_pins.h` from the board file: the console device's
   base and lines, each console pin's port, bit and mux value, and every pin's number. The console
   UART is the board file's choice alone (maintainer, 2026-11-25): the chip
   code drives whichever UART of the chip `board_pins.h` names, deriving its clock, reset and
   line from it, refuses a console that is no UART of the chip, and muxes the console pins from
   those values. The LED of the panic is no build's fact: each image carries its own (`<kickos/panic_led.h>`). Every other UART of the
   chip is grantable. A driver holding one brings it up through `arch_periph_enable`, so the chip
   tables each UART whose clock or reset gate sits in a kernel-owned block, and its chip file
   states each UART's interrupt line and its `trigger` (see *Peripheral enable* below). A mux value per pin that the selector does not
   carry, such as the i.MX RT's daisy input, goes in the chip file's pin function. The chip file
   names every pin the part has (`pin_names` on each port device) and states where a pin word
   carries its function (`pinmux`), which the kernel judges a task's word by: see *Pin-function
   config* below for what the chip's `arch_pinmux_set` is then left to do. Configure REFUSES a
   chip with no chip file. CMake derives every path from the chip
   name, puts it on the include path, and installs it, so **no root-CMake edit is
   needed**.
5. `boards/<board>/configs/<variant>/defconfig` -- the board's configuration, one
   complete statement per variant. At least a `base`; configure REFUSES a board that
   ships none, and names the variants it does ship.
6. `platform/<chip>/<board>.yaml`, the board file: its console, LEDs, class devices, parts, spent
   pins and soldered memory (`docs/design-m10-composition.md`, *The board file*). The
   headers are generated from it and the chip file it names: `board_pins.h`, and
   `board_devices.h`, each class device's path, as `/dev/spi0`, its base, its
   pins' numbers and the mux value of the selector carrying its raw device, and its chip
   selects' numbers, for a driver to mux; configure REFUSES a board with none. A wiring fact it has no field for, as the F411
   pair's crystal, stays in `boards/<board>/include/kickos/board_wiring.h`.
7. `boards/<board>/composition.yaml` -- the default composition `KickOS::system_default` is
   built from: the kernel console, one task `main` with `program: main`, `ends: main`,
   priority 2 under `ceiling: 31` and the board's heap, fitting every preset of the board.
   Configure REFUSES a board with none.
8. `boards/Kconfig` -- the board's `config BOARD_<BOARD>` stanza, which selects its chip, and its
   line in the name default of `KICKOS_BOARD`. Without the two, configure answers `REFUSED
   -DKICKOS_BOARD=<board>: not one of ...`. A new chip has the same pair in `arch/Kconfig`: a
   `config CHIP_<CHIP>` stanza, which selects its architecture and what the part has, and its line
   in the name default of `KICKOS_CHIP`.

`boards/<board>/` is also where a `<chip>.ld` linker override lives for a shared chip,
-- proven on the `stm32f411` pair (f411disco + blackpill), which share a chip and differ in
five wiring facts.

**Two headers, because there are two kinds of fact**, and both are pure-`#define` so
`startup.S` can include them. `kernel/include/kickos/config/{board,system}.h` pull in
both.

`chip_limits.h` holds the chip's CONSTANTS, defined **unconditionally** on the model of
`kernel/include/kickos/config/limits.h`: `KICKOS_MAX_IRQ` (the NVIC or ICU line count,
which the `startup.S` vector table derives its `.rept` from, so the vector table and
the kernel IRQ table are **one fact** rather than the same number in two files) and, on
the RX, `KICKOS_RX_INTB_ENTRIES`. Nothing configures these and no option's availability
depends on them, which is exactly why they are not knobs: a smaller value would shrink
the kernel table and the vector table together and strand the lines above it, with
nothing to catch it. A configuration cannot set them, and a chip with no chip file is
refused at configure.

`board_config.h` holds the provisioning KNOBS: the default task budgets, the idle/root/user
stack sizes sized to the chip's SRAM (too big and the link fails on the linker-script
RAM `ASSERT`), and the pool sizes. **There is no such file in the source tree**: it is
GENERATED into the build tree from the board's defconfig, and it is what the whole fleet
compiles against. That is the other reason the chip's constants sit in their own headers
with their own include guards -- a generated header on the front of the include path
would otherwise shadow them.

A knob therefore has exactly ONE place to be set, its defconfig, and a `-DKICKOS_...=`
on the CMake line becomes a REQUEST against the declarations rather than a define behind
their back. There is no per-board-versus-per-chip precedence to learn and no partial
override to get wrong: earlier this was an if/else between two headers sharing one
include guard, so a board that restated one knob silently lost every other value its
chip had set.

### Configuration from Kconfig

A board's configuration is `boards/<board>/configs/<variant>/defconfig`.
`tools/kconfig/genconfig.py` resolves the declarations and writes three things into the
build tree's `generated/` directory: `.config` (the audit surface), a `board_config.h`
under `include/kickos/`, and a `kickos_config.cmake` fragment that the root
`CMakeLists.txt` includes once. The generated
include directory precedes the board's, and both headers carry the same include guard,
and there is no source `board_config.h` for it to shadow.

**WHERE A SETTING LIVES.** A setting only the kernel and the arch read is Kconfig: a knob in
`Kconfig` with a `range` and a `default`, an arch or chip fact a Kconfig `depends on` or
`default` reads as a `select` from that arch's or chip's stanza in `arch/Kconfig`, a board
stanza in `boards/Kconfig`, and the board's own values in its defconfig, which states only
what differs from the declared defaults. Any other setting is the YAML's: the chip file, the
board file or the composition, which the compose tool emits for the build (a chip's family
sources, whether a fault exits, its banner core). CMake holds what neither can: the build
graph itself, the toolchain's flags, and a figure CMake computes from both, such as the TLS
stride. So almost nothing about a board's provisioning is stated in CMake. The exception is
`KICKOS_KERNEL_DATA_RESERVE`: a CMake cache variable that no Kconfig symbol declares, read by
the chip linker scripts alone, which state a per-chip `#ifndef` default and take a preset's
value over it. So it appears in no `.config` and the AMP configuration fingerprint cannot see
it. `arch/CMakeLists.txt` builds the define list
for the script's cpp as an explicit allowlist, so a new one of these reaches the script only
when a line there passes it. A preset's value lands in `CMakeCache.txt` as
`NAME:UNINITIALIZED`, which means REMOVING an override later needs the build tree deleted,
not just a reconfigure.

**THE IMAGE WINDOWS' BASE IS A DECLARED RESERVE, NOT AN ALIGNMENT ACCIDENT.** On an enforcing
chip whose windows must be pow2-sized and pow2-aligned, basing the first window on kernel `.bss`'s
end makes one byte of kernel `.bss` able to cost a whole window of the user-RAM arena above it,
with no diagnostic: every window slides one alignment higher and the link stays green. So a chip
declares the base instead: `_kernel_data_top = <kernel data base> + _kernel_data_reserve`, and the
first window starts at the greater of that and kernel `.bss`'s end (`KICKOS_CORTEXM_WINDOWS_BASE`,
`KICKOS_RX_WINDOWS_BASE`). `tools/image-link.py` then places the windows largest first, each
aligned to its own size. While kernel `.bss` stays inside the reserve, the windows do not move
with it. Nothing refuses a kernel `.bss` past the reserve: the windows then start at its end and
slide with it again. The reserve is per-chip rather than fleet-wide because it tracks that chip's
window sizes and kernel footprint, and no preset in the fleet overrides a chip's default. Read the
reserve a chip needs from its WIDEST image, not from one link: on `rx72m` the kernel `.bss` differs
between images of the same preset, and a reserve sampled from a narrow one is too low.

The declared base lives once in `arch/common/kernel_data_reserve.ld.h`, which a chip script that
declares a reserve includes and invokes as `KICKOS_KERNEL_DATA_RESERVE_DECL(<base>)`. A script
states only its reserve default and its kernel-data base. `arch/common/app_window.ld.h`, which the
build preprocesses after every chip script whatever it includes, sets `_kernel_data_top` to kernel
`.bss`'s end on a script that declares none. Each image's heap starts at its `.bss` end aligned to
8 (`heap_start`, `arch/arm/common/cortexm.ld.h`).

**TWO GNU ld FACTS THAT SHAPE HOW THAT BASE IS SPELLED**, both of which cost a probe script
to find. First, the base is a `MAX` in the first window's section ADDRESS expression (the
`base` of `KICKOS_CORTEXM_IMAGE`), never a bare `_kernel_data_top`, which would land the window on
kernel `.bss` once that passes the reserve. Second, the same `MAX` written as a pad INSIDE an output
section body does not work: an expression assigned to `.` inside a body is taken as an OFFSET
FROM THE SECTION START whenever it evaluates absolute, so `. = MAX(., <absolute>)` lands the
section a whole image higher and reports `will not fit in region` at a nonsense address. A
purely absolute right-hand side with no `.` in it is refused outright as `invalid assignment
to location counter`, and `ABSOLUTE(.)` does not rescue either spelling.

**A KNOB TAKES ONE OF TWO ROUTES TO C, AND BOTH CARRY THE SAME VALUE.** Every numeric
(`int` or `hex`) and `bool` symbol reaches C through `board_config.h`, a bool as `0` or `1`,
which the generator writes with an `#ifndef` guard around every define. C therefore reads a
knob with `#if` and never with `#if defined`, and since kernel and arch sources compile
with `-Wundef -Werror`, a reader that lacks the include fails the build rather than reading
`0`. A knob that a header an APPLICATION includes reads without that header (an app does
not include the generated board config, and a `.S` file compiled outside it does not
either), or one whose value CMake needs for the build graph, additionally reaches C as an
`add_compile_definitions` in the root `CMakeLists.txt`, taken from the same fragment. The
application bools are one list there, `KICKOS_APP_BOOL_DEFS`, which also feeds
`kickos_core`'s interface, so an out-of-tree consumer of the package sees the same
values. Where both routes are seen the `-D` wins, the header's guard going inert, and the
two cannot disagree because the `-D` is derived from the fragment.

**WHICH SYMBOLS CROSS EACH BOUNDARY IS A RULE AND NOT A LIST.** Every symbol named
`KICKOS_*` is emitted into `kickos_config.cmake`, typed from its Kconfig type: a string
quoted, an `int` or `hex` as a decimal number, a `bool` as `ON` or `OFF`. A bool whose
dependencies are unmet reaches the header as `0`. A numeric one whose dependencies are
unmet reaches the header not at all, so C keeps its own default, and reaches CMake as `0`, CMake having no `#ifndef` fallback and no way to tell an unset
variable from an empty one. `tools/kconfig/test_genconfig.py` (ctest `kconfig_gen`,
registered on every board) drives every defconfig in the tree and asserts each declared
symbol arrives in both files with the value and the type its declaration gives it,
deriving the expectation from kconfiglib rather than from a list.

**A preset selects a board and a variant and nothing else**, in NuttX's
`<board>:<variant>` spirit, and the memory-protection posture is part of what a variant
states. So a board that can enforce says so in the variants that do
(`CONFIG_MEMORY_MODEL_MPU=y`) and carries a `flat` variant where the non-enforcing build
is wanted; the enforcing posture is not something a `-D` flips in an existing build
directory, and the stale-cache trap that made a fresh directory mandatory per posture
cannot be expressed. A variant defconfig is a COMPLETE statement rather than a delta on
`base`, which is what `savedefconfig` writes back and what makes any one of them
readable on its own.

**A value the declarations do not permit is REFUSED at configure, not defaulted.**
kconfiglib warns on an out-of-range integer and falls back on the symbol's own default,
which is the fleet value rather than the one asked for, so a board could otherwise be
handed a LARGER pool than its defconfig specified. The generator reads every requested
value back after resolution and exits non-zero on a mismatch, naming the symbol, the
range or the unmet dependency, and what it actually resolved to. A choice the configuration
leaves unstated whose declared default the board cannot have is refused the same way, rather
than resolving to its first available member: two cores on a part that cannot run one kernel
across them name their model.

**A `-D` ON THE CMAKE LINE BECOMES A REQUEST BY RULE.** CMake offers the generator every
`KICKOS_*` variable it holds as a CANDIDATE, and the generator, which owns the
declarations, turns one into a request of the right syntax when the name is a prompted
symbol that is not a member of a choice. The `KICKOS_` namespace is wider than Kconfig,
so what happens to the rest depends on who put the name there:

- A promptless symbol or a choice member never becomes a request: it is REFUSED BY NAME
  when only the command line or a preset can have created the cache entry, and dropped when
  CMake declared the name itself. `KICKOS_BOARD`, `KICKOS_ARCH`, `KICKOS_ARCH_FAMILY` and
  `KICKOS_CHIP` are all promptless, and that is the whole protection on the four
  `kickos_kconfig_agree()` checks: `-DKICKOS_BOARD=<board>` still selects the board, being
  CMake's own cache variable, but it cannot also tell Kconfig a different answer, so the two
  sides still have two independent sources to compare. `-DKICKOS_HAVE_MPU=1` fails the
  configure naming the symbol rather than being ignored, the posture being a variant's to
  state.
- A name Kconfig does not declare at all is DROPPED, because the same namespace carries
  the build-graph switches (`KICKOS_BUILD_TESTS`, `KICKOS_BUILD_APPS`),
  the interpreter and toolchain locations, and `KICKOS_KERNEL_DATA_RESERVE` above. CMake's own
  non-fatal "manually-specified variables were not used" notice is what still reports one
  that is neither a knob nor a switch, so a typo is visible but not fatal. A candidate's
  value is read through its cache `VALUE` property for exactly that reason: dereferencing
  it would mark the entry used and silence that notice across the whole namespace.

Where the gates that read all this live: the tree-wide source checks are
`tests/static/check_*.sh`, registered by the root `CMakeLists.txt` and run on every board;
the scripts that boot an image are `tests/integration/check_*.sh`, and the ctest
registration for each is a fragment of its own under `tests/integration/gates/`, globbed by
`tests/integration/CMakeLists.txt`. A new integration gate is a new fragment there and
nothing else: the glob carries `CONFIGURE_DEPENDS`, so adding one re-runs the configure that
picks it up. A fragment that registers a gate reading the tree or a linked image rather than
booting one takes `kickos_host_gate` for its tail, which is where the `host` label comes from;
without that label the root's decline pass reads the gate as a runner of an image and disables
it wherever the integration tests are off.

`KICKOS_CONSOLE` and `KICKOS_TELEMETRY` are the one hand-written translation left. Both
are promptless projections of a choice, so the rule above drops the candidate and the root
`CMakeLists.txt` states what the value means (`-DKICKOS_CONSOLE=rtt` becomes
`CONFIG_CONSOLE_RTT=y`).

`kconfiglib` is then required. It is build-time only, one pure-Python file, ISC, and
never reaches a shipped artefact. Put it in a venv of its own and name the interpreter
absolutely through `KICKOS_KCONFIG_PY`; do not put that venv's `bin/` on `PATH`, where
its `python3` shadows the interpreter the ESP flash tools run on. `cmake/kconfig.cmake`
prints the exact recipe when it cannot import it. A packaged `kconfig-mconf` parses this
tree unmodified and can drive `menuconfig` interactively, but it cannot replace the
generator: the read-back refusal above is the generator's, and the C implementation has
the same silent out-of-range fallback.

**An `AT` clause in `<chip>.ld` is only valid if the LOADER honours LMA.** This is
LOADER-dependent, not arch-dependent, and both sides of the decision look identical in the
linker script.

Broken case, since fixed: `arch/riscv/chip/esp32c6/esp32c6.ld` linked `.data`
`> RAM AT > RAM` with an explicit VMA at `ORIGIN + 128K` while the load counter kept
counting from the end of `.text`, so `_sidata` landed OUTSIDE every loaded segment. esptool
`elf2image` builds the bootable image from VMAs, so those bytes were never loaded, and
`Reset_Handler` then copied uninitialised SRAM over the `.data` the ROM had already placed
correctly. Measured on silicon: `sidata=40806810 sdata=40820000 ... src+1c=ee95242c
dst+1c=00000000`. Because the corrupting bytes are uninitialised SRAM, the symptom varies
by die and power-on history -- it presented as a board that reached `entry 0x40800000` and
then went silent, and bisecting found nothing. The fix was to drop the `AT` and add
`ASSERT(_sidata == _sdata)` so it cannot regress. The ESP32's image is built from the
ELF's load segments instead (`--use-segments` in `platform/esp32/chip.yaml`), which load
each section at its LMA, and every task image's `.data` loads at a template that way.

CORRECT case, and the trap: `arch/riscv/chip/virt_rv32/virt_rv32.ld` carries the SAME
`> RAM AT > RAM` construct and the SAME divergence (`_sidata = 0x80010ce8` against
`_sdata = 0x80020000`), and there it is RIGHT -- QEMU's ELF loader places each segment at
its PhysAddr, so `.data`'s bytes really are at the LMA and the `Reset_Handler` copy does
real work. The `qemu-riscv` `+MPU` 15/15 gate is the proof. **Do NOT add the
`_sidata == _sdata` assert to `virt_rv32.ld`**; a comment in that file already says so.

So: decide which side your loader is on BEFORE writing an `AT` clause, and pin the decision
with an `ASSERT` either way.

**A `*pattern*` in an input-section spec matches the archive MEMBER name, never the archive
path.** GNU `ld` tests such a pattern against each input's own filename: for an object named on
the link line that is its path, but for an archive member it is the MEMBER name, and the
enclosing archive's name is not part of the candidate string. That is the mechanism behind the
selector inversion
every enforcement `<chip>.ld` now carries: `*user*(.data)` matched member basenames only, so it
silently missed `libkickos_user.a(newlib_stubs.o)` -- and with it the heap arena and the whole
toolchain runtime, none of whose members happen to be spelled "user". Naming an archive needs
the `archive:member` COLON form (`*libkickos_kernel.a:*(.data .data.*)`), and this binutils does
not match archive members inside `EXCLUDE_FILE` at all, so a bare `*libkickos_kernel.a` there
matches nothing (verified with `nm`). Both facts are why the enforcement layout is written
INVERTED: capture the CLOSED KickOS-owned set first, by colon selector, then let the app
catch-alls take everything else, so an unmatched or newly added archive lands app-side
(reachable) rather than kernel-side (faults). A path-substring selector is also
build-path-sensitive -- a checkout under `/home/user/` makes foreign object paths candidates --
which the colon form removes.

A chip whose flash boot needs a checksummed second stage (RP2040 boot2) adds a
fifth point: `cmake/<chip>_checksum.py` plus a `boot2.S`/`boot2.ld` in the chip
dir; the build wires the multi-stage boot2 image automatically (keyed on
`${KICKOS_CHIP}`). A chip on a non-ARM ISA additionally needs a new arch backend +
toolchain file -- see `arch/xtensa/` (ESP32) or `arch/rx/` (RX72M) for worked examples.

Status: eight arch backends (**armv7m** Cortex-M3/M4/M4F/M7/M33, **armv6m** Cortex-M0/M0+,
**armv8a** Cortex-A53, **rxv3** Renesas RX72M, **lx6** Xtensa/ESP32, **rv32imac** RISC-V,
**rv64imac** RISC-V, **x86_64** Intel/AMD 64-bit), plus the host `sim`.
The count is the directory set under `arch/` that carries a backend: `arch/arm/armv6m`,
`arch/arm/armv7m`, `arch/arm64/armv8a`, `arch/riscv/rv32imac`, `arch/riscv/rv64imac`,
`arch/rx/rxv3`, `arch/xtensa/lx6` and `arch/x86/x86_64`.

`boards.md` lists each board with its chip, its core and what it has shown, and *CI coverage & cross
toolchains* there says which of them CI runs and which it only builds. A chip CI only builds is
unverified after a change to the arch seam until it runs on the bench.

### Cross toolchains (before you configure anything)

Every cross build takes its compiler from the KickOS toolchain (`boards.md`, *The KickOS toolchain*),
which `tools/kickos-toolchain.sh <dir>` provisions and `. <dir>/kickos-toolchain.sh` names in
`KICKOS_TOOLCHAIN`, the one variable the toolchain files read. A toolchain file calls
`kickos_toolchain_package(<triple>)` (`cmake/toolchain-common.cmake`), which finds every
program in that family's bin directory and nowhere else, and refuses the configure when the
folder lacks the family. A new port on an existing family inherits its compiler; a new family
is a `FAMILIES` entry in `conan/toolchain/conanfile.py` and in `conan/toolchains/conanfile.py`.
The value is re-exported to the environment because CMake's `try_compile` re-reads the
toolchain file with a fresh cache, inheriting the environment but never a `-D` cache entry.

### Pin-function config (`arch_pinmux_set`)

One-shot init-time pin muxing is an arch/chip-seam entry
(`arch/include/kickos/arch/arch.h`): `int arch_pinmux_set(uint32_t pin, uint32_t word)`,
reached from userspace as syscall `KOS_SYS_PINMUX_SET` (33). `pin` is the number the chip file
gives the pin, `KICKOS_PIN_<name>` in `<kickos/chip_limits.h>`: its port's number times the `pins`
its port device states, plus its bit, and the bit alone on a chip of one port. Only the backend
decodes it. `word` is a **chip-opaque** function code (the PORT/PCR/IOCR encoding), so the ABI
`{pin, word}` stays vendor-neutral while each backend owns its own encoding. A call is judged in
this order, and the backend runs last:

1. the number: `-KOS_ENOSYS` on a chip whose file names no pin, `-KOS_EINVAL` for one no pin has;
2. the holder: `-KOS_EACCES` for a pin the caller's task does not hold;
3. the function: `-KOS_EINVAL` for one the chip file does not state for the pin, `-KOS_EACCES` for
   one of a device the caller's task does not hold;
4. the word: `-KOS_EINVAL` from the backend for any bit the chip does not define. It returns
   nothing else but 0, and refuses before its first write.

The word sets the pin's function and its pad: pull, open drain, drive and slew, as far as the pad has
them. A pad setting the word leaves out is written too, so the last holder's does not stay, except on
`imx8mp`. What is written then, and what the call leaves as it finds it:

| chip | a pad setting left out | kept from the last holder |
| --- | --- | --- |
| `mk64f` | 0: no pull, push-pull, low drive, fast. PTA0 to PTA5 reset to other values | direction and level |
| `stm32f411` | 0: no pull, push-pull, low speed. PA13 to PA15, PB3 and PB4 reset to other values | the level, without the word's; the AF number, outside the AF mode |
| `rx72m` | 0, the reset value | direction and level; `PmnPFS` without bit 9, and its `ISEL` always |
| `xmc4800` | no pull, push-pull, `PDx` 2, the reset value | the level, without the word's |
| `sam3x8e` | the pull-up on, push-pull, the reset value | the level, without the word's; the direction, for a peripheral |
| `rp2040`, `rp2350` | pull-down, 4 mA, slow, Schmitt, the reset value | the level, without the word's; the input enable without `PIN_INPUT`, the output disable without `PIN_DRIVE` |
| `imxrt1062` | 0x10B0: keeper, R0/6, 150 MHz, slow. `GPIO_EMC_27` and `GPIO_AD_B0_04` to `11` reset to other values | direction and level; the input select, without bit 16 |
| `imx8mp` | nothing without bit 5: the whole pad is kept, the manual giving no reset value | direction and level; the input select, without bit 15 |
| `cv1800b` | the pad's own reset value: pulled down on most, up on eight and not at all on `USB_VBUS_DET`; drive 2, fast, no Schmitt trigger | direction and level |
| `esp32`, `esp32c6` | 0: no pull, push-pull, drive 0, where the reset is 2 | `GPIO_ENABLE` and `GPIO_OUT`, but for a pad that only feeds an input signal, which stops driving |

The pad's settings are written before the function on `rx72m`, `stm32f411`, `xmc4800`, `sam3x8e`,
`imxrt1062`, `cv1800b` and both RPs, with it on `mk64f`, whose one register holds both, and after it on `imx8mp`. On
the ESP parts the open drain comes before the output signal, and the pull and the drive with the function,
in the one IO MUX register that holds them.

The **declining fallback**
(`arch/common/arch_pinmux_set_default.cc`) **returns `-KOS_ENOSYS`**, so
a task that muxes pins on a chip with no backend fails LOUD rather than silently
mis-muxing.

Backends exist for `mk64f`, `xmc4800`, `rp2040`, `rp2350`, `esp32c6`, `rx72m`,
`stm32f411`, `sam3x8e`, `imxrt1062`, `imx8mp`, `cv1800b`, `esp32` and `virt_arm64`, whose PL061 has no
function to select and takes word 0 alone. `nrf51`, `mps2`, `an505`, `q35` and
the two RISC-V `virt_*` machines keep the declining fallback (no central mux block --
per-peripheral PSEL, emulated, or virtual). Each word is stated at the top of its chip's
`pinmux.h`, or of `arch/common/esp_pinmux.h` for the two ESP parts and
`arch/arm/chip/rp2xxx/bringup_values.h` for the RPs. What a porter would trip on:

- `mk64f` takes the raw `PORTx_PCRn` word and refuses its `LK` bit, whose lock would outlive the pin's
  holder, and its `IRQC` field, which raises the port's interrupt or a DMA request.
- `imxrt1062` writes `SW_PAD_CTL_PAD` on every call. An input select is written only where the
  `DAISY` table ties it to the pad and the `MUX_MODE` being muxed, with that pad's value, so an LPUART's RX
  daisy is reachable only by a task holding that LPUART. ALT6 takes SION with it (`selectors` in the chip file): the
  ENET sends its RMII clock out of the pad and reads it back there. The chip file names the pins of ports 1 to 4, the
  three of port 5 being another block's.
- `imx8mp` names GPIO5's pads 22 to 29 alone, the UART1 to UART4 pads.
- `cv1800b` has pads of three kinds, and refuses a bit the pad has no field for: the 1.8 V ones have four drives
  and a bus holder, those of 3.3 V or 1.8 V eight drives, and the Ethernet and audio ones, the blue LED's of
  the Milk-V Duo among them, no pad control. A node of an AMP partition whose composition states `own_devices_only` answers
  `-KOS_EPERM` to every word: its PMP entries close the pads. `pull: none` is a bit of the word, since a word that states no
  pull leaves the pad's reset one. The Schmitt trigger is in the word, and no setting of a board row names it.
- `esp32` and `esp32c6` set the IO MUX, the open drain of `GPIO_PINn` and both sides of the GPIO matrix. An
  output signal and an input signal are each armed by a bit of their own. The C6 refuses a pad put on the
  matrix without its output signal; on the ESP32 such a pad is its bit of `GPIO_OUT`, and GPIO34 to 39,
  which have no driver, take no output signal. An input that heard a pad through the matrix hears it no
  more once the pad gets another word: it reads high from then on, as an idle line. An input a pad's own
  function reached past the matrix is not set to read high, and what it reads then is the part's. The IO
  MUX's sleep settings are refused, nothing here putting a pad to sleep. On the ESP32 the pads with an RTC
  function take their pulls from the RTC IO MUX alone, which the call writes beside the IO MUX.
- `rx72m` does the MPC `PWPR` unlock and the mandated "clear `PMR`, write `PSEL`, restore `PMR`" order
  itself, since a `PFS` write outside that bracket is silently dropped. It refuses `PMR` without the `PFS`
  write, `ASEL`, no function of the chip file being the ADC's or the DAC's, and a drive the pad does not
  have, as on P40 to P47. `DSCR2` sits among the MPC's registers, so this call alone reaches it. A pin's
  port there is the DENSE register index 0..0x17 (PORT0..PORTQ; `PORTG` is 0x10).
- `rp2350` states the RP2350B's 48 pins, of which the RP2350A bonds out 30, and both RP parts write the SIO
  output enable on every call, set or cleared.
- `sam3x8e` has every pull-up on at reset, so its bit turns one off.
- `xmc4800` has no pad driver on P14 and P15, which are inputs alone. Their digital input is off at reset. Any word but the
  release turns it on, and the release turns it off again. A pin whose peripheral drives it and listens in turn, as
  ETH0's MDIO, has a word of its own (`hw5` in the chip file), which only a holder of that peripheral may give. The next
  word of the pin takes it back.

A task muxes the pins it holds and no
other. The compose tool derives them: the pins and chip selects of every board device over a raw
device the task holds, and the pins its `pins:` names, the diagnostic
LED's among them. Two tasks holding one pin are refused, and so is a console pin while the
kernel drives the console, or a pin under the board file's `system_pins`. The init gives a task
its pins when it creates it, under `KOS_AUTH_PINS`, which no composition grants; any other creator
lends pins it holds itself, until the new task ends: a pin then goes back to where that task had it
from, its lender, or the lender's own where that one has ended, or none. Either way a pin keeps the
state it was left in: the next holder programs it.
Giving the pins back is one pass over the chip's pins with interrupts masked, in the exit of the last
thread of a task that was given any, and a walk of the task pool: 16 us on `f411disco` (128 numbers) and
18 us on `xmc4800-relax` (256), with no pin left to give back. Each task makes its own pass, so no chain of owners that ends together
adds them up. Each pin given adds 2 to 4 us to a create there, which is
masked too. On an
AMP chip each node's kernel knows the pins of its own tasks alone, and the partition build
refuses a pin held on two nodes.

Holding a pin does not open every function of it. The kernel reads the word's function as the chip
file's `pinmux` states it: each selector's `shift` and `mask`, the bits under which it routes the
pin at all, and its values that are the GPIO or no function. A device's function passes when a
thread of the caller's task holds the device's window. A function the chip file leaves out is
refused until it is written there. An input signal of a matrix is a function too, of the device that
hears it. Pull, drive, open drain and slew are never judged.
One limit remains: on `sam3x8e` and `xmc4800` a peripheral's input follows its pin whatever the pin's
function is, so the check guards what a pin drives, never what a peripheral reads.

`stm32f411` encodes MODER verbatim in `[1:0]`, the AF number in `[7:4]`, and an
output-preset-high arm in `[8]` (`OUT_HIGH`, chip-local at
`arch/arm/chip/stm32f411/pinmux.h`): the preset writes `BSRR` **before**
`MODER`, so a pin never drives the `ODR` reset level for even one cycle on its way to
its idle level -- which is what an active-low chip select needs. The bit is refused
`-KOS_EINVAL` on any non-output mode. A new field is a per-chip encoding change, not an ABI one:
that is the point of `func` being chip-opaque.

### A GPIO backend (`<kickos/driver/gpio_port.h>`)

`gpio.md` is the class a program uses. One body, `system/driver/front/gpio_front.cc`, serves every
chip, and a chip gives it two things. No code of the class names a chip.

1. **In the chip file**, the key `gpio`: the word `kos_pinmux_set` takes to make a pin an input and an
   output, the settings a direction has no use for where their bits would mean something else there
   (`without`, on `xmc4800`), and the pins with no output (`input_only`). Where that word carries the
   direction, `arch_pinmux_set` also gives an output its level, by the bits `low` and `high` state, in the order
   that shows no other level and never drives an open-drain line high. The pad's settings come from
   `pad`, which states them already. The device the pins' `gpio` functions name is the one a task is granted.
   Where the kernel must keep that block, state the part a task may have as a device of its own whose
   `drives` names the first, as `gpio_data` of `stm32f411` does. `group` says how many pins one register
   reaches, where that is fewer than the device's `pins`: 8 on `rx72m`, 32 on `rp2350` and `esp32`.
2. **`arch/<family>/chip/<chip>/include/kickos/driver/gpio_port.h`**, C, inline, over the window's
   address: `kos_gpio_port_set`, `_clear`, `_toggle`, `_write` and `_read`, each on the pins of a mask. Where a
   register of the port holds the direction, also `_output`, `_input` and `_high`, the pins that drive a 1 now.
   Every access goes through `<kickos/driver/gpio_reg.h>`, which the host test replaces by a model. Two macros say whether a set and
   a toggle are one access each. Every register is cited from the manual.

A chip that lacks a register to toggle a pin reads and writes. A chip that lacks one to set a pin does the
same over the whole port, and says so with `KOS_GPIO_PORT_SET_IS_ATOMIC 0`.

The build does the rest: `KICKOS_CHIP_GPIO` turns the hot calls of the header on, and the library is
`kickos_gpio`. Add the chip to `tests/unit/gpio`, with a `cases/<chip>.h` that says what each call finds
and leaves in the registers and where the model finds the level and the direction, and a `/dev/gpio0` to the board file, which `gpioblink` then drives given a
composition of its own.

**The window.** Take the smallest one the protection unit names that holds the levels, and leave out the
function select and the locks where the unit can. A PMSAv7 or PMSAv8 unit names 32 bytes. A PMSAv6 one names
256, and a window under that is whole eighths of one (`arch/arm/common/pmsa_subregion.h`). On a Cortex-M3
or M4 with a bit-band alias, a port whose levels share their region with its function select may be
granted through the alias: state the window as an `apertures` row of its own, and the rest of the port as
the kernel's.

### An Ethernet engine (`system/driver/front/eth_engine.h`)

`ethernet.md` is the class a program uses. The front, `system/driver/front/eth_front.cc`, holds the open by name, the
refusals every engine shares and the two calls that copy, over the four that lend. `eth_phy.cc` drives any PHY by its standard
registers, over the MDIO access an engine gives it. An engine calls it as `phy_start` of `eth_port.h`, which adds what the `part`
of the board file needs. A PHY that the kernel resets has its pin in `board_pins.h`, `KICKOS_BOARD_ETH0_PHY_RESET_PORT` and
`_BIT`. The system call that turns the block on runs with interrupts masked, so a slow step, as a PLL's lock, is the boot's:
`dma_row_of` (`<kickos/dma.h>`) says whether the image has a use for the device. An engine owes the rings, the MDIO access, the coalescing and
the stop, and one rule: **a call that answers `-KOS_EAGAIN` clears its event, then looks at the ring once more**, and
raises the caller's bit itself for an event of the other direction it cleared. Test an engine with an event planted
at each of its register accesses, as `tests/unit/drvbringup/eth_enet.cc` does.

A driver of a bus master orders its register accesses and the device's memory with `dma_order()`
(`<kickos/io/dma_order.h>`): a C++ fence orders for the other cores alone.

A chip with NXP's ENET needs no engine: `ethernet.md`, "What each chip has", lists what it gives.

### Holding a bus master to its memory (`arch_dma_confine`)

A chip whose protection unit checks other bus masters than the core defines
`void arch_dma_confine(uintptr_t device, uintptr_t base, size_t size)`. The boot of a board without an MMU calls it once for
each device of the composition's `dma`, with the block it just set aside, before any task runs. The chip gives the bus
master behind `device` read and write there and nothing elsewhere, for good, and does nothing for a device it cannot hold.
What it programs is in no task's set: the load at a switch leaves it alone. The fallback does nothing.

`mk64f` holds the ENET, the only bus master a task can turn on there: region descriptor 11 of the SYSMPU is its own, and
the commit writes 1 to 10.

### A USB device controller for `usbcon`

`usbcon` (`console.md`, *The USB console*) is one program for every chip. `system/include/kickos/driver/usb_cdc_device.h`
holds the whole USB protocol, and states what it asks of a controller: a class with about fifteen calls. A chip gives:

- that class, in `system/driver/<chip>/`, or in a folder of its own where several chips have the block;
- `usbcon_engine.h` in the same folder, which names the class, the speeds it declares to a host, the raw device it
  drives and the size of the receive queue;
- in that folder's `CMakeLists.txt`, the global property `KICKOS_USBCON_ENGINE`: the folder, then the sources to
  compile with the program;
- `usb_device: true` on the device in its chip file. Where nothing but the boot can start the USB clocks, chip init reads
  `kickos_usb_device` (`<kickos/usb_device.h>`), 1 where a task may hold that device.

The Synopsys OTG core is there already (`system/driver/dw_otg/dw_otg.h` says what a chip with it adds). Test a controller
over a model of it and of its host, as `tests/unit/drvbringup/rt_usb.cc` does.

### Pin interrupts (`<kickos/arch/pin_irq.h>`)

`gpio.md`, "Waiting on a pin", is what a program sees. The kernel's half is `kernel/irq/irq_pin.cc`, and a chip gives:

1. **In the chip file**, the key `pin_interrupts`: the `triggers` the chip detects, and `channel`, which pins share a
   detector. `pin`: each has its own. `bit`: the pins of one number share one, as an EXTI line. Otherwise a
   mapping of each pin that reaches a detector to its number, or to `[number, selection]` where the backend needs to
   know by which input. A pin left out of the mapping raises no interrupt. `per_core: true` says
   that each core has interrupt registers of its own, so that each node of a partition may take pins, and `cluster` which cluster
   the interrupts reach, where they do not reach every one. The controller lines behind the pins
   go to the device the kernel keeps, under `lines`, so no task claims them.
2. **`pin_irq.cc`** in the chip's directory: the seven functions of the header, over `<pin_reg.h>`, which the
   host test replaces by a model.

**The lines.** Pin `n` is line `KICKOS_MAX_IRQ + n`, past those of the interrupt controller. These numbers never reach
`arch_irq_mask` and its kin. The kernel holds one byte for each channel, the binding that has it, and neither a dispatch entry
nor a publication record: the first level reads the binding under the kernel lock, which a release takes too.

**A closed channel must keep an edge.** That is the one rule a backend is built on: the first level closes the channel,
clears its flag and only then raises the line, so an edge after the clear waits for the ack. Do not take it that a masked interrupt
latches: find the sentence or the figure of the manual that says so, and cite it in `pin_irq.cc`, or measure it on the part and
say so there, as `cv1800b` does. Where the flag stops with the enable,
find another way to stop the interrupt alone: `mk64f` turns the interrupt of a closed edge into the DMA request of
the same edge, whose flag latches as well. Where there is none, or the manual does not say, leave a closed edge enabled, as
`stm32f411` and `esp32` do: the first edge interrupts once more, the kernel calls `arch_pin_irq_close` for the channel it did
not wait for, and the backend keeps the edge and masks until the open. It masks only if the edge still stands: above one core, another
core may have dropped it since the first level looked, and a pin masked with nothing kept is deaf. Where the flags of a port are cleared by a read, keep what each read
finds, as `sam3x8e` does, and pend the controller line for an open pin whose flag the read took.

**Locks.** The kernel calls every function but `arch_pin_irq_parent` and `arch_pin_irq_fired` under its lock, so a backend shares a
register between pins with a plain read and write. `arch_pin_irq_fired` looks and changes nothing the
others read, and `arch_pin_irq_take` looks again.

**The controller line** stays open, and the first level neither masks nor unmasks it. Where the controller holds a line back
until its handler completes it, as a PLIC does, the arch backend completes it after a handler that left it open.

**Cores.** The controller lines of the pins are routed to the core of the first claim that needs them and stay there. A holder may be on another
core: the raise crosses as any notification does. A chip whose cores each have their own enables uses
those of the core the line is routed to.

Three bodies serve several chips: `arch/common/imx_pin_irq.h`, `arch/common/esp_pin_irq.h`, and
`arch/common/own_line_pin_irq.h` for a chip whose every channel has a controller line, which is closed by masking that
line. Add the chip to `tests/unit/pinirq`, with a `cases/<chip>.h` that is a model of its registers, written from the manual and not
from `pin_irq.cc`: a model that shares the backend's mistake passes it. Give `gpiowatch` two pins and a composition.

### Peripheral enable (`arch_periph_enable`)

Owning a peripheral window is not enough to reach it: the block must be clocked, and
the bus must stop classifying the access as supervisor-only. Both live in chip-global
registers that no MPU grant can ever cover, so they are a seam of their own
-- `int arch_periph_enable(uintptr_t base)` (`arch/include/kickos/arch/arch.h`),
reached from userspace as syscall `KOS_SYS_PERIPH_ENABLE` (39) via
`kos_periph_enable(window)`. The caller names the block by `window`, the place of a device
window in its task's window list (the index `kos_window_get` takes), and the
kernel hands the seam the physical base recorded with that window, never a value the caller
passed. It ungates the clock and drops the bus-side supervisor-protect for the register block
at `base`, and it is **idempotent**, so a driver calls it as its first act without knowing
whether the board already did.

**The disable half closes the bus gate again.** `int arch_periph_disable(uintptr_t base)`,
reached as `KOS_SYS_PERIPH_DISABLE` (79) via `kos_periph_disable(window)` under the same
possession gate, restores the supervisor-protect the enable dropped for the same exact base. It re-gates
and nothing more: it quiesces nothing, the module is left as it stands, mid-transfer included,
and the next open's idle writes recover it. The clock stays on, since the kernel console takes
its UART back after its driver's death. A backend needs one only where the enable opened a gate
that is per privilege rather than per task: `mk64f`'s `AIPS0` and `AIPS1` slots and
`imxrt1062`'s AIPSTZ slots, which open to every unprivileged thread. Those two chips define it
over the enable's own table, `imxrt1062` refusing the console's base, `rx72m` stops its RIIC
channels again, `cv1800b` puts an I2C or SPI controller or the USB core back in reset, which lets go of an I2C bus and takes the USB device off its own, and `xmc4800` puts ETH0 back in reset, which stops its DMA. Every other chip keeps the fallback, which answers 0 with nothing to undo, its
core MPU gating each unprivileged access per task already. It is idempotent and an untabled
base touches nothing.

On `imxrt1062` the bridge bit is not the gate. The M7's PMSAv7 MPU runs with `PRIVDEFENA` set
(`arch/arm/common/arch_arm_mpu_pmsav7.cc`), and under it an unprivileged access that matches no
enabled region faults (ARMv7-M ARM, DDI 0403E, B3.5.8 `MPU_CTRL.PRIVDEFENA`: the default map is
a background region for privileged access only). The chip's fixed regions grant unprivileged
code nothing, so the one region over a block an unprivileged thread can have is its task's window, and
a thread of another task faults at the core before the bridge is asked. The bridge's unit is 16 KiB,
so opening USB1's slot also opens OTG2 and USBNC. The K64F's M4 has no core MPU at all, only the
bus-side SYSMPU, whose slave ports leave the peripheral bridge out, which is why the `AIPS` bit
is the only gate there. A flat build enforces neither and claims nothing. A bus engine's close calls it last, after its own register stores.
The kernel calls it too, for every device window an ending task holds, from the exit of its last
thread, and for one a task gives back (`kos_window_release`), while the window is still that task's,
so the block is closed before a second holder can be admitted to it: a slot `AIPS0` opens to all user code stays open exactly as long as one task
holds the window.
On `mk64f` the DSPI engine's and the UART backend's closes re-protect their blocks too, so
DSPI0's and UART0's registers fault from the close to the next open; that guarantee is the
chip's, and the SPI and UART classes promise it nowhere else.

`base` is the register-**BLOCK** base and must match a per-chip table **EXACTLY**; a
backend never range-matches. Both the register and the bit are derived from `base`, so
the ABI carries no register address and no bit number, and a caller cannot name a
shared block's register or bit. The seam returns 0 (also for a block with nothing to gate),
`-KOS_EBUSY` (a block the kernel holds), `-KOS_EIO` (a block that never leaves reset),
or `-KOS_ENOTSUP` (a block the backend cannot gate). The **declining fallback returns `-KOS_ENOTSUP`**
(`arch/seam_defaults.cmake`) rather than 0, so a driver whose block really is
gated fails LOUD on a chip with no backend instead of reading registers that BusFault.

**The gate is possession, not authority.** The syscall refuses `-KOS_EBADF` unless the
place the caller names holds a region of its task's window list whose `attr` carries `ARCH_MPU_DEV`:
a memory window at that place, an empty place and a place past the list all name nothing
(`kernel/syscall/syscall_mem.cc` (`caller_device_window`), dispatch at
`kernel/syscall/syscall.cc` (the `KOS_SYS_PERIPH_ENABLE` and `KOS_SYS_PERIPH_DISABLE` arms)).
No call takes an address, so a block the caller does not hold cannot be named, and a window
covering a block is not a way to name a different one. No capability bit grants this;
**holding the window IS the credential**, which is why an unprivileged driver can enable its
own block while root cannot enable one it does not hold. There is no privileged exception:
enable and disable both run the place check, which also refuses a call with no current thread.
`kos_periph_clock_hz(window)` runs the same check and answers 0 for a place that holds no
device window.

**The containment rule decides whether a base gets an entry at all.** A base is tabled
only where the bus gate's granularity is *contained by* the block the window covers.
Where the coarsest available gate would also open kernel-reserved registers, the base
is **refused** instead -- an absent entry is a decision, not an omission, and a porter
adding one must check this before the datasheet. The K64F PIT is the worked case:
`AIPS0` classifies per 4 KiB slot, so clearing SP for a granted channel-2 window
(`0x40037120`) would also expose the chained ch0+ch1 pair `arch_clock_now` runs on --
which `arch_reserved_blocks` protects by address. So the PIT gets no entry and
`pit_clock_init` gates it at boot instead (`arch/arm/chip/mk64f/chip_mk64f.cc`).

Backends exist for **twelve** chips. `nrf51`, `sam3x8e`, `an505`, `q35` and the
three `virt_*` machines keep the fallback. Every backend but `mk64f` and the RP2 pair refuses the
console UART's base with `-KOS_EBUSY`: `arch_init` brought it up, and a holder must not gate a
block the kernel is using. `mk64f` tables its console UART too, because the userspace console
driver must open that UART's bridge slot before it can reach it, and the RP2 pair answers 0 for
it, its reset already released for the console driver that takes it over. A block with nothing to
gate answers 0: the GPIO of `mk64f` and `esp32c6`, the ports of `xmc4800` and `rx72m`, the five
PL022s of `mps2`. `esp32c6`'s bus-side APM rows are derived by
`arch_init` from the image's composition, not opened per block, and a device window they do not
open, or over a bus master, is refused at admission.

| Chip | Block | Clock or reset gate | Bus protect |
|------|-------|---------------------|-------------|
| `mk64f` | UART0 to UART5 | its `SIM_SCGC4` or `SIM_SCGC1` bit | its `AIPS0` or `AIPS1` slot's SP bit |
| `mk64f` | DSPI0 `0x4002C000` | `SIM_SCGC6` bit 12 | `AIPS0` slot 44, PACR `0x40000044` bit 14 |
| `mk64f` | LPTMR0 `0x40040000` | `SIM_SCGC5` bit 0 | `AIPS0` slot 64, PACR `0x40000050` bit 30 |
| `mk64f` | ENET `0x400C0000` | `SIM_SCGC2` bit 0; its RMII clock is EXTAL0, as `SIM_SOPT2` resets | `AIPS1` slot 64, PACR `0x40080050` bit 30 |
| `stm32f411` | SPI1 `0x40013000` | `RCC_APB2ENR` bit 12 | -- none exists for this bus |
| `stm32f411` | USART1, USART2 and USART6, but the console | its `RCC_APB2ENR` or `RCC_APB1ENR` bit | -- none exists for this bus |
| `rx72m` | RIIC0, RIIC1, RIIC2 | `MSTPCRB` bits 21 and 20, `MSTPCRC` bit 17, `-KOS_EIO` if it reads back set; `arch_periph_disable` sets the bit again, which stops the channel and its clock | none exists for this bus |
| `rx72m` | each SCI channel but the console | its module-stop bit, `-KOS_EIO` if it reads back set | -- none exists for this bus |
| `xmc4800` | each USIC channel but the console | its module's clock gate and reset, released | -- none exists for this bus |
| `xmc4800` | ETH0 `0x5000C000` | `CLKSET` and `CGATCLR2` bit 2, its clock kept in sleep by `SLEEPCR` bit 18, and its reset, `PRCLR2` bit 2. Before that `ETH0_CON` takes the inputs and the interface the board file states. `arch_periph_disable` puts it back in reset | -- none exists for this bus |
| `imxrt1062` | USB1 `0x402E0000` | already done by `usb_clock_init` | `AIPSTZ3` OPACR, the USB1 slot's SP bit |
| `imxrt1062` | LPUART1 to LPUART8, but the console | its `CCGR` gate | its AIPSTZ slot's SP bit |
| `imxrt1062` | ENET `0x402D8000` | `CCM_CCGR1` bits 10 and 11. Then the pin that resets the PHY goes high, and stays so. The boot did the slow part, where the composition gives the ENET a `dma:`: the Ethernet PLL at 50 MHz, `-KOS_EIO` if it has no lock, the pad's direction in `IOMUXC_GPR1`, and the PHY held in reset | `AIPSTZ3` slot 22, OPACR2 bit 6 |
| `rp2040` | UART0 and UART1, but the console | its `RESETS` bit released, `-KOS_EIO` if it never leaves reset | -- none exists for this bus |
| `rp2350` | UART0 and UART1, but the console | its `RESETS` bit released, `-KOS_EIO` if it never leaves reset | -- none exists for this bus |
| `rp2040`, `rp2350` | SPI0 and SPI1 | its `RESETS` bit released, `-KOS_EIO` if it never leaves reset | -- none exists for this bus |
| `cv1800b` | I2C0 to I2C4 | `clk_en_1` bit 6 and `clk_en_3` bits 7 and 17 to 21, the 25 MHz crystal chosen in `clk_byp_0` bit 31, and its `SOFT_RSTN_0` bit released, `-KOS_EIO` if it reads back clear; `arch_periph_disable` clears that bit again | -- none exists for this bus |
| `cv1800b` | SPI0 to SPI3 | `clk_en_1` bits 9 to 12 and `clk_en_3` bit 6, the clock all four share set to FPLL over 8, 187.5 MHz, in `div_clk_spi` and `clk_byp_0` bit 30 where it is not that already, and its `SOFT_RSTN_1` bit, 8 to 11, released, `-KOS_EIO` if it reads back clear; `arch_periph_disable` clears that bit again | -- none exists for this bus |
| `cv1800b` | USB0 `0x04340000` | `clk_en_1` bits 28 and 29, and the PHY's reset (`SOFT_RSTN_1` bit 26) then the core's (`SOFT_RSTN_0` bit 11) released, `-KOS_EIO` if either reads back clear; `arch_periph_disable` clears the core's again | -- none exists for this bus |
| `cv1800b` | ETH0 `0x04070000` | `clk_en_0` bit 26, and its reset (`SOFT_RSTN_0` bit 12) released, `-KOS_EIO` if it reads back clear. The PHY inside the chip leaves its resets with it (`SOFT_RSTN_3` bits 0 and 1, and its control word at `0x03009800`), and is never put back in them. `arch_periph_disable` leaves the block as it is, since a reset under its DMA hangs the system | -- none exists for this bus |
| `esp32c6` | UART0 and UART1, but the console | its `PCR` bus clock, and its function clock from XTAL | -- |
| `esp32c6` | RMT `0x60006000` | its `PCR` bus clock out of reset, and its function clock from XTAL | -- |
| `esp32` | UART0, UART1 and UART2, but the console | its `DPORT` `PERIP_CLK_EN` bit set and `PERIP_RST_EN` bit cleared | -- |
| `imx8mp` | UART1 to UART4, but the console | its clock root and `CCGR`, then its baud at 115200 | -- |
| `imx8mp` | ENET1 `0x30BE0000` | `ENET_AXI_CLK_ROOT` set to `SYSTEM_PLL1_DIV3`, 266 MHz, and its `CCGR`; its transmit and timer clocks stay as the boot chain left them | -- |
| `imx8mp` | WDOG1, WDOG2 and WDOG3 | its `WMCR.PDE` cleared by the kernel's own store, whose refusal by secure firmware on WDOG2 would more likely end the system than the holder | -- |

The `mk64f` PACR register and bit are **computed** from `base` (`slot_of` / `pacr_of` /
`pacr_sp_bit`, `arch/arm/chip/mk64f/regs/aips.h`) rather than tabled, and the clock is
ungated before the protect is dropped. Every other row but `imxrt1062`'s is clock-only: no
privilege-classification register exists for those buses in this tree. `imxrt1062`'s USB1 row
is protect-only, since `usb_clock_init` has already done USB1's clock half. That is a legitimate
backend shape -- the seam does not promise both halves, only that whatever the chip has for that
block is done. `rx72m` answers `-KOS_EIO` when the module-stop bit reads back set, its `PRCR`
bracket not having taken. `imx8mp` also writes the UART's own baud registers, and on a clock root
that reads back off (QEMU's) it leaves the baud as it was.

**A granted UART comes up with its clock, its pads and its interrupt** (ruled 2026-11-25), and
each has its own source. The clock is this seam's, through the rows above, and `kos_uart_open` asks
for it. The pads are the engine's: `kos_uart_open` hands `kos_pinmux_set` the word of each pin of the UART's board device. The interrupt is every line
the chip file states for that UART, which the task gets by naming the UART in its composition's `watches:`, or a
choice of them it names in `lines:`. A program arms them with one wait under `KOS_POLL` before it opens the UART. On the ESP32 and
the ESP32-C6, the chip routes the UART's source through the interrupt matrix when its line is
first unmasked.

A porter's in-env check is `periph_enable_unheld` (`selftest`, unguarded so it runs on
every board): it starts a task holding a memory window at place 0 and nothing at
place 1, and requires `-KOS_EBADF` for both places, the first pinning the `ARCH_MPU_DEV`
filter. The **positive** arm has no
in-env carrier at all: the host sim defines no `arch_periph_enable` (it keeps the declining
fallback), and the windows its `arch_mpu_region_encodable` admits
(`arch/sim/sim.cc`) are the fake register block's, which the write seam below needs and which
`mprotect` closes to every task not holding one -- every other
address, and every other shape of those, still fails closed. That arm is silicon-only,
and `c6blink` and `rxdrv` carry probes for it.

### Ending the system by a reset (`arch_reboot`)

`int arch_reboot(uint32_t outcome)` (`arch/include/kickos/arch/arch.h`) is the chip's half of
`kos_shutdown`'s two reset outcomes, `KOS_SHUTDOWN_REBOOT` and `KOS_SHUTDOWN_BOOTLOADER`. It is
always compiled: a chip defines it in the member its link always pulls (the chip file). An
ARMv6-M/v7-M/v8-M part resets through SCB AIRCR.SYSRESETREQ by default
(`arch/arm/common/arch_reboot_default.cc`, `kickos::arm::system_reset_request`, which writes the
rest of AIRCR's low half-word back as read); any other arch's fallback (`arch/seam_defaults.cmake`)
answers every outcome `-KOS_ENOSYS`, which is what the sim answers. The resets in the tree: RP2040
the watchdog, RP2350 the bootrom `reboot` entry, the arm64 `virt` machine PSCI SYSTEM_RESET, the
i.MX 8M Plus WDOG1 software reset, both RISC-V `virt` machines the test finisher's reset word, the
ESP32-C6 LP_AON HP-system reset, the ESP32 RTC_CNTL system reset, the RX72M SWRR and q35 the ICH9
reset control register. Only the RP2040, RP2350 and i.MX RT1062 have a bootloader entry.

A backend answers `-KOS_ENOSYS` **before changing anything** for an outcome it has no entry for,
including a ROM whose table lacks the function, because the caller keeps running. Past that point
it masks interrupts and does not return: once it has asked the hardware it waits a bounded time for
the reset to land (`kickos::arch::reset_settle`: 2^24 spins of an empty loop, a count and not a
time, so its length follows the core clock), and a REBOOT or BOOTLOADER request whose reset
does not land, or whose ROM call returns, is reported once and halts the system
(`kickos::arch::reboot_failed`, `arch/common/arch_reboot_tail.h`). That tail ends in
`arch_shutdown`, never in `kfault_terminate`, which applies the terminal outcome and would re-enter
`arch_reboot`. A bootrom routine runs on a stack reserved for it (`kickos_rp_rom_call`,
`arch/arm/chip/rp2xxx/rom_call.S`), since its depth is in no call graph; the trap red-zone gate
charges the trampoline's push alone.

The kernel admits the call (`AUTH_SYSTEM`, and `AUTH_BOOTLOADER` for the bootloader) and drains its
console ring and the UART FIFO before it, so a byte cannot outrun the reset. An emulated machine's
reset is witnessed by `<board>_reboot_reset` (`tests/integration/check_reboot.sh`): `rebootdemo`
asks for it, so the image boots again and asks again until the bound. A USB console goes dark at a
bootloader handover: the bootloader owns the port. A reset ends every node of an AMP partition, so
only the node `KICKOS_AMP_RESET_OWNER` names (Kconfig, beside the partition's other facts, node 0
unless stated) admits a reset, a bootloader entry or a terminal outcome other than halt; every
other node refuses them `-KOS_EPERM` and halts on its own, and the partition build refuses
`bootloader` granted on it (`partition.bootloader`).

**The terminal outcome.** `kos_terminal_outcome` sets what a panic or a fault the
system does not survive does, and the last call stands; an ordered end does what it asks and reads none of it.
`kickos_terminal_outcome_apply` (kernel.h) hands the chip to it and returns where it is unset,
halt, a word whose two halves disagree, or an outcome the chip lacks. Every `kfault_terminate` a
port defines calls it after its own drain and before it stops the core; the software fault reporter
ends through `kfault_terminate` (ruled 2026-11-25), so a run it ends never reports success.

**The terminal panic stops the kernel's other cores, within a bound.** Above one kernel core,
the fallback `kfault_terminate` (`arch/common/kfault_terminate_default.cc`) calls
`kickos_doorbell_halt_peers` after the terminal outcome and before it takes the LED back. The
halt raises the doorbell to every other core of this kernel. Each core it can reach stops in
its doorbell service, masked and for good, and a core spinning masked for the kernel lock
services the doorbell too. The halter waits until each reachable core has stopped, for 5 s at
most (`PEER_WAIT_NS`, `arch/include/kickos/arch/doorbell_protocol.h`), or for 2^24 reads of a
clock that has not moved since the wait began. Past that bound the blink starts anyway. Its
limits:

- A core that does not service its doorbell within 5 s, one wedged with interrupts masked for
  example, keeps running and may drive the LED's pin during the blink.
- A core that has not yet reached its park is not waited on; it stops when it reaches it.
- Two cores that panic together do not wait on each other: the second one to claim the halt
  stops where it is.
- It stops this kernel's cores only. The other nodes of an AMP partition run on, and are told: a panic,
  a terminal fault and an ordered shutdown all tell them before the core stops, so a port that ends in
  `kpanic_enter`, `kpanic_enter_unlocked` or `kickos_terminate` owes nothing for it
  (`ipc-call-reply.md`, *A node that stops*).
- `arch_shutdown` stops its own node. On an emulator whose exit ends every node, it stops its core alone
  while `kickos_amp_peer_runs` answers that another node runs, so the last node ends the machine.
- A port that defines its own `kfault_terminate` for a kernel above one core owes the same call.
  The shutdown dead end (`arch/common/kfault_terminate_shutdown.cc`, for a chip whose fault ends
  the emulator) halts no core: `arch_shutdown` ends the whole machine.

### The critical section (`arch_irq_save`, `arch_irq_restore`)

`IrqLock` is `always_inline` and says why, so whatever these two cost is paid at every
acquisition. **A port may take either half inline**: ship
`<arch>/include/kickos/arch/irq_inline.h`, define the body there as a
`static inline __attribute__((always_inline))`, and set `KICKOS_ARCH_IRQ_SAVE_INLINE` or
`KICKOS_ARCH_IRQ_RESTORE_INLINE` for the half taken. `arch.h` declares only the halves no header
took, and the arch unit defines exactly those. A port may also ship no such header at all, which
is what `sim` does.

**Two conditions decide a half, and both are refusals, not preferences.**

1. **The body must be a couple of instructions.** Inlining trades a call for a copy at every
   site, so a body with a branch or a read-modify-write costs more flash than the call it
   removes. RXv3 `arch_irq_restore` has to splice the IPL field back into a read-back PSW, so
   it stays out of line. The sim's pair is a `sigprocmask` and stays out of
   line whatever its size.
2. **The body must need nothing from the arch's private register headers.** `regs.h` is
   arch-internal and is not on the porting include path, so a value the inline body needs has
   to have its single home on the public arch include path -- and hoisting a register-band
   constant there to inline one body is the wrong trade. That is the second reason
   the RXv3 pair (`PSW_IPL_MASK`) stays out of line. ARMv7-M's `arch_irq_save` writes its one
   value as a literal, which `arch_armv7m.cc` checks against `PRIO_LOCK_BASEPRI`.

**Guard the header on the compiler's own ISA predefine.** A host unit fixture can carry an
arch's include directory while answering this seam with a definition of its own
(`tests/unit/mapfence`), and an unguarded header collides with it. Outside a real compile for
that ISA the header must define nothing, so the seam falls back to the declaration and the
fixture's definition links.

**SET THE MARKERS BEFORE THE HEADER INCLUDES `arch.h`, NOT AFTER.** `arch.h` reads them to decide
which halves it declares, so a marker set after that include arrives too late: the out-of-line
prototype is already declared and the `static inline` definition below it is then a
`declared 'extern' and later 'static'` error. The header includes `arch.h` for
`arch_irq_state_t`, so the order inside it is markers, then the include, then the bodies.

### Compare-and-swap at both levels (`kickos_user_cas`, `arch_cas_u32`)

A port owes two compare-and-swaps on a 32-bit word, each ordered as acquire and release against
the threads of its kernel instance. On armv6m, rxv3 and v7-M, whose instances run on one core,
program order gives that and the routines carry no barrier, so nothing outside the instance, a DMA
master or another instance's core, is promised an order there. The user one is `kickos_user_cas` (`kickos/sys/user_cas.h`), a hand-written routine in
`user/src/arch/<arch>/user_cas.S` (`user_cas.cc` on the sim) linked into `libkickos_user.a`; every
uncontended `kos_mutex_lock` and `kos_mutex_unlock` is one call of it (`user/src/mutex.cc`), the C
library's locks included. The kernel one is `arch_cas_u32` in the arch's
`kickos/arch/atomic_cas.h`.

**The kernel's is inline, never a builtin.** A `__atomic` or `__sync` builtin compiles to a call
of a libgcc or libatomic helper on some targets (`__aarch64_cas4_acq_rel` on armv8a without LSE),
which is app text on a split image, and no kernel twin exists. `tests/static/check_kernel_got.sh`
refuses any `__aarch64_cas`, `__aarch64_swp`, `__aarch64_ld`, `__atomic_` or `__sync_` reference in
the kernel, arch and chip archives wherever the image is split. A kernel that runs on one core
includes `kickos/arch/atomic_cas_masked.h`: a load, a compare and a store with interrupts masked.
An arch whose store can be lost (armv8a, rv64imac, lx6 above one core) writes one attempt,
`arch_cas_u32_once`, and includes `kickos/arch/atomic_cas_bounded.h`, which makes at most
`ARCH_CAS_U32_STORES` attempts (8) and then answers false with `*expected` unchanged. It is called
under the kernel lock on a word user code can write, so a word another core keeps writing must
not hold that lock; its caller retries with the lock dropped. The host unit test
`tests/unit/atomiccas` holds the sim's form, the masked one and the bounded loop to the contract:
the store lands only on a match, a miss hands back the held value, and a store lost at every
attempt ends the call at the bound with the word unchanged. Its kernel caller is
`WordAccess::cas` (`kernel/include/kickos/word.h`), which reaches a user word through
`arch_aspace_acquire`'s alias on a translating backend and at its address elsewhere, on a word
`word_open` has admitted.

**The return obligation** (`user-cas-fails-across-a-return` in `invariants.md`): a user sequence
interrupted between its load and its store must fail its store when the kernel ran anything
before resuming it, and no interrupt handler writes a lock word. The masked kernel form is correct
only because of the first clause. How each arch meets it:

| arch | user routine | the return |
|---|---|---|
| armv8a | LDAXR/STLXR, no LSE | nothing owed: an exception return clears the local monitor (DDI0487 B2.12.4), and every resume is an `eret` |
| armv7m, ARMv8-M | LDREX/STREX, LDAEX/STLEX on v8-M Mainline | a `clrex` on every resume of another thread (PendSV, the IPC fastpath, the contained resume), beside exception entry clearing the local monitor (DDI0403E A3.4.4) |
| rv32imac, rv64imac | LR/SC | an `sc` to the frame's pc slot on `.Lrestore`, storing that slot's own value: xRET need not clear a reservation (privileged ISA 3.3.2), and a reservation may be wider than the word |
| lx6 | `wsr.scompare1`, S32C1I, ATOMCTL at RCW; no MEMW in either form, since S32C1I is both acquire and release (Xtensa ISA 4.3.13.5) | `SCOMPARE1` banked in the level-1 frame (`F_SCOMPARE1`): a handler taking the kernel lock rewrites it and may return with no switch |
| armv6m, rxv3 | a restartable sequence: load, compare, branch, store | the switcher rewinds a stacked PC in an image's `[kickos_user_cas, kickos_user_cas_store]` to that image's `kickos_user_cas` (PendSV after its PSP checks, SWINT before it restores R14) |
| x86_64, sim | one locked CMPXCHG | nothing owed |

**A restartable sequence has three rules.** The window is ONE routine with two global symbols, the
load at its entry and the store, and the bound includes the store: a stacked PC on the store means
the store has not run. No instruction in the window may overwrite its own input, since a rewound
thread runs it again on the registers the switch restored. Only the deferred switcher may switch a
thread out at a PC in the window: the system-call paths switch one out at its trap instruction,
which the window does not hold, and a fault, wild-stack or kill redirect ends it. Each image
links its own copy of the routine, and its header names the window (`cas_start` and `cas_store`,
`user/src/image_header.c`). The switcher first tests the PC against the span of every image's
window (`g_kickos_ucas_span`, `kernel/task/image.cc`), then walks the image table for the window
that holds it. An unprivileged thread cannot mask instead: `CPSID` is ignored unprivileged on
ARMv6-M, and RX user mode cannot write PSW.I or the IPL.

**Where user mode has no compare-and-swap instruction, the compiler's atomics call
`kickos_user_cas` too.** GCC emits a call to an `__atomic_*` or `__sync_*` routine for a 1-, 2- or
4-byte read-modify-write on armv6m and rxv3, and `user/src/user_atomic.cc` defines each as a loop
over `kickos_user_cas`, a 1- or 2-byte object updated through the aligned word that holds it. They
are atomic against the threads of their kernel instance and no further, and no 8-byte form is
defined. A new arch of that kind adds itself to the list in `user/CMakeLists.txt` that links the
file.

**What QEMU can show.** The `user_cas_switched_out` self-test arm runs two round-robin threads of
one priority through `kickos_user_cas` on one core, sliced at one clock granule, and requires the
word to equal the adds both saw succeed. Its failed compares show only that the threads
interleaved, not that a switch landed inside the window. The rewind witness shows that: a kernel
configured with `KICKOS_WITNESS_REWIND` (armv6m and rxv3, refused without the marker only
`tests/integration/check_rewind.sh` passes, its banner saying `witness rewind`) counts each rewind
that moves a stacked PC and answers the count through `KOS_SYS_WITNESS_REWINDS`, and its
`ucasrewind` image runs the same two adders and requires at least one such rewind and the word
equal to the adds. It is the `<board>_rewind` gate on armv6m: dropping the PC write goes red on the
word, and an upper bound made exclusive goes red on the count. QEMU takes an interrupt at a
translation-block end and the branch ends one, so the store is the only PC in the window a switch
finds there, and a wrong lower bound stays green. rxv3 has no emulator: the same script
judges its RX72M capture ([bench.md](bench.md), *`ucasrewind`*). Nothing here witnesses the RISC-V `sc` (QEMU's trap appears
to drop the reservation), the lx6 bank, nor the armv7m `clrex`.

### Letting an interrupt in (`arch_irq_window`)

Take any interrupt pending now, then mask again. Called with interrupts masked and no lock held,
by a system call whose trap entry masked interrupts its caller ran with: the interrupt nests on the
caller's kernel block, and its exit may switch the caller out mid-call, as it would a privileged
thread. A port whose syscall entry leaves interrupts as they were does not need it: dropping the
lock between two passes is what lets an interrupt in there. Only the translating ports define it
(armv8a, rv64imac and x86_64), each with `KICKOS_ARCH_IRQ_WINDOW` in its `context.h`, and
`kernel/syscall/syscall.cc` refuses a translating build without it. The nested interrupt's frame
must be a resumable context like any other: the syscall's own state saved in memory before its
dispatch, nothing after the dispatch read back from a trap register, and an exit that switches
the caller out resuming it later, on any core, at the instruction after the window.

**An edit of a run whose size the caller chose runs in bounded passes, with a window between
two** (ruled 2026-11-25). The kernel opens one after each granule a call clears, copies or keeps
coherent. It also opens one between the passes of a frame map or unmap, a self-grant, a spawn's
handoff and window maps, and the window unmap and trim a dying thread's exit runs. One pass maps
or unmaps at most 32 pages (`ASPACE_MAP_PASS_PAGES`, `kernel/include/kickos/aspace.h`), and takes
or gives back at most 32 table frames (`ASPACE_TABLE_PASS_FRAMES`). A map takes every table it can
need before it maps its first page, so a shortage refuses it before anything is mapped. That count
covers the range's whole span, the tables already built included, and a create counts by a bound
over any placement, so either may refuse a map that would have fit. A caller cancelled or killed
mid-call dies at the next window, and what its map had done is undone in the same bounded passes.
The bound is one pass's work, not a time: no per-arch figure is measured.

**The frame pool is a buddy allocator.** A translating chip states its frame pool as
`__kickos_frame_pool_start/_end` (and `__kickos_frame_pool_delta`), or answers
`arch_frame_pool_bounds` itself. The kernel runs a binary buddy allocator over it
(`kernel/include/kickos/frame.h`), whose record takes the pool's last frames.

**An interrupt already signalled to the core must be taken before the re-mask.** armv8a puts an
`isb` between `msr daifclr` and `msr daifset`; x86_64 puts a `nop` behind `sti`, whose shadow
holds recognition off until the next instruction ends; rv64imac puts a `nop` between
`csrsi sstatus` and `csrci`, an instruction boundary with SIE set, and a hart that takes the
interrupt later than that, as the privileged specification allows, takes it at a later window.
None waits for one still on its way from the interrupt controller, which a later window takes,
so the masked span between two windows is the work between them plus that delivery delay, and
on rv64imac whatever delay the core adds. The trap red-zone gate prices the
nested interrupt as its own class at the deepest call into this function (`at=` on its class
line in the arch's `<arch>_trap_stack.h`).

### Which core am I (`arch_cpu_id`)

**A single-core port does nothing here.** At `KICKOS_NUM_CORES` 1, `arch_cpu_id()` is a MACRO
expanding to the literal `0u` (`arch/include/kickos/arch/arch.h`), so no symbol exists, no call is
emitted, and a single-core image is byte-identical to one with no such seam at all.

**It is a preprocessor fold and not an inline on purpose.** An `inline` returning 0 would rely on
the optimiser, and this tree has already measured GCC out-lining an `always_inline` candidate at
`-Os` (`system/include/kickos/sys/atomic.h` records it). An `#if arch_cpu_id() != 0` beside the macro pins the
property, so softening it to an inline or a call fails the build rather than silently costing
the byte-identity.

**A multi-core port raises `KICKOS_NUM_CORES` in its defconfig and DEFINES the function.** There is
deliberately no `arch/common/` fallback member on that arm, following `arch_reserved_blocks`: a
port that raises the knob and ships no definition gets a LINK ERROR, never a kernel that quietly
believes every core is core 0. The knob is an ordinary Kconfig int, so it reaches C through the
generated `kickos/board_config.h` like every other provisioning integer and needs no CMake edit.

The kernel's per-core state is the instance's `PerCore` cells (`kernel/include/kickos/instance.h`),
one per kernel core, reached through `Kernel`'s accessors. Where an arch needs a per-core block of
its own it declares it, on the same two-arm shape: armv8a's
`struct armv8a_percpu` (`arch/arm64/armv8a/include/kickos/arch/percpu.h`) is reached by an
accessor that folds to the array's first element at one core and reads TPIDR_EL1 above one.
That block is the arch's and not this seam's, the register it is reached through being A64's.

### The clock a thread reads itself (`KICKOS_CLOCK_USER`)

Where `KICKOS_CLOCK_USER` is set, `kos_monotonic_now` (`user/src/syscall_stubs.cc`) reads the counter
`arch_clock_now` reads, in user mode, and makes no kernel entry. Everywhere else it is the
`KOS_SYS_MONOTONIC_NOW` call. The kernel answers that call on every board, so a raw call and the user
read both stay available where the knob is set.

| arch | opened on every core at bring-up | the user read |
|---|---|---|
| armv8a | `CNTKCTL_EL1` written whole to `EL0PCTEN` (`kickos_armv8a_percore_init`) | `CNTPCT_EL0` times `1e9 / CNTFRQ_EL0` |
| rv64imac | `scounteren` written to `TM` alone (`kickos_rv64_init`) | the `time` CSR times `1e9 / KICKOS_CHIP_TIMEBASE_HZ` |
| rv32imac, chip `virt_rv32` | `scounteren.TM` beside `mcounteren` where `misa.S` is set (`kickos_rv32_init`) | `rdtimeh`, `rdtime`, `rdtimeh` until the high halves agree, times `1e9 / KICKOS_CHIP_TIMEBASE_HZ` |
| x86_64 | `CR4.TSD` cleared (`ring3_cpu_init`) | `lfence; rdtsc`, scaled by the rate `KOS_SYS_CPU_CLOCK_HZ` answers |
| sim | nothing | `clock_gettime(CLOCK_MONOTONIC)` |

What a port that sets the knob owes:

- **Every core opens the read before it runs a thread.** A core that skips it ends the first task
  that reads the clock there. A register whose reset value is UNKNOWN is written whole, never
  ORed: a stray `CNTKCTL_EL1.EL0PTEN` would hand user mode the kernel's own timer.
- **The user read is the kernel's arithmetic on the kernel's counter**, so the two agree to the
  nanosecond. The rate comes from a register user mode can read (`CNTFRQ_EL0`), from the chip
  description (`timebase: { hz: ... }` in `chip.yaml`, generated as `KICKOS_CHIP_TIMEBASE_HZ`), or,
  where only the kernel knows it (x86_64 measures the timestamp counter at boot), from
  `kickos_clock_seat`, which `kickos_task_start` runs in each space before the image's startup, so
  no app code reads the clock unseated.
- **The routine is C++ with inline assembly**, never a `.S` of its own, so
  `check_trap_redzone.sh` reads its frame from the compiler.
- **An arch selects the knob in `arch/Kconfig`**; a chip whose arch does not, but whose core
  offers the read, selects it itself (`CHIP_VIRT_RV32`, whose QEMU CPU has S-mode). A part whose
  only clock is a peripheral behind the MPU keeps the call.

What a caller sees: the same values at the same resolution. The read is no death point of a
`kos_thread_cancel`; a `kos_thread_kill` still ends a thread that only reads the clock. The
counter becomes readable by every thread on those cores, and the kernel trusts nothing a user
read answers: every timeout it takes is relative.

The selftest witnesses both halves: `user_clock_agrees` brackets a raw `KOS_SYS_MONOTONIC_NOW` between
two `kos_monotonic_now` reads on every kernel core, pinned there, and `clock_after_kill` shows a
thread with a cancel pending running past the read where the knob is set and dying at it where it
is not.

### The core a thread reads itself (`kos_core_current`)

Above one kernel core, `kos_core_current` reads a register the kernel seats with the core's index
once per core at bring-up, where the arch has one user mode can read and not write:

| arch | seated at bring-up | the user read |
|---|---|---|
| armv8a | `TPIDRRO_EL0` (`kickos_armv8a_percore_init`) | `mrs tpidrro_el0` |
| x86_64 | `IA32_TSC_AUX` (`ring3_cpu_init`) | `rdtscp`, the index in `ECX` |

Every other arch keeps `KOS_SYS_CORE_CURRENT`, and at one kernel core the stub answers 0. RISC-V
offers user mode no per-hart register that would not have to be stored on every switch. On x86_64
the floor requires RDTSCP (`floor_x86_64.cc`), so the emulated model carries `+rdtscp` and
`x86_64_x1_floor_rdtscp` boots it without, to be refused. As with the clock, every core seats its
register before it runs a thread, the read is no death point of a cancel, and the answer is stale on
return by contract. The selftest's `pin_places` pins a worker on every core and compares the user
read with the kernel's.

### What EL0 reaches on armv8a (`SCTLR_EL1`, `MDSCR_EL1`, `PMUSERENR_EL0`)

Each of the three resets UNKNOWN, or holds what a boot stage before the kernel left, so the
kernel writes each whole and never ORs into it. The boot path writes `SCTLR_EL1` as
`SCTLR_EL1_VALUE` (`arch/arm64/common/vmsa.h`), and each secondary core takes the boot core's
whole value. `kickos_armv8a_percore_init` (`arch/arm64/common/arch_arm64_a53.cc`) writes
`MDSCR_EL1` to `TDCC` alone on every core, and `PMUSERENR_EL0` to zero where `ID_AA64DFR0_EL1`
names an architected PMU.

What that leaves EL0: `wfi` and `wfe` (`nTWI`, `nTWE`), `CTR_EL0` reads (`UCT`), cache maintenance
by VA (`UCI`) and `DC ZVA` (`DZE`). What it does not: `DAIF` (`UMA` clear), the PMU counters
(`PMUSERENR_EL0` zero) and the debug comms channel (`TDCC` set), each of which traps. A debug
enable left in `MDSCR_EL1` would reach EL1, and the PMU and the debug comms channel are per core,
shared by every task. On the i.MX 8M Plus the EL3 handover also writes `MDCR_EL2` before it drops
to EL1, since its trap fields reset UNKNOWN (`arch/arm64/chip/imx8mp/startup.S`).

### One kernel over several cores, or one kernel per core

One kernel image over several cores needs six properties. An arch states the first three in
`arch/Kconfig` and a chip the last three, and a shared kernel on a part that lacks one is refused at
configure.

1. Coherent memory for kernel state, with no software maintenance: by hardware, or because no cache covers
   that memory.
2. An exclusion primitive between cores.
3. A cheap identity per core.
4. An interrupt from one core to another.
5. Cores a thread can run on alike.
6. A controller that can send a line to one core.

An MMU is not on the list, and neither is the way a secondary core is started. The kernel could run
without the sixth, and is declined there: when every core takes every line, a line granted to one core is
only a line the others mask, and the lock needs a second one for interrupts.

| part | verdict | why |
|---|---|---|
| Cortex-A53, RV64, x86_64 | shared kernel | all six |
| ESP32 (LX6) | shared kernel | all six, with kernel state in internal SRAM: the caches cover external memory only. `ATOMCTL` must select the bus transaction or the lock excludes nobody, so the boot writes it and reads it back |
| RP2040, RP2350 | one kernel per core | no sixth: both cores receive the same lines (RP2040 datasheet 2.4.1.3). Other systems do run one kernel over both cores |
| ESP32-C6 | one kernel per core | its two cores differ |
| i.MX 8M Plus, A53 and M7 | one kernel per cluster | different instruction sets |

One kernel per core needs none of the six. Such a node runs an image of its own, built as that node, so
what belongs to the partition (how many nodes, which core carries one, where the shared window lies) must
never be read out of what belongs to the image (its core count, its base). The mistake is right on node 0
and wrong on every other, and only two live kernels show it.

### Starting the other nodes (`arch_amp_release_peers`, `kickos_amp_node_absent`)

Node 0 starts every other node, before any thread exists. It first looks for that node's image, since node 0
can be loaded alone, and calls `kickos_amp_node_absent` for each one it does not find, ahead of the first start:
a node that runs reads those notices once, as it boots. What it looks for must be a fact of the image, and must
not outlive the image:

| chip | what node 0 reads | what the memory holds without the image |
|---|---|---|
| `virt_arm64` | the magic of the image header, with the MMU off: the tables map no other node's slice | QEMU's memory, zero |
| `virt_rv64` | the mark an RV64 or C6 node's image begins with (`amp_mark.ld.h`), in machine mode, ahead of the PMP entries that close the slice | QEMU's memory, zero |
| `cv1800b` | the same mark, erased once read | DRAM, random at power on, what the last load left after a reset |
| `esp32c6` | the same mark, erased once read. The ROM loads both nodes again at each reset | SRAM, random at power on, what the last load left after a reset |
| `rp2350` | the node's vector table: a stack in its RAM slice, an entry in its text slice | flash, 0xFF once erased. A node 1 flashed earlier and never erased is still an image there, and is started |

### The cross-core doorbell (`arch_ipi_send`, `arch_ipi_wait`, `arch_ipi_answered`, `arch_ipi_raise`)

**A port of one core owes nothing here:** at `KICKOS_NUM_CORES == 1`, and outside an AMP partition, both are
EMPTY MACROS that consume their argument, so no symbol exists and no image carries the seam. The argument is a bitmask of core indices; 0 names nobody.

**Two calls and not one, from the first line.** A doorbell that can only be fire-and-forget
cannot express a rendezvous, and a rendezvous is what a TLB shootdown is on an architecture with
no broadcast invalidate. So the send is separate from the wait, and an initiator pokes every
target once and then waits once.

**A node of an AMP partition with an image of its own has the send alone.** Nothing on it waits for a
peer, so there is no answer: `arch_ipi_send` is `kickos_doorbell_raise`, and the far side runs its
payload service. Two obligations follow for its backend. The raise makes every
earlier store visible before the peer wakes. The handler clears or acknowledges the raise, and that is complete before the
service reads anything.

**`arch_ipi_answered(cores)` reads the rendezvous back without waiting**: whether every core in the
mask other than the caller has answered the caller's latest send. It is the shared protocol's, so
a port running `arch/common/doorbell_protocol.cc` supplies nothing for it.

**A reschedule is a third member, `arch_ipi_raise(cores)`, and owes no answer.** Above one kernel
core it is the part's bare raise over the mask, the calling core's own bit included, with no
request cell bumped, so no target owes the service body anything and nothing waits. The kernel
publishes what the raise means as a cell before it raises (`klock_resched_ask`), which is how the
vector tells a reschedule from a rendezvous. A raise a core makes on itself under its own mask must
stand until the unmask, and a poll that finds no request owed must leave the part's pending state
alone, so a raise it cannot see is taken at the unmask. At one kernel core it is an empty macro.

**Three obligations that no test names when they are missed:**

- The kernel lock is released inside the switch, by `kickos_switch_unlock`. A backend whose switch does not
  call it takes the lock into its idle wait, every other core spins, and the image hangs without a word.
- A poll that clears a cause several sources share must serve every one of them. A raise it absorbed has no
  second notice, and a device's driver then sleeps for good.
- A raise against a masked target must stay pending until the unmask. A part that drops it cannot implement
  the doorbell.

**A broadcast architecture's TLB maintenance does NOT go through this pair.** A64 invalidates and
waits with two instructions and no far-side code at all, so the translation maintenance inside
`arch_aspace_map`/`arch_aspace_unmap` stays a local sequence. Where a port DOES need the far side
to execute, its handler takes no kernel lock and the lock's own acquire loop services a pending
doorbell, or an initiator holding the lock waits on a core spinning to take it.
`tests/integration/check_smp_doorbell.sh` witnesses that coupling on a kernel built with
`KICKOS_WITNESS_DOORBELL`, whose primary drives every peer into the acquire loop and raises at it;
a production kernel runs no such check.

**Every removal goes through the pair all the same, and a MAP owes it too.** A TLB invalidate
leaves two things on a peer. It may keep executing instructions it has already fetched until it
takes a context synchronization event of its own, and no A64 operation causes one on another PE,
so that barrier sits in the far side's service body. And inside a system call, which runs masked,
it may hold `arch_aspace_acquire`'s alias of the removed leaf's frame, or be walking a table the
edit detached, while that frame or table goes back to the pool once the edit returns. The far
side answers only where it unmasks, so the wait is what keeps the kernel's own copy out of a frame
its task no longer holds. The rendezvous is therefore owed wherever a leaf in a space a peer has
installed is removed, or a table detached, which includes the removal inside a map:
break-before-make clears the old leaf before it writes the new one, so replacing a leaf is a
removal that happens to be followed by a write. The peer set is sampled BEFORE the edits, being
derived from the space's identity, exactly as `arch_aspace_destroy` samples it.
x86_64 holds to the same rule through its CR3-reload rendezvous: a removed leaf or a detached
table owes it, a map over pages nothing mapped owes none, since no core caches an entry whose
present bit is clear (Intel SDM Vol 3, section 5.10.4.3).

### A line follows its claimer (`arch_irq_route`, `arch_irq_line_core`)

**The kernel routes a line to the core that claimed it, and routes it nowhere at its last
release.** Above one kernel core a claimer is pinned to the core it runs on, the claim being
refused otherwise, and every thread that waits on, acks or discards the line is pinned to that
same core: a thread handling a line does not migrate, so the core a backend is handed is the one
every later touch and wake of the line happens on. `irq_claim` calls `arch_irq_route(line, core)`
with the claimer's own kernel core index, after its last exit that can fail, and the release of the last capability naming the line
calls it with `KICKOS_IRQ_ROUTE_NONE`. The line is masked across both calls: a claim leaves it
masked until the first wait or ack arms it, and the release masks it BEFORE it drops the route, so the
mask reaches the core the old route names.

**After a route, every raise of that line is taken on that core, an `arch_irq_inject` from any
core included.** Where the raise is software, as for rv64imac's and the LX6's injected lines, an
injection on another core is posted to the routed core and raised there through the doorbell. An
rv64imac device line is a PLIC source, enabled in the routed hart's context alone and so claimed
there.
`KICKOS_IRQ_ROUTE_NONE` returns the line to its UNROUTED state, the one it had before any claim,
so a later claim routes afresh and the kernel's own attach, which never routes, finds the line
where the backend's default puts it: GICv2 core 0, GICv3 the core that unmasks it, the LX6 the
core `kickos_lx6_bind_dev_int` named for a device line and the injecting core for an injected
one, rv64imac hart 0.

**A banked line is the claiming core's own instance.** A GIC INTID below 32, an SGI or a PPI, has
one copy per core and no route: `arch_irq_route` leaves it alone, and a claim of one claims the
claiming core's copy, which is the only copy its pinned waiter can be woken for. A raise of another
core's copy reaches that core's dispatch and is dropped there as taken off the claim core.

**The kernel holds a backend to that.** Above one kernel core `irq_event_isr` drops, before it
masks anything, a raise it takes on any core but the claim core, as one that core held from
before the claim; a backend that delivers a claimed line anywhere else loses the raise. And
`arch_irq_clear_pending`, which the first arm runs on the routed core, must discard EVERY raise
of the line that core holds: its latch, a raise it has taken and not dispatched, and a peer's
post it has not taken yet. rv64imac takes its posts into its row and clears there; the LX6 also
drops the line from its inject latch and hands the other posts it took back to its own doorbell. A
GIC holds nothing in software, its pending state being the distributor's.

**`arch_irq_line_core` names the core whose gating state holds the line**, and
`kernel/irq/irq_route.cc` performs every mask, unmask and clear on that core. A backend whose
gating state is global answers `KICKOS_IRQ_LINE_CORE_NONE` and takes the fallback; one whose
state is per core, as rv64imac's per-hart rows are, answers the routed core, since the ISR masks
a line on the core that takes it.

**A per-core enable is set only on the core the line is routed to.** Above one kernel core the
LX6 arms a device line's INTENABLE bit at its routed unmask alone, never at bind, so when a
route moves the line no other core holds the bit set, and no core has to clear another's.

**The LX6 and rv64imac take the lone-TU route fallback at one kernel core**, rv64imac the
`arch_irq_line_core` one too, so their one-core images carry no route body. A backend whose route
moves more than one
line at once, as a shared LX6 CPU interrupt would, must make that sharing impossible above one
core: the LX6 refuses the second bind at boot.

### Data-cache maintenance (`arch_dcache_flush`, `arch_dcache_invalidate`)

Make this core's writes over a range visible to an observer that does not snoop, and such an
observer's writes visible to this core. A DMA engine on a non-snooping bus is the ordinary case.

**The window of an AMP partition needs none, because its memory type is derived.** It is cached where the
chip file states that the cores of all the nodes see one memory coherently (`data_cache: false`, or
one cluster with `smp: true`), and normal non-cacheable everywhere else, for the kernels' part and
for the tasks' share alike (`kickos_amp_window_type`, `cmake/amp_share.cmake`). No option states it. The
configure refuses a window that must be uncached where the kernel does not translate, where a page
entry carries no memory type, and where the nodes share one image.

A port that lets a node have an image of its own owes three things under `KICKOS_AMP_WINDOW_UNCACHED`:

- its boot tables map the whole window with the non-cacheable type, and nothing else it maps reaches
  the window. `tests/static/check_image_rules.sh` reads the type out of the built tables:
  `arm64_window` in the window's own blocks of both roots' level-2 tables, `rv64_node_map` in the
  kernel window's table, where it also refuses a leaf outside the node's memory. Neither looks for
  another alias of the window, so that part is the port's to hold;
- its `arch_dcache_invalidate` runs before `arch_init`: `arch_amp_shared_zero` drops the lines a
  loader left over the window before it clears it, as `amp_share_clear` does for the tasks' share.
  The address it is given is mapped uncached, and the instruction must drop the line all the same: the
  C906's does by physical address alone (`arch/riscv/chip/cv1800b/cache_c906.cc`);
- its barriers reach a node outside the core's own shareability domains: `dmb sy` in place of
  `dmb ish` on armv8a. RV64's fences name no domain.

`tools/amp/build-partition.sh` refuses to merge two images whose window types differ.

**Concepts, so no line size crosses the seam.** The backend reads its own line size and rounds
the range out to it, which is what keeps a caller from carrying a figure that has to stay in step:
armv8a reads `CTR_EL0` rather than trusting the A53's 64 bytes, because a smaller line anywhere in
the hierarchy would leave lines untouched at 64.

**The invalidate may not discard what sits beside the buffer.** A range whose ends fall inside a
line shares those lines with its neighbours, so the backend CLEANS as it invalidates
(`dc civac` on A64, not `dc ivac`). That costs nothing a caller can measure and removes an
alignment rule no caller would honour.

`addr` is a KERNEL-usable pointer, which is what `arch_aspace_acquire` answers. A range named by a
user virtual address is not one operation on a backend whose physical space is discontiguous, so
the page splitting belongs above this seam.

**There is no `arch/common/` fallback.** A port defines it when its first caller arrives and fails
the LINK until then: a no-op default would report maintenance it never did, which is the one answer
worse than a link error. armv8a cleans the boot-register block for cores that read it with their
caches off. A translating port defines it because the kernel's own view of a frame a task maps
non-cacheable is a cacheable alias (the acquire pair below). x86_64 issues `CLFLUSH` over the
range for both operations, stepping by the 64-byte line the floor requires, then `MFENCE`, which loads do not pass. `kos_ram_alloc` on
a region board cleans AND invalidates each block it has zeroed, through `arch_dcache_invalidate`,
where the arch defines `KICKOS_ARCH_ARENA_DCACHE` in its `context.h`: a mapping of the block
that bypasses the cache then reads the zeroes, and no line of the block is left in the cache to be
read through a cached alias or evicted over what that mapping stores. An arch defining it
therefore provides `arch_dcache_invalidate` as a clean-and-invalidate by address to the point of
coherency over the whole range. A clean alone (`DCCMVAC`) leaves the
lines valid and does not meet that contract. armv7m defines it from the chip file's `data_cache`,
which the generator emits as `KICKOS_CHIP_DCACHE` in `chip_limits.h`, so an armv7m chip stating no
data cache compiles none of this maintenance; the i.MX RT1062 is the one chip in the fleet that
states one. Its `arch_dcache_invalidate` is `DCCIMVAC` by address, and it maintains nothing while
`CCR.DC` is clear.

The same macro makes the kernel's copies into and out of user memory maintain an end the owning
thread's task holds non-cacheable, as the acquire pair below does under translation: the
kernel reaches another thread's block through the cacheable background map, its own regions being
the ones loaded.

It also makes every change of a block's memory type maintained once, before the region takes
effect: a grant that seats a non-cacheable region (a self-grant, a task's window, its data)
cleans the block's lines to memory then drops them, so no dirty line an earlier cacheable use left
is evicted over what the region stores, and a cacheable grant over a block a non-cacheable region
held since its last sync does the same, so no clean line the kernel's reads left is served stale
to the cacheable region. The arena's ownership record carries that debt from the non-cacheable
grant to the next cacheable one (`ram_owner_sync_owed`), so a window or a task's data torn down
with its holder owes it too, and the teardown itself maintains nothing. The task cannot do either
itself, the Cortex-M7's maintenance registers being privileged.

**No masked span of this maintenance, of a translating backend's clear of a reservation or of
its copy of a new space's static data scales with a size a task chose, but for the spans listed
after these bullets.** The worst case each backend runs with interrupts masked:

- armv7m maintains a range by line below the size of the data cache and once over every set and
  way from that size up, so one call runs at most as many operations as the cache has lines: 1,024
  on the i.MX RT1062's 32 KiB cache (256 sets of 4 ways of 32-byte lines), whatever the range. A
  grant and a retype each make one call, and a thread create one, for its stack. A task create makes
  one per memory window, one for its data and one for its entry's stack in one masked span, so up to
  `KICKOS_MAX_THREAD_WINDOWS` + 2 calls: about 6 x 1,024 operations on the RT1062.
- armv8a and x86_64 sync a mapping's frames outside the kernel lock, in the system call that maps
  them (`presync_prepare`, `kernel/syscall/syscall.cc`), one granule at a time with interrupts
  masked and an interrupt window (`arch_irq_window`) after each: at most one granule's lines in a
  masked span, 64 operations at 64-byte lines over 4 KiB granules, however many granules the
  mapping has. The locked pass maintains nothing: it maps only frames this call synced and no
  other call has mapped since, and otherwise sends the call back to sync again. The calls that
  sync are a self-grant, a frame capability's map, and a task create's memory windows and data. The window opens for every caller, a privileged one included. A
  caller told to stop is stopped between two rounds (a cancel) or at a window (a kill),
  privileged or not.
- A copy into or out of a non-cacheable block makes up to three sweeps of what it copies
  (`chunk_copy`: the source before the copy, the destination before and after it), and a message
  is at most `KOS_EP_MSG_MAX` (256) bytes: at most 5 lines a sweep at 64-byte lines, 15
  operations, and 9 lines a sweep at 32-byte lines, 27 operations.
- armv8a, x86_64 and rv64imac clear a new reservation's frames (`kos_ram_alloc`) and copy the
  pristine image of the static data into a new space (a task create, from the image that
  task runs) outside the kernel lock in the same way, one granule
  under the lock at a time with an interrupt window after each, into a run no range names yet
  (`presync_run`). The source, the frames the loader put the image's window in, which no space
  maps, is written once, before any space runs, so the copy is whole however it is interleaved.
  A run the round does not take is freed the same way, a granule a window (`presync_release`). A
  call refused its authority or its out-word stages nothing, and nor does a spawn its arguments
  refuse: its plan and its locked pass share one admission (`spawn_admit`), and only the grant
  list's entries and the pools are left to the locked pass.

Not covered, each running in one masked span that scales with a size a task chose: a mapping's
page-table edit, under the kernel lock, one entry per granule of the mapping; the free of a run
staged by a thread that leaves inside its call, which its exit gives back whole under the lock
(`presync_exit`); a space's release, which frees every frame its ranges and tables hold
(`aspace_release`); a receive's pick of the highest parked sender (`wq_pop_highest`), one scan
linear in the threads parked on the endpoint's send queue; a receive that cannot take a call (no
info word), which refuses every caller queued
ahead of the plain send it takes in two passes over that queue, linear in the threads parked
there; a server's priority recompute at each reply (`thread_effective_prio`), linear in the callers
it keeps unanswered. A region chip's clear of a
new arena block (`ram_block_clear`) is no masked span: it runs outside the kernel lock in the
system call's trampoline, with interrupts open.

Nor is a spawn's default stack cleared in passes, though its size is the build's
(`KICKOS_USER_STACK_SIZE`): a spawn that names no `stack_base` gets a zeroed stack inside its one
locked pass. A translating backend clears every frame of the stack and of its guard page and maps
the stack in that pass (`ustack_alloc`), on every such spawn, a task's entry thread included; a
region backend clears a block it recycles from an exited thread there, and takes a fresh block
from `.bss` already zeroed.

Nor is a new space's startup bounded, though it masks nothing: the first thread of a task that
runs, one a spawn builds included, walks the image's constructors in `kickos_task_start` before
its entry, preemptibly, at its own priority, for as long as the app's constructors take, and its
task's other threads wait for it on the task's libc lock (`task-data-starts-from-its-image`).

**A store into frames whose mapping their owning task is changing may be lost.** From the call's
entry to its return, a store the task's other threads make through one of its mappings of those
frames that is still cacheable, or one the kernel delivers into them, an IPC sender's included,
may leave a line the sync has already passed, and the store can then be lost. The loss stays
inside the owning task's view of its own frames: the sender loses nothing of its own memory, and
no other mapping of the frames can take a store unseen, the call being refused `-KOS_EBUSY`
while another mapping carries another memory type and sent round again by any mapping another
call completes over them. A task that changes the type of its own receive buffer while a receive
is pending on it has raced itself.

**The call completes once its frames stop changing under it.** A record is dropped only by
another call's mapping over a noted frame, and only when that call completes, at the point it
completes and before it delivers a handle: a failed or refused call drops nothing, nor does the
dropping call's own work outside the lock, and a completed call whose out-word then faults still
drops it. The type rule is what makes a late drop safe: a peer's mapping of another type over a
noted frame is refused `-KOS_EBUSY` whichever order the two calls end in, so the drop only spares
the call a round. An unmap
drops nothing either, the mapping it removes having been installed during the call, which
dropped the record when it completed, or been there when the call noted its frames and agreed
on their type; and no free can reach a noted frame, which the caller's own task or capability
pins for the call's life. So every round a call goes back to stands for another call that
completed, and two callers over shared frames cannot hold each other back; a peer that keeps
completing mappings over them can keep one waiting. A task create's parameters and window list are
copied into the kernel once, at its first round, and every round's plan and locked pass read that
copy, so a sibling rewriting them cannot send it round.

Under translation a cacheable mapping over frames a non-cacheable mapping held since their last
sync owes the sync as well (`VR_SYNC_OWED` on the reservation, `FrameRun::sync_owed` on a frame
capability's run), so a task's window, its data and a frame capability's mapping all leave
the debt behind at teardown, which maintains nothing.

### The map editor's acquire pair (`arch_aspace_acquire`, `arch_aspace_release`)

Reach the frame backing one page of a space through a kernel-usable pointer, and release it. A
backend that maps all of physical memory in its high half inlines the acquire to an addition; one
whose physical space is wider than its virtual, or that reaches frames through a fixed set of
windows, does real work and can RUN OUT.

**`ARCH_ASPACE_ACQUIRE_MIN` (`arch/include/kickos/arch/arch.h`) is how many are holdable at once
per core, and a windowed backend sizes its pool for that figure and `static_assert`s against it.**
The figure counts OUTSTANDING CALLS and not distinct pages: two acquires of one page are two holds
unless the backend counts references. The three backends in the tree map all their memory: the
acquire is an addition, the release a no-op, and a frame outside what the kernel maps answers null.

**An alias holds until its holder next unmasks, and no longer.** Nothing pins the frame or the
tables an acquire walked: above one kernel core, an edit of the space that removes a leaf or
detaches a table returns only once every other core that has installed the space has answered the
doorbell, and a core answers only where it unmasks. So the frame of an alias taken under a mask, on
a core that has installed the space, goes back to the pool only after the alias is released, and a
caller holds one across no interrupt window. A kernel copy into or out of a space other than the
current thread's own holds the kernel lock for the whole copy, which is what makes a resident-peer
rendezvous sufficient.

**The acquire takes the access it is for, and refuses two leaves.** The kernel passes
`ARCH_ASPACE_READ` or `ARCH_ASPACE_WRITE`, and the acquire answers null for a page the leaf maps
`ARCH_MAP_DEVICE` and for a write where the leaf does not grant the user write. So a copy that
reaches a page late, after a park, re-proves at its access that the page is still mapped, that it
is memory and that the task may write it, from the walk the acquire makes anyway.

**The acquire names the frame it reached.** A non-null `frame` receives what `arch_aspace_frame_at`
answers for the address, from the acquire's own walk, and it is written also where the acquire
answers null: 0 for a page nothing maps, the frame for a page the backend cannot reach or the
leaf refuses. The kernel
names a user word and reaches it through one walk this way (`word_open`).

**The acquire reports the page's type against the pointer's.** Where the returned pointer reaches
the frame cacheably and the task's leaf maps it `ARCH_MAP_NOCACHE`, the backend says so through the
acquire's `uncached` argument, read from the leaf the walk already holds: armv8a from `AttrIndx`,
x86_64 from the leaf's PAT bits against the ones `ARCH_MAP_NOCACHE` selects, rv64imac from the bits
the chip gives that type. On `virt_rv64` those are zero, it answers false, and there is no alias to maintain.

**A chip says whether a page entry carries the memory type** (`arch_aspace_entry_memtype`): true
on armv8a, x86_64 and `cv1800b`, false on `virt_rv64`, whose entries carry none. An RV64 chip states the
leaf bits of each type in its `boot_layout.ld.h`, and hands them to `kickos_rv64_aspace_boot`. The data
cache maintenance that goes with a type is its own too (`arch_dcache_flush`, `arch_dcache_invalidate`,
`cache_c906.cc`). Where it answers false the
physical address's own attribute is the type, so the kernel admits `ARCH_MAP_NOCACHE` and
`ARCH_MAP_DEVICE` per address (`grant_memtype_at`, `kernel/grant/grant.cc`): only inside one of
the chip file's apertures. A `NOCACHE` self-grant, task block, frame map or memory window over RAM
there answers `-KOS_ENOTSUP`, since the mapping could not carry the type it asks for.

**The kernel maintains the data cache around its access by address through that pointer**: before
it reads or writes it cleans the lines to memory then drops them, so no line fetched through the
alias, speculatively included, is read or merged into a partial-line write, and it does so again
after it writes, so no dirty line of the alias is evicted later over what the task or a device
stores. A cacheable page costs the caller one test. Every change of a mapping's memory type is
maintained the same way through the frame pool's view, before the new leaf is installed: a
non-cacheable leaf drops the pool's zeroes and any dirty line a cacheable mapping left, and a
cacheable leaf over frames a non-cacheable one held since their last sync, a self-grant back to
cacheable or a mapping made after that holder's teardown, drops the clean lines the kernel's reads
left, which would be stale to the cacheable mapping. Bytes that share a cache line with the
copied range are read back and written back with it, so a task that writes them during the
copy from another core races the kernel, as it races a device on any line it shares with a DMA
buffer.

**The figure is what the kernel holds at its deepest, two:** `ep_copy` acquires one end in each
space. `tests/unit/rangecheck` refuses a third hold on every copy it drives and requires the peak
to reach the figure, so a holder that goes deeper, or a figure left above the deepest holder,
fails there. **A caller of the seam owes the other half:** a walk over many pages releases each
before taking the next.

### The kernel cannot reach a user page (`KICKOS_ARCH_UGUARD`, `arch_uaccess_guard`)

Every kernel access to memory a process owns goes through the acquire pair above. A translating
backend whose hardware can enforce that makes a privileged access to a user-accessible page FAULT,
set once per core at bring-up and never lifted, and opts in by defining `KICKOS_ARCH_UGUARD` in
its `context.h` and answering `arch_uaccess_guard()` with the form in force, which the banner prints
on its `uaccess` line. The mechanism is the ISA's: rv64imac never sets `sstatus.SUM`; x86_64 sets
CR4.SMEP and CR4.SMAP on every core, its floor refusing a processor without them (maintainer,
2026-11-25), and writes CR4 whole on every core (`cr4_owned`, `ring3_cpu_init`), an
application processor whose CR4 reads back other than the boot core's stopping the system
(`ap_main`); armv8a has two forms, chosen per core at run time from `ID_AA64MMFR1_EL1.PAN` so one image serves
both.

- **A flag the interrupted code controls must not reach ring 0.** x86_64's RFLAGS.AC lifts SMAP,
  ring 3 sets it with `popf`, and interrupt and exception delivery keep it: IA32_FMASK clears it
  on SYSCALL and the interrupt entry resets RFLAGS (`push $2; popfq`) before any C.

- **PAN (ARMv8.1 and later).** Clear `SCTLR_EL1.SPAN`, whose reset value is UNKNOWN, so every
  exception into EL1 sets `PSTATE.PAN`, set PAN, and read both back. **An exception return restores
  PAN from SPSR, so every SPSR the backend BUILDS for a privileged resume carries the bit**: a
  voluntary switch frame, a privileged thread's first frame, every redirect. armv8a builds them all
  from one word so that no site can drop it; a frame built without it resumes unguarded until the
  next exception, which only the witness's park and fault-exit arms see.
- **The reserved root (ARMv8.0, the A53).** Every entry from EL0 installs an empty, read-only TTBR0
  table under an ASID no space is given, then an ISB; an `eret` whose SPSR names EL0t installs the
  space the per-core `user_ttbr0` cell names, and every EL1 return keeps the empty root. The cell
  starts out holding the empty root, and a part with no ASID width refuses the form.
  `arch_aspace_activate` fills the cell instead of the register, and the sweep owed on leaving ASID
  0 reads the root being left from the cell, since the register at EL1 always holds the empty root.
  `TCR_EL1.EPD0` is not a substitute: it stops walks and leaves the entries EL0 just filled in the
  TLB answering. Costs about 14 instructions per trap; on QEMU each ASID change also flushes the
  emulator's own TLB.
- **The root a core falls back to (`arch_aspace_boot`) maps nothing ring 0 could reach in the low
  half.** PAN polices user-accessible pages only, so a supervisor-only identity map
  installed after boot defeats it silently. armv8a answers the empty root there, the boot identity
  root being used only by each core's own bring-up.
- **Every core of one kernel takes the same form**; a core that disagrees with the boot core
  refuses to come up rather than mix them, since a thread may resume on another core than the one
  that built its frame.

The witness is `tests/integration/check_uaccess.sh`, registered for an arch in
`tests/integration/gates/uaccess.cmake` with the posture its banner prints: a kernel built with
`KICKOS_WITNESS_UACCESS` in a scratch tree of the preset touches a user word from ring 0 on a fresh
entry (a read and a write), after a park, under the fallback root and in the fault-exit stub, and
each must fault with the class the guard gives. That knob makes a read and write primitive of the
kernel, so the configure refuses it without the marker only the gate passes, the call refuses a
caller without the whole authority word, and the banner says `witness uaccess`. A new arch adds its
name, its posture and a `judge_<arch>` reading its own dump.

**The emulator runs both armv8a forms** (maintainer, 2026-10-12: "an emulator that cannot test a
security feature is a liability"). The A53 presets run the reserved root, and `qemu-arm64-a710`
runs the same image with hardware PAN (`boards.md`). A later ARMv8.x protection, such as pointer
authentication, branch target identification or memory tagging, gets its witness on that second
preset.

### Naming the frame behind a page (`arch_aspace_frame_at`)

`arch_phys_addr_t arch_aspace_frame_at(struct arch_aspace* space, uintptr_t va)` answers the
granule-aligned PHYSICAL address the page holding `va` is mapped onto, and 0 where that page is not
mapped. It spends no acquire hold and reads no frame's contents; `va` need not be granule-aligned
and the byte offset inside the granule is not carried, an answer being a frame and not a pointer to
a byte.

**It exists because naming a frame by ARITHMETIC on acquire pointers is only correct where acquire
is an addition, and it fails silently where it is not.** Subtracting two acquired pointers and
dividing by the granule is a stable identity on an offset-map backend; on one windowing a handful
of slots the same small number comes back for every frame in the system, so code comparing frame
identity reports "the same frame" for frames that differ and SUCCEEDS. That is the shape to reach
for whenever a caller wants to know WHICH frame rather than to read one.

### A space's startup (`arch_context_second_arg`)

`void arch_context_second_arg(struct arch_context* ctx, uintptr_t value)` makes a context
`arch_context_init` has just built for an unprivileged thread, before its first switch-in, enter
its entry with `value` as the second argument register (x1, a1, rsi). Every space starts from
the image's pristine data, which no constructor has run over, so `thread_create` enters every
unprivileged thread at `kickos_task_start(arg, entry)` (`<kickos/sys/init.h>`), which runs the
image's startup once per space and then `entry(arg)`; this call is how the real entry reaches it.
Only a translating backend declares and defines it, writing the register's slot of the frame the
context resumes from.

The startup runs on the stack of whichever thread of the space arrives first, so any thread of
a translating board may carry it, and `KICKOS_MIN_STACK_SIZE` must hold it: the unwind-table
registration, the toolchain runtime's constructors and their calls into malloc and the libc
lock. Each translating backend states the measured figure as `<ARCH>_TASK_START` in its
`<arch>_trap_stack.h` and asserts the floor above it; the compose check and the spawn's stack
admission both read the floor, so neither admits a stack the startup would overrun. The figure
is the toolchain runtime's: an app whose own constructors go deeper sizes its stacks for them.

### Privileged register write (`arch_periph_reg_write`)

The other member of the same seam family, and the one for a bus that classifies the
WRITE side **per register** rather than per block. There the window is readable and
mostly writable, but a few registers discard an unprivileged store **silently** -- no
fault, read-back unchanged. `int arch_periph_reg_write(uintptr_t base, uintptr_t offset,
uint32_t value)` (`arch/include/kickos/arch/arch.h`) performs that one store privileged,
reached from userspace as syscall `KOS_SYS_PERIPH_REG_WRITE` (42) via
`kos_periph_reg_write(window, offset, value)`. The call's fourth word is the kind of window
meant, `KOS_WINDOW_DEVICE` here; `kos_port_reg_write` makes the same call with
`KOS_WINDOW_PORTS`, which takes the port path to `arch_port_reg_write`.

An arch with ports also gives `arch_ports_reload`. The kernel calls it under its lock when a running
task takes or gives back a port window. Before it returns, each core has opened exactly the ports of
the thread it runs. On x86_64 a core reloads its I/O permission bitmap in the service of the
translation shootdown's doorbell.

**The `U` / `PV` notation this page uses is the XMC reference manual's, and it is ADDITIVE.**
XMC4700/XMC4800 RM V1.3 front matter, Table 2: `U` = unprivileged mode permitted, `PV` =
privileged mode permitted, and a cell lists every mode that is permitted. So `U,PV` on a
register's `Write` column means an unprivileged store lands, and `Write = PV` with no `U` means
it does not. This is reference-manual knowledge citable from nothing in this tree, which is why
it is stated here: a porter cannot read the seam table below without it. On the XMC USIC channel, RM Table 18-20 marks **exactly three** registers
`Write = PV`: `FDR`, `BRG` and `CCR`. Every other channel register the drivers touch --
`KSCFG`, `SCTR`, `TCSR`, `PCR`, `PSCR`, `DX0CR`, `INPR`, `CCFG`, `TBCTR`, `TRBSR` and the `INx`
push aperture -- is `U,PV`, so an in-window holder reaches it with a plain store. `INPR` in
particular is `U,PV`: an older transcription listed it as a fourth `PV` register and that was a
slip, never measured.

**The two seams differ in what the ABI carries, and that follows from the two reasons a register
lands in the kernel at all.** For `arch_periph_enable` (class 1) the register is OUTSIDE any
grantable window -- SCU, SIM, RCC, AIPS, APM carry authority over peripherals the caller was
never granted -- so the caller names only the BLOCK and the register plus bit are DERIVED from
it: naming them would be naming something the caller has no claim to. For
`arch_periph_reg_write` (class 2) the register is INSIDE the caller's own window and it already
reads that address freely, so withholding the name buys nothing while making the seam a
per-register function on every chip; the caller therefore names `(window, offset)`, its
window by place and the register by its offset inside it. What replaces
the derivation as the bound is the **per-chip allowlist of exact register addresses**, so the
reachable command space is not "the block I hold" but "the specific registers this chip's porter
enumerated inside the block I hold" -- strictly narrower than what a class-1 entry already
grants. That is the rule a new chip's entry is judged against, and the premise it rests on
("already reads that address freely") is only true because the possession predicate CHECKS it;
see the containment paragraph below.

Two backends exist in-tree. `xmc4800` is the real one. The **sim** is the second, and its
purpose is a CI gate (`arch/sim/sim.cc`: `SIM_PVREG_BASE`, `SIM_PVREG_WINDOW`,
`SIM_PRIV_WRITE_REGS`). It models a write-PV-only block over real host pages: a **64 KiB**
window (`0x10000`) at the address the chip file states. The grants and the kernel name it by that
address. The host maps the block wherever it has room, and `kos_window_get` tells the holder where, as on a board that translates. The allowlist has NO
base column -- there is only ever one block -- and one of its two entries sits deliberately BEYOND the
grantable window, reproducing the containment hazard on the host. 64 KiB is the window because every host page size in
practice (4, 16 and 64 KiB) divides it, so "`mprotect` describes this exactly" holds by
construction rather than by the host happening to use 4 KiB pages.
The block is closed at rest like the arena: a thread reaches only the windows it holds, with the
rights its region carries, so an unprivileged store from a task holding none faults
(`selftest`'s `pvreg_unheld`); kernel code and a privileged thread reach the whole block.

Porting a chip means writing the table; the mechanism is already gated there, and six
mutations each came out red on a distinct check: mask widened, silent trim, refuse-and-act,
containment dropped, alignment dropped, wrap dropped. What the host still cannot establish
is three things, and each stays a per-chip MEASUREMENT: the bus PV classification (that an
unprivileged store is silently DISCARDED -- `pvprobe` only), what a chip does with a store to a
block gated or in reset (`pvprobe` again), and any chip's actual mask column.

**The gate is a STRICTER possession predicate** than `arch_periph_enable`'s.
The `KOS_SYS_PERIPH_REG_WRITE` arm (`kernel/syscall/syscall.cc`) first reads the window kind: a
port write leaves for `port_reg_write_call`, and a kind that is neither is `-KOS_EINVAL`. For a
device it finds the region at `place` of the task's window list, the lookup
`caller_device_window` (`kernel/syscall/syscall_mem.cc`) makes (`-KOS_EBADF` for none), then
requires that region to **CONTAIN** the whole word at `offset` (`-KOS_EINVAL` otherwise), compared against the window size so nothing wraps. No
authority bit and no privileged exception. The containment half is not a refinement, it is what
makes the possession check bound anything: matching the base alone lets a 32-byte window
at a block's start reach every register the chip table names anywhere in that block
(MEASURED before the fix -- a holder of 32 bytes at `0x40000000` passed the gate at
offsets `0x40`, `0x1000` and `0x0FFFFFFF`, and at an offset that wrapped 2^32). On the
XMC4800 that was a live confused deputy: a 32-byte window at `0x40030200` covers
`FDR`/`BRG` but not `CCR` at `+0x040`, so a holder that could neither read nor write
`CCR` could have the kernel write it privileged.

**A malformed request is refused ahead of possession.** The offset must be 4-ALIGNED, and a
misaligned one answers `-KOS_EINVAL` whatever the place holds, because it is malformed rather
than unauthorised. `arch_periph_enable` has no offset to bound.

What is deliberately NOT true is that a holder gains the block: the chip carries an
**ALLOWLIST of exact `(base, offset)` pairs** and refuses `-KOS_EPERM` for anything
else. A per-block entry would hand back exactly what the bus classification withholds,
so the granularity is the register, never a range.

**"One register" is not "only the authority the driver needs", so each entry ALSO carries a
per-entry VALUE MASK.** `(value & ~mask) != 0` answers `-KOS_EPERM` **before the store**
(`arch/arm/chip/xmc4800/chip_xmc4800.cc`, `arch_periph_reg_write` against
`PRIV_WRITE_REGS`): REFUSED WHOLE, never trimmed and never read-modify-written, because a
silently dropped configuration bit is the failure class the read-back exists to catch. On
`xmc4800`, `CCR` grants `MODE[3:0]`, `RIEN` and `AIEN` -- 6 bits of 32, with `RIEN`/`AIEN`
deliberate because the SSC engine arms them last -- and withholds `TBIEN`, `HPCEN`, `PM`,
`RSIEN`, `DLIEN`, `TSIEN` and `BRGIEN`. `FDR` grants `STEP` and `DM`. `BRG` grants every
writable field, where the mask withholds only read-only and reserved bits and so buys
little; it is there so no entry carries a blanket word. A `static_assert` pins each
composed grant against the word it must equal, so a field-mask edit in the chip's register
header cannot widen a grant silently.

`pvprobe` shows it on `xmc4800-relax`:

```
[pvprobe] mask refusal: CCR|TBIEN rc=-22 (want -22), pre=0xc001 post=0xc001 unchanged
```

`pre == post` is the load-bearing half: the off-mask bit was not trimmed away and stored
without it, the whole word was refused.

**A tabled block must also be CLOCKED and out of reset, and the backend checks it.** A holder
can call this seam before `kos_periph_enable`. A backend whose tabled block can be gated or held
in reset reads that state from the hardware at the call, after the allowlist and the mask, and
answers `-KOS_EIO` with nothing written. What the store would do otherwise is the chip's: where a
gated block answers with a bus fault, the fault lands in the kernel's own frame and reaches
`kfault_terminate`, whole-system death from one syscall; where the bus discards the store, the
seam would answer 0 for a store that never happened. A chip whose tabled blocks have no gate has
nothing to read.

`xmc4800` is the second kind. Boot releases the console's module alone, and the others stay in
reset until `arch_periph_enable` (RM V1.3 18.10). The manual does not say how a module in reset
or gated answers the bus. Measured on `xmc4800-relax`: a store to a USIC1 register is discarded
and a read answers `0xFFFFFFFF`, both with no fault and no bridge error flagged, with the reset
held, the clock gated, or both. The backend reads the module's bit in `PRSTATn` and `CGATSTATn`
(RM 11.10). `KSCFG.MODEN` is not read: it sits in the caller's own window, and a store made while
it is 0 is discarded too (RM 18.9).

**A caller reads the register back**, since the bus can discard a store silently, and its
comparison masks the fields the hardware drives, such as XMC `FDR.RESULT[25:16]`.

Returns 0, `-KOS_EBADF` (the place holds no device window) or `-KOS_EINVAL` (misaligned, or
the register is not whole inside the window), both decided in the syscall layer,
`-KOS_EPERM` (not on the allowlist, or a value bit outside the entry's mask), `-KOS_EIO` (the
block is clock gated or held in reset), or `-KOS_ENOTSUP` (no backend on
this chip). `-KOS_ENOTSUP`, not 0: a caller reaching for this seam has a
register the bus refuses it, so a success answer would report a store that never
happened. Every failure is a checked errno; nothing here faults.

**The default is NOT a weak symbol** -- and neither is any other seam fallback in the tree.
It is a one-symbol archive member, `arch/common/arch_periph_reg_write_default.cc`, compiled
into every `kickos_arch_*` library. The rule is stated canonically in `arch/CMakeLists.txt`
("Seam fallbacks: the lone-TU rule"), and it is LINKER behaviour that every Unix-like linker
and MSVC `.lib` share, not a language guarantee. A second symbol in that TU would drag the
member in unconditionally and collide on every chip with a backend.

**A chip's definition always wins.** The link scans `kickos_kernel`, then the chip archive, then
the arch one, and takes every member of the chip archive, so a definition no other file
references is in the image as well. A second definition of the same symbol fails the link only
where its own file is linked too: two in the chip archive always do, and one in the arch archive
is silently left out where nothing else needs its file.
The `weak` rule of `tests/static/check_image_rules.sh` refuses a weak symbol that is not on
`tests/static/weak_allowlist.txt`, in any of these archives and in the image.

| Chip | Block | Register | Per-entry value mask | Why it needs the seam |
|------|-------|----------|----------------------|-----------------------|
| `xmc4800` | every USIC channel but the console's | `FDR` `0x010` | `0x0000C3FF` (`STEP[9:0]`, `DM[15:14]`) | RM Table 18-20 marks it `Write = PV` with no `U`; the divider is the whole setting the driver needs |
| `xmc4800` | every USIC channel but the console's | `BRG` `0x014` | `0xF3FF7FDB` (every writable field) | same table row; only read-only and reserved bits are withheld |
| `xmc4800` | every USIC channel but the console's | `CCR` `0x040` | `0x0000C00F` (`MODE[3:0]`, `RIEN`, `AIEN`) | same table row; the mask is what keeps the channel's other interrupt enables out of the grant |

`xmc4800`'s U0C0 (`0x40030000`) has ONE entry and only one, its `CCR` at the same mask, which is
what lets a userspace driver start and stop the console channel. The UART engine needs no interrupt
enable of `CCR`: it is told by the transmit FIFO, whose enable is in `TBCTR`, a register a task
writes itself. The channel's baud and enable stay the kernel's (`usic_uart.cc`), so `FDR`, `BRG` and
every other U0C0 register have no entry, and an absent entry is a refusal rather than an omission, the same
rule as the K64F PIT above.

A porter's in-env check is `periph_reg_write_unheld` (`selftest`, unguarded), THREE arms:

1. A caller holding no DEV window requires `-KOS_EBADF`.
2. A holder of a real DEV window at a base the chip does not table requires a REFUSAL
   that is neither `-KOS_EBADF` (the gate passed) nor 0 (nothing may accept an untabled
   address), so on every board with no backend it pins the default's `-KOS_ENOSYS` at
   runtime. It finds the window **by attempting the create over candidate bases**. On a QEMU
   `virt` chip the window is the RTC's, and there the arm also drives the block's enable and
   disable; a block the discovery found is never gated.
3. The OFFSET BOUND: the same holder asks for an offset that is 4-aligned and that the
   chip table COULD name, but that lies outside the window it holds, and requires
   `-KOS_EINVAL`. `PRW_OFFSET` is 4-aligned so that the arm reaches the bound, and the BASE
   is what keeps the register unnameable.

All three verdicts collapse into one `volatile unsigned char` bitmask, so the added arms
cost no net static RAM.

It reports PARTIAL where no FREE DEV window can be minted: on the host sim, because the
one window the sim admits is the fake register block that `periph_reg_write_mask` holds.
A PARTIAL is `tap::partial`, so the arm reports `ok N - <name> # PARTIAL <reason>` and the
harness prints a `# partial: N` summary. The gate permits partials BY NAME, per board
(`EXPECT_PARTIALS`, threaded from `user/apps/common/selftest/CMakeLists.txt` and checked in
`tests/integration/check_tap_stream.sh`), so a DEV-window-encodability regression on ARM cannot make
every board take the PARTIAL early return and lose the seam's refusal contract fleet-wide
behind a green CI: the boards where it is not permitted go red. Measured: the held arms DO
run on `qemu`/`m3`/`m7`/`m33`/`riscv-mpu`/`microbit`; only `sim` degrades, and there
`periph_reg_write_mask` covers the same ground with the window it holds.

That second case, `periph_reg_write_mask` (sim only), is what puts the allowlist match, the
mask edge, refuse-not-trim and the containment refusal under a gate: it drives the SHARED
`KOS_SYS_PERIPH_REG_WRITE` dispatch arm and the same `caller_device_window`, with only the
table and the store target sim-side. Its containment arm requires `-KOS_EINVAL` and not
`-KOS_EPERM`, which is what proves the refusal came from the kernel's span check rather
than from the chip layer. It does NOT skip when it finds no window: a refusal there is a
regression in the grant path or a drift between its base list and the sim's, so it FAILS.

What no host gate answers is whether the bus DISCARDS an unprivileged direct store, which
is the whole premise of the seam. `user/apps/xmc4800-relax/pvprobe` is the discriminating
probe, running a direct store and a seam store to the same register from the same thread.
**That half ships gate-free** -- no QEMU model classifies a register's write side -- so the
XMC captures are its only evidence.

**That silicon arm is TAKEN** (`xmc4800-relax`, 2026-07-30, one run, one thread, one held
window): the three seam writes read back `exact`, while the same thread's direct stores to
the same `FDR`/`BRG`/`CCR` reported `DROPPED (post == pre)`. Both controls came out right
in the same capture -- `SCTR` (a `U,PV` register in the window) `LANDED` under a direct
unprivileged store, and an ungranted SCU poke faulted (`CFSR=0x82`,
`MMFAR=0x50004648`). Both refusals were taken on hardware too: off-allowlist, which that
capture printed as `-22`, and the unheld window, which it printed as `-1`. The tree answers
`-1` (`-KOS_EPERM`) and `-9` (`-KOS_EBADF`) there. So the seam is not a
no-op and not a widening of the window.

---

## Port contracts behind the invariants

`invariants.md` states what a port guarantees; this section states the mechanism each
backend uses to keep it, where no other section of this guide already does.

### What is N/A per arch

On rv32imac the FP rules are N/A: soft-float, no FP register file. On rv64imac the FP rules
are N/A too (`-march=rv64imac...`, `-mabi=lp64`), the TLS rules are N/A because
`ARCH_RV64IMAC` selects no `ARCH_HAS_TLS` (`arch/Kconfig`), and the deferred-switch band rules
are N/A because the port books a switch requested from ISR context onto the interrupt leg's
own exit, `arch_switch` from thread context completing synchronously.

### Context switch and thread state, per arch

- The frame `arch_context_init` fabricates is byte-identical to the one its first switch-in
  restores (on LX6 the level-1 interrupt frame, not the cooperative switch frame), and the `arch_context` offsets the asm hard-codes are pinned by `static_assert`
  beside the arch's context, never restated as numbers elsewhere.
- armv7m and armv6m bank `CONTROL.nPRIV` per switch in `ctx.npriv` for a context saved on its
  own kernel block; at `KICKOS_KERNEL_STACKS` 1 a context saved anywhere else is saved at its
  resting privilege (`ctx.resting_npriv`), at 0 every save banks the live nPRIV.
  `arch_context_init` seeds both from the thread's resting privilege, and `svc_trampoline`
  restores `ctx.resting_npriv` on return, never a hard-coded nPRIV=1. rx banks `PSW.PM` the
  same way.
- armv7m with an FPU saves the extended FP frame on `EXC_RETURN` bit 4: PendSV pushes
  `{s16-s31}` before `{r4-r11}` and pops them after, so a thread with no live FP context
  carries no FP frame.
- rxv3 saves R1-R15, FPSW, both accumulators and, under `-mdfpu`, the DPFPU file;
  `arch_context_init` seeds the DPFPU reset posture (DPSW=0x100, DECNT=1). Without `-mdfpu`
  (`__RX_DFPU_INSNS__` undefined) the frame has no DPFPU slots, and `arch_context_init` and the
  switcher agree on that shorter layout.
- LX6 enables CP0 for every thread (`CPENABLE` is global), so the cooperative switch banks only
  FCR and FSR and relies on the compiler spilling the caller-saved f-registers; the level-1
  interrupt frame saves f0-f15, FCR, FSR, BR and the MAC16 ACCLO, ACCHI and M0-M3, and every
  `retw` tail onto the switch frame reloads FCR and FSR.
- No return into a thread takes privilege state from thread-writable memory: armv7m keeps
  `EXC_RETURN` in `ctx.exc_return` and armv6m rebuilds it as a constant; at
  `KICKOS_KERNEL_STACKS` 1 both build the trampoline's and the fault exit's frame on the
  thread's kernel block, and armv6m clears a parked frame's IPSR and PC bit 0 (`SCRUB_FRAME`).
  rv32imac builds every U-mode frame on the kernel block; rxv3 keeps PC and PSW in the context
  and kills a thread that issues `brk` or an `int` other than the syscall's.
- x86_64 saves the outgoing x87, SSE and AVX state and restores the incoming one at every switch,
  whether or not the thread used it. Saving on first use was refused: above one core the owner's
  registers must reach memory before it runs elsewhere, which is the same cost, and registers left loaded
  can be read by speculation (CVE-2018-3665). `CR4.FSGSBASE` stays clear: `WRFSBASE` would save about 22
  of 640 cycles and let ring 3 write both bases.
- An unprivileged thread whose entry returns goes through `kickos_user_thread_return` (the exit
  system call), never the kernel's `kickos_thread_return`, which faults unprivileged.

### Kernel entry leaves FP state alone

- x86_64: the kernel half (what `pe_image.ld` claims for the kernel's `.text`, and the probe
  images) is built `-mgeneral-regs-only`; its only vector instructions are XSAVE64 and
  XRSTOR64 on the switch paths and at a core's first thread, and XSETBV and XGETBV in the
  enable. The `x86_64_kernel_vec` rule of `tests/static/check_image_rules.sh` holds it for every
  application image; no check reads the probe images, whose only guard is that flag.
- rxv3: the first-level ISRs are GCC `interrupt` functions, which save R1-R15 only, so no FPU
  or accumulator instruction may run on the interrupt path before the switcher banks them. The
  syscall fastpath banks FPSW, the accumulators and the DPFPU file before its C leaf runs and
  puts them back when the leaf declines.

### The syscall entry, per arch

- At `KICKOS_KERNEL_STACKS` 1 the trampoline moves onto `ctx.kernel_sp` before calling
  anything and dispatches below a continuation header at the block's top (on ARM the two
  argument words, the caller-return and the resume user sp, and on armv7m a limit word and an
  alignment word). At 0 (the no-MPU armv7m boards) dispatch stays on the caller's own
  stack. On the sim the entry is a call, which moves onto the block (`arch/sim/entry.S`). On ARM the SVC handler redirects to `svc_trampoline` in both arms.
- x86_64 makes `KICKOS_KERNEL_STACKS` mandatory: `SYSCALL` loads no stack pointer. The entry's
  first three instructions (`swapgs`, a store of rsp and a load of the kernel stack, both
  through the gs base) dereference no caller-chosen address, run with interrupts off
  (`IA32_FMASK`), and NMI and machine check use interrupt-stack-table slots. The return is
  `iretq`. `IA32_FMASK` clears RFLAGS.AC on `SYSCALL`, the interrupt entry resets RFLAGS
  (`push $2; popfq`) before it calls C, and every frame the kernel builds for ring 0 carries
  AC clear.

### Trap return

Each arch closes the window between staging the return state and consuming it: ARM's
exception unstack is atomic and the trampoline returns by `bx lr`; RX pops PC and PSW in one
`RTE`; xtensa sets `PS.EXCM` before writing `EPC1`; rv32imac restores `mstatus` (MIE=0) before
`mepc` on the ecall-return path, the one path that reaches the restore with MIE=1, and rv64imac
restores `sstatus` before `sepc` and returns by `sret`.

### Interrupt bands and the deferred switch

- A device line's priority is written into the IrqLock-maskable band before the line is
  enabled, since an NVIC priority resets to 0, the highest, and an RX ICU priority of 0 is never
  accepted: armv7m `PRIO_DEVICE` (0x30)
  at or above `PRIO_LOCK_BASEPRI` (0x20), rx `IPL_DEVICE` (4) below `IPL_LOCK` (12), xtensa
  levels 1-3.
- A raise needs no barrier after it: armv7m's `MSR BASEPRI_MAX` (DDI0403E.e B5.2.3, DDI0553B.y
  RXHHC), RX `MVTIPL` and xtensa `RSIL`.
- The deferred switch sits at the lowest active priority and below the lock: armv7m
  `PRIO_PENDSV` (0xF0), rx `IPL_PENDSW` (1), xtensa the level-1 exit.
- `arch_switch` may return before the swap, so the scheduler never assumes the swap happened.
  ARM, RX and rv32imac always defer: they pend an exception and hand the target through
  `g_arch_next` / `g_arch_current`. In an ISR, xtensa stores the target in the core's
  `g_arch_next` and sets `g_arch_switch_pending`, while x86_64, armv8a and rv64imac store it in
  the core's `switch_to` cell and swap at the exception exit. In thread context those four
  switch synchronously, handed `from` and `to`. On a deferring arch `exit_current` parks in
  `arch_idle_wait` until the pended switch lands.
- `arch_in_isr()` is true in ISR context and false in syscall dispatch and in the syscall trap
  on every arch, since the IPC fastpath blocks there: RX bumps its `g_in_isr` counter only in
  the device, timer and SWINT2 dispatchers, rv32imac does not bump on the trap path, and ARM
  reads SVCall as thread context. Above one kernel core it is two reads, so every caller holds
  IrqLock.

### The parked LX6 secondary core

`kickos_lx6_doorbell_park` raises `PS.INTLEVEL` above 0 before its `WAITI` and contains one:
`WAITI` takes the level from its immediate, so an RSIL to 0 ahead of it, or no `WAITI`, wakes
the core on anything or never sleeps. The park is the shared one of
`arch/include/kickos/arch/doorbell_protocol.h`, which `tests/unit/doorbell` runs.

### IRQ dispatch from a doorbell

A software-doorbell dispatcher (sim, rv32imac, rv64imac, rxv3, xtensa) only demuxes the
physical source and calls `kickos_isr_irq(line)`; it adds no masking of its own, since the
handler tier owns masking and a tier-2 binding has no re-arm path to undo it.

### MPU load

- What a switch loads is two records: the image of the incoming thread's task, seven descriptors
  (`ARCH_MPU_TASK_SLOTS`), and the one descriptor of its own stack. Both hold register words, encoded when
  the set or the stack changes and never at a switch. The backend's `mpu_encoded.h` states the hardware
  number of the stack's slot, `ARCH_MPU_STACK_SLOT`: where the number decides an overlap it is the one that
  loses, so 0 on PMSAv7, above the chip's fixed rows, and 7 on the PMP. The task's take the other
  numbers in order.
- `kickos_arch_mpu_load(image, stack)` writes them, every descriptor at every call, whatever the unit holds,
  so a switch takes the same time whoever ran before. It ends with what the core needs for the set to be in
  force before the return to the thread.
- An arch with a region unit installs the incoming context later than `arch_switch`, and defines
  `KICKOS_ARCH_SWITCH_LANDS_LATER`, because the kernel loads the regions only where the switch lands.
- The switch path never calls it. It calls `kickos_switch_landed` with the context it installed, and the
  kernel loads the regions of that context's thread: until the registers are swapped the outgoing thread
  still runs, and under the incoming set it would fault on its own stack. A newer booking may have moved
  the scheduler's current thread by then, which is why the landed context decides.
- A call that changes the running thread's own set (a self-grant) loads it at once. A switch booked behind it
  keeps its own regions, as nothing was recorded for it.
- Both run with interrupts off, or an interrupt meets half a set. The load has no mask of its own.
- What the unit needs once is done at boot, before the first load. PMSAv7 is enabled there, with every slot
  above the chip's fixed rows disabled (`kickos_arm_mpu_init`), and so are the SYSMPU and the RX MPU. PMSAv8
  is off until the first load, and off during each one.
- The load reaches the calling core's unit alone, and `kernel/time/time.cc` refuses the build of a kernel of
  several cores on an arch that defines `KICKOS_ARCH_SWITCH_LANDS_LATER`: a port of such a chip first has a
  grant load the unit of each core that runs a thread of the task.
- The sim's load is `mprotect` calls. Its `arch_switch` opens the whole arena, as the swap runs on both
  threads' stacks, and the load closes it, or the return of the system call the thread is in.
- Each region backend refuses a part too narrow for a full task set and a stack: PMSAv7 and PMSAv8
  at boot, RXv3 at build.

### Thread-local storage in kernel code and on the boot path

- No privileged archive (`kickos_kernel`, `kickos_arch_<arch>`, `kickos_chip_<chip>`,
  `kickos_lib`) contains a thread-local access: the thread pointer belongs to the unprivileged
  thread. `tests/static/check_no_privileged_tls.sh` reads relocations and undefined TLS entry
  points on every cross board.
- From reset to its first switch-in a core's thread-pointer register names no TLS block, so
  the boot path reads no `thread_local` and calls no reentrant libc (`Reset_Handler` calls no
  libc; unwind tables are registered by each image's startup). On lx6 the read faults before
  the console exists and the watchdog resets in a loop. Only a boot on the board shows it: under
  an emulator the read finds memory and passes.
- On a masking arch an exempt idle's thread pointer lands in a neighbour's block, so idle
  there reaches no `thread_local` and no `__getreent`.

### Linker-script bounds

Every bound the kernel reads out of the image's layout (`__kickos_code_{start,end}`,
`__kickos_appdata_{start,end}`, `_kickos_heap_{start,limit}`, `__kickos_app_{rom,sram}_{start,end}`,
`__kickos_app_init_array_{start,end}`) is a strong reference through `KICKOS_LINK_BOUND`
(`include/kickos/klink.h`): a window a target does not carve is stated empty
(`arch/common/sections.ld.h`), so a script that forgets one fails to link. Hidden visibility on
each declaration is a separate obligation: on PE32+ an undefined external reference stays
GOT-indirect whatever `-fvisibility` says, and `tools/check-x86_64-no-got.sh` refuses a survivor.
`tests/static/weak_allowlist.txt` holds the exceptions.

### Clock and timer

- Every ns/cycle conversion and the SysTick and baud programming follow the live
  `SystemCoreClock` (or `kickos_rx_timer_hz`). A stateless cache, such as `arch_timer_arm`'s
  `max_delta`, may re-derive itself lazily on a changed clock; the monotonic clock's anchor may
  not: `arch/include/kickos/arch/clk_anchor.h` is written only at a rate edge (`init()` at
  boot, `reprice()` inside `arch_cpu_clock_set`, under the retune's IrqLock, before the clock
  hardware moves), and `arch_clock_now` is a pure read of it.
- The kernel alone records what each core's comparator is armed for
  (`Kernel::timer_armed_ns`, zero at boot); no backend keeps a second copy. `ktime_rearm` skips
  a deadline the cell already names, so every path that leaves the comparator describing
  something else (the expiry, a clock-rate change, any other disarm) goes through
  `ktime_disarm`.
- A disarm clears a request latched while the line was masked: ARM `ICSR.PENDSTCLR`, the RX IR
  flag; rv64imac parks `stimecmp` at all-ones.
- `arch_timer_arm` clamps the delta to the counter's range before the ns*freq multiply.
- A software 32-to-64-bit counter extension (`arch/include/kickos/arch/wrap_extend.h`) needs a
  counter whose overflow latch already reads set when the counter first reads its post-wrap
  value, and its overflow interrupt to run within half a wrap period of the wrap
  (`cycle64-wrap-extend-atomic`).

---

## Minimum hardware requirement

This section answers two questions for a new part: does a small system fit (the **run** floor),
and does the validation suite fit (the **suite** floor). Every figure below was measured on
2026-11-27 by linking each board's own defconfig and composition, and reading the linked ELF's
section headers and layout symbols. Re-measure rather than reuse a figure: each one moves with the
kernel, the composition and the board's provisioning.

**The floor:** at `-Os`, **128 KiB of program memory and 32 KiB of SRAM** for both floors, the
suite split into several images as on `microbit`; `docs/reference/boards.md` states the same. The
derivation is at the end of *What the measurements say*. A part with region enforcement costs more
SRAM: the smallest enforcing part measured is 128 KiB.

### The optimisation level is part of every figure

Every byte count in this section is `-Os`. The fleet gets that from `CMAKE_BUILD_TYPE`
`MinSizeRel` in `cmake/presets/base.json`, which is **in-tree only**: an out-of-tree consumer
reaching KickOS through `find_package(KickOS)` picks its own `CMAKE_BUILD_TYPE` and never sees the
presets. Both the empty default and `Debug` are `-O0`. The installed package does not override a
consumer's build type, so the condition travels as documentation and nothing else. A `Debug`
build links on every board, and on the small boards it fits `hello`-sized images, not the
selftest's sizing images. On `microbit` the selftest's sizing links overflow the flash by 8,260 B
to 39,124 B, and so do `userbench`, `chaincheck_full`, `libcmix`, `libcrace` and
`reclaimwit_drain`, by 420 B to 37,552 B. On `f411disco` the selftest's two sizing links overflow
by 98,528 B and 202,512 B. `userbench` there fails the user-RAM arena check instead: at `-O0` each
of its task images pulls in newlib's allocator and locale data (about 1.4 KiB of `.data`), which
`-Os` leaves out, so the static footprint grows and the arena no longer backs a default stack for
every thread slot. `MinSizeRel` carries `-g`, so `-Os` costs no symbols. `-O1` and `-O2` were measured on a
64 KiB part and refused: `-O2` gives back 2.7 to 4.3 KB of what `-Os` saves, and `-O1` costs about as much.
No measurement says what `-Os` costs in speed.

### What a system is made of

A linked image holds the kernel and one image per program: the init's (image 0) and one per task
the composition declares. `hello` links the board's default composition (`boards/<board>/composition.yaml`):
the kernel console, the init, and one task, `main`. The program-memory cost is therefore the
kernel's text and data plus each image's text and data template.

SRAM divides into five spans, each bounded by a linker symbol, so the split is readable from any
linked ELF:

    SRAM = kernel static + reserve gap + windows + arena + boot stack

- **kernel static**: kernel `.data` and `.bss`. Most of it is the system's pools
  (`system_pools`, `kernel/include/kickos/pool_storage.h`), sized by the composition's budgets:
  threads, tasks, domains, endpoints, notifications, IRQ bindings, the RAM owner table and the
  capability slab. Where `KICKOS_KERNEL_STACKS` is 1 the pools also hold one block of
  `KICKOS_KERNEL_STACK_SIZE` per thread slot. `g_instance`, the console ring and the panic stack
  are the rest.
- **reserve gap**: on a chip that declares a reserve, the windows start at
  `_kernel_data_top = <kernel data base> + _kernel_data_reserve` (*Configuration from Kconfig*),
  and the bytes between kernel `.bss`'s end and that address hold nothing. A kernel `.bss` that
  grows past the reserve is not refused: the windows then start at its end and slide with it
  (ruled 2026-11-25). A real misfit still fails the link, at the arena asserts below.
- **windows**: one per image, each holding that image's `.data`, `.bss` and, for a task image,
  the task's `heap:`, or the composition's where the task states none. The init's window carves no
  heap, and a composition's `heap:` costs once per task that takes it. `tools/image-link.py` places the
  windows largest first. On a chip whose regions are powers of two, each window is rounded up to
  one and aligned to its size, so a task window holding a 16 KiB heap takes 32 KiB. On the ESP32
  the windows sit at the top of data RAM, above the arena.
- **arena**: `[__kickos_ram_start, __kickos_ram_end)`, the user RAM every thread stack and every
  `kos_ram_alloc` block comes from.
- **boot stack**: `_kernel_stack_size`, taken off the top of SRAM.

`arm-none-eabi-size` reports the windows and the heap inside its `bss` column, so that column is
not the kernel's static footprint.

### What the measurements say

The kernel, per board, at the board's base preset (`hello`'s link; the kernel is the same bytes in
`selftest`'s). "Pools" is the part of kernel static the composition sizes. Bytes, decimal:

| Board | Arch | SRAM | kernel text | kernel static | of which pools | boot stack |
| --- | --- | --- | --- | --- | --- | --- |
| `microbit` | armv6m | 32 KiB | 57,912 | 10,000 | 7,936 | 2,048 |
| `picopi` | armv6m | 264 KiB | 66,336 | 12,144 | 8,480 | 8,192 |
| `f411disco`, `blackpill` | armv7m | 128 KiB | 65,764 | 12,912 | 9,680 | 8,192 |
| `frdmk64f` | armv7m | 256 KiB | 66,976 | 13,232 | 9,872 | 8,192 |
| `teensy41` | armv7m | 512 KiB | 76,308 | 13,520 | 9,680 | 8,192 |
| `xmc4800-relax` | armv7m | 256 KiB | 67,280 | 18,512 | 9,712 | 8,192 |
| `pizero2350` | armv7m (M33) | 512 KiB | 66,896 | 14,384 | 9,712 | 8,192 |
| `due` | armv7m (M3) | 96 KiB | 57,152 | 6,928 | 4,312 | 8,192 |
| `rx72m` | rxv3 | 512 KiB | 70,548 | 15,760 | 9,856 | 8,192 |
| `esp32c6-wroom` | rv32imac | 512 KiB | 80,248 | 14,248 | 10,416 | 4,096 |
| `esp32-wroom` | lx6 | 320 KiB | 54,480 | 7,208 | 4,288 | 8,192 |
| `qemu-arm64` | armv8a | 64 MiB | 161,472 | 57,760 | 47,904 | 65,536 |
| `qemu-x86_64` | x86_64 | -- | 131,746 | 261,880 | 52,352 | -- |

The ESP32-C6 kernel text runs from SRAM and the ESP32's from its 128 KiB IRAM, which the SRAM
column does not count. Where `KICKOS_KERNEL_IN_RAM` is set, kernel text takes RAM too, which neither
table counts: about 14 KB of the SRAM of `pizero2350` and `frdmk64f`, and about 60 KB of a RAM apart on
`xmc4800-relax` and `teensy41`. `qemu-arm64`'s kernel static leaves out its 8 MiB frame pool, which is
kernel `.bss` there; `qemu-x86_64`'s includes a 128 KiB boot stack. `due` and `esp32-wroom` set
`KICKOS_KERNEL_STACKS` to 0, so their pools hold no kernel stack blocks.

`hello` and `selftest`, same boards. "SRAM used" runs from the SRAM's base to the top of the arena
blocks the link replays (the boot stacks, the init's private block and every thread slot's default
stack), plus the boot stack; "free" is the rest of the arena. Windows count the heap they carve:

| Board | `hello` flash | windows (heap) | arena demand | SRAM used | free | `selftest` flash | SRAM used |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `microbit` | 75,204 | 1,624 (1,024) | 10,880 | 24,576 | 8,192 | 91,892 to 116,164, 6 images | 26,624 to 30,720 |
| `picopi` | 84,084 | 33,792 (16,384) | 48,128 | 122,880 | 147,456 | 267,060 | 147,456 |
| `f411disco` | 82,300 | 17,408 (8,192) | 23,552 | 81,920 | 49,152 | 256,704 | 102,400 |
| `frdmk64f` | 82,864 | 18,240 (16,384) | 42,400 | 81,920 | 180,224 | 257,484 | 139,264 |
| `teensy41` | 85,088 | 33,792 (16,384) | 48,128 | 221,184 | 303,104 | 259,748 | 245,760 |
| `xmc4800-relax` | 83,800 | 33,792 (16,384) | 23,552 | 98,304 | 163,840 | 258,148 | 102,400 |
| `pizero2350` | 83,452 | 18,240 (16,384) | 49,344 | 90,112 | 434,176 | 261,512 | 139,264 |
| `due` | 73,584 | 18,200 (16,384) | 24,128 | 57,344 | 40,960 | 226,704 | 73,728 |
| `rx72m` | 84,012 | 17,792 (16,384) | 47,744 | 139,264 | 385,024 | 267,796 | 180,224 |
| `esp32c6-wroom` | 93,600 | 33,792 (16,384) | 48,128 | 184,320 | 339,968 | 161,424, first of 4 images | 184,320 |
| `esp32-wroom` | 71,780 | 17,304 (16,384) | 22,080 | 61,992 | 265,688 | 229,072 | 122,064 |

The reserve gap is the column the table does not show. `hello`'s is 20,656 B on `picopi`, 19,984 B
on `f411disco`, 14,512 B on `xmc4800-relax`, 49,984 B on `rx72m` and 117,712 B on `teensy41`, whose
reserve is 128 KiB. `microbit`, `frdmk64f`, `pizero2350`, `due` and both ESP32 chips declare no
reserve.

What the two tables support:

- **Program memory.** The kernel is 53 to 75 KiB on the 32-bit MCU arches, 78 KiB on the
  ESP32-C6. `hello`, the kernel with the init and one small task, is 70 to 92 KiB. So 64 KiB
  cannot hold a system, and 128 KiB leaves 36 to 58 KiB for the application. The smallest flash in
  the fleet is `microbit`'s 256 KiB, so the 128 KiB figure is derived, not witnessed.
- **SRAM.** `microbit` runs `hello` in 24 KiB of its 32 KiB. Its kernel static alone is 10,000 B,
  and with the boot stack, the windows and the arena demand `hello` needs 24,552 B, so a 16 KiB
  part would need a provisioning below anything the fleet measures. 32 KiB is witnessed.
- **The suite.** One `selftest` image is 221 to 262 KiB of program memory and 72 to 240 KiB of
  SRAM where a board links it whole. `microbit` splits it into six images
  (`_selftest_firsts`, `user/apps/common/selftest/CMakeLists.txt`) whose arena each holds its
  arms: each image is 90 to 114 KiB and uses 26 to 30 KiB of SRAM, and the six together run all
  129 arms that board registers with no expected skip. So with a split, the suite fits the run
  floor.
- **Enforcement.** A region unit costs SRAM of its own: the reserve gap, power-of-two windows and
  stacks, and the region descriptors in kernel static. The smallest enforcing part in the fleet is
  `f411disco`'s 128 KiB, where `hello` uses 80 KiB and `selftest` 100 KiB. Nothing smaller with
  enforcement is measured.

### The arena

The link replays, in order, what `kmain` and the init take from the arena (`boot_stack_alloc` in
`kernel/init/kmain.cc`): idle's boot stack, root's, the init's private block at one record, then
one default stack of `KICKOS_USER_STACK_SIZE` for every thread slot but root's. The allocator's rule
applies at each step (`ram_arena_alloc`, `arch/common/ram_arena.h`): a block is bumped up to its
alignment, and the largest run-up skipped so far is kept as one free range that the first later
block that fits takes. The arena never takes a block back. An exited thread's default stack returns
to a single-size free list on the thread pool instead, so the pool's stacks are a peak figure. The
blocks a task takes with `kos_ram_alloc` lie in its own range, at the other end of the arena, which is
whole again at the task's next start. Only the init's blocks are spent for good.

Three link-time checks hold the arena:

- `KICKOS_BOOT_ARENA_ASSERT` and `KICKOS_POOL_ARENA_ASSERT` (`arch/common/boot_arena.ld.h`, fed by
  `cmake/boot_arena.cmake`) replay the boot stacks, and then the private block and the pool's
  default stacks, against `__kickos_ram_end`. A chip linker script that invokes neither is a
  configure `FATAL_ERROR`, and the check reads the script the board links, a board-local override
  included.
- The composition's own `asserts.ld` (written by `kickos_compose emit`, linked by every image of
  that system) carves the range each task's `ram_bytes` and each device's `dma` sets aside from
  `__kickos_ram_end` down, then
  replays the same blocks and each declared task's default stack below them, naming the range or the
  block that does not fit. `__kickos_system_ranges` in the image's map is where the ranges start.

Configure prints the demand the chip's asserts replay, and only the demand:

```
-- KickOS: boot stacks idle=512->512/16 root=2048->2048/2048 (mpu granule 0 pow2=0)
-- KickOS: arena model idle=512/16 root=2048/2048 private=64/16 pool=kickos_pool_stacksx2048/2048
```

No message carries the margin. To read it, link and subtract `__kickos_boot_top` from
`__kickos_ram_end`.

Without the pool assert, an image whose arena cannot back every slot's stack would link and then
fail a spawn with `-KOS_ENOMEM`, the same code a full thread pool answers. That is why the check is
at the link.

**The block geometry.** `align()` above is `arch_ram_region_size` / `arch_ram_region_align`
(`arch/include/kickos/arch/arch.h`), keyed on `arch_mpu_min_region()` and
`arch_mpu_region_pow2()`. Both return the chip file's region rule (`<kickos/chip_limits.h>`, and
`chip.cmake` for the build): the `granule` its region unit states, and 1 where that unit is
`pmsav6`, `pmsav7` or `pmp`. A chip whose unit is `none` or `mmu`, or not driven, states no
granule and returns 0; the sim returns its host's page.

| `min` | `pow2()` | size | geometry align | backends |
|---|---|---|---|---|
| 0 | 0 | 16-byte granular | 16 | the no-MPU chips (`nrf51`, `esp32`, and `sam3x8e`, whose unit is not driven) and every translating chip |
| != 0 | 1 | power of two, >= `min` | the size | ARM PMSAv6 (256), PMSAv7 (32), RISC-V PMP NAPOT (8) |
| != 0 | 0 | multiple of `min` | `min` | ARM PMSAv8 (32), NXP SYSMPU (32), RX (16) |

Both figures come from the chip file, so a flat build rounds and checks by the same row as an
enforcing build of the same chip.

The composition tool's `ram_size` and `ram_align` (`tools/compose/kickos_compose/region.py`) mirror
this table, and `tests/unit/ramalign` runs the C and Python copies over one table.

The power-of-two mode pays a natural-alignment run-up, which can cost as much again as the
request, so compute it rather than add the sizes. A base+limit backend pays at most one granule
per block.

**The RAM owner table is a second budget on a region board.** Every block
`kos_ram_alloc` hands out also spends a record of the RAM owner table (`ram_owners` in the system's
pools), which names the task that reserved it (`invariants.md`,
`arena-block-owner-is-the-reserving-task`). A task's records come back with its blocks, at its next
start. Only the init's, which never starts again, are spent for the whole life of the system. So
the table holds the sum of every task's RAM_BLOCKS budget and of the blocks the init reserves,
however often the tasks restart, and the composer sizes it to that. A task past its RAM_BLOCKS
budget gets NULL from `kos_ram_alloc`, as one whose range has no room does, and spends no RAM doing
it. The two causes are indistinguishable from userspace, so a task whose reservations answer NULL
has to be checked against both its `ram_bytes` and its `ram_blocks`. A translating board records
ownership in its per-space range list (`KICKOS_ASPACE_RANGES`) instead, and a board with no
protection records none.

### What binds beyond memory

The arena is one of two limits on a spawn. The other is the object pools, all inside the system's
pools and all sized by the composition: `kickos_compose` admits a composition only within the
pools and budgets its tasks spend, and each refusal names the knob that would have to grow
(`docs/design-m10-composition.md`, *What one task costs*). At run time a spawn past the thread or
task pool answers `-KOS_ENOMEM`, the same code as a missing stack block, so a spawn failure is not
evidence of which limit bound. Check the arena first.

`f411disco` links the suite as one image: 145 arms, none expected to skip.

### The heap is a per-board profile, not a requirement

A zero `heap:` is a supported profile. Newlib falls back to unbuffered stdio when the
stream-buffer `malloc` fails, so `printf` and `std::cout` still emit with no heap. The selftest's
composition states heap 0 (`user/apps/common/selftest/system.yaml`). Under the nano profile heap 0
holds only for code that never calls a newlib function whose per-thread state nano builds on the
heap (`strtok`, `localtime`/`asctime`, `rand`, `strtod` and the other floating-point
conversions): the first such call fails a newlib assertion. `microbit`, whose images default to
nano, therefore states a 1 KiB heap (`boards.md`, *newlib for cross boards*).

A heapless profile costs stdio buffering, and `malloc` for an app that wants it. Under full newlib
it does not cost the standard-API surface. The composition's `heap:` costs
once per task that states none, so on a small part a task that allocates nothing states `heap: 0`.

### Porter's checklist

Given a new part's program memory and SRAM, in order:

1. **Program memory, at `-Os`.** Below your arch's `hello` figure a system does not fit: the
   kernel alone is 54 to 75 KiB and `hello` 70 to 92 KiB on the measured arches. The selftest, linked whole, needs
   about 260 KiB; below that, split it into images (`_selftest_firsts`) as `microbit` does. A
   consumer that does not set `CMAKE_BUILD_TYPE` builds at `-O0`, which is larger.
2. **Write the board's stack knobs** in its defconfig: `KICKOS_IDLE_STACK_SIZE`,
   `KICKOS_ROOT_STACK_SIZE`, `KICKOS_USER_STACK_SIZE` and, where kernel stacks are on,
   `KICKOS_KERNEL_STACK_SIZE`. Configure refuses a board that states no idle or root size.
3. **Write the default composition with its heap.** Each task that states no `heap:` of its own
   carves it, and on a small part the heap is routinely what decides the thread count. Zero is a
   supported profile.
4. **Read your chip file's region rule** (its `protection` unit and `granule`) before computing
   anything. A nonzero granule with `pow2() == 1` makes every block and window a naturally aligned
   power of two, which can double its cost; a base+limit backend rounds to the granule.
5. **If the chip declares a reserve, size it from the widest image** (*Configuration from
   Kconfig*). Too small costs nothing but a sliding window base; too large is SRAM no one uses.
6. **Link `hello` and read the spans** out of the ELF: `__kickos_kernel_data_end`,
   `_kernel_data_top`, the windows (`__kickos_image<n>_window_size`), `__kickos_ram_start`,
   `__kickos_boot_top`, `__kickos_ram_end` and `_kernel_stack_size`. They must add up to the part's
   SRAM. This is the measurement, and it costs one build.
7. **If the link refuses, lower the demand** in decreasing order of yield: the composition's
   `heap:`, `KICKOS_USER_STACK_SIZE`, the composition's thread budgets (each slot costs its pool
   share, its kernel stack block and a default stack), then the other pools. Raising a budget to
   fix a spawn failure spends static RAM below the arena and makes the arena smaller.
8. **A clean link proves the boot stacks, the init's private block and every slot's default stack
   fit**, and nothing more: a `kos_ram_alloc` an app makes at run time is not in it. Configure also
   refuses a script that does not invoke `KICKOS_CODE_DEBRIS_SECTIONS`,
   `KICKOS_NONALLOC_SECTIONS`, `KICKOS_STATIC_RELOC_ASSERT`, `KICKOS_TLS_TEMPLATE` and
   `KICKOS_TLS_FIT_ASSERT` (`arch/CMakeLists.txt`; their bodies are in
   `arch/common/sections.ld.h`), plus `KICKOS_TLS_EMUTLS_ASSERT` on rxv3,
   `KICKOS_TLS_IDLE_ASSERT` where the thread pointer is a register and
   `KICKOS_KERNEL_CTORS_NONE_ASSERT` on armv7m. Every cross link passes
   `-Wl,--orphan-handling=error`, where an input section no rule names is a link failure naming
   the section and nothing else. **A script must also state the app windows the kernel reads**:
   each is a strong reference (`include/kickos/klink.h`), and an omitted one fails the link naming
   the symbol. A chip that carves none of a window states it empty with
   `KICKOS_APP_CODE_WINDOW_NONE`, `KICKOS_APP_DATA_WINDOW_NONE` and `KICKOS_APP_IMAGE_SPLIT_NONE`
   (`arch/common/sections.ld.h`).
9. **If your `<chip>.ld` writes an `AT` clause, decide whether the LOADER honours LMA** before
   writing it, and pin the decision with an `ASSERT` either way (*An `AT` clause in `<chip>.ld` is
   only valid if the LOADER honours LMA*, above).
10. **Define each seam your chip answers in any file of the chip's directory.** The link takes the
    chip's archive whole, so the definition replaces the fallback wherever it sits; see *Privileged
    register write* above.

---

## The ARMv7-M syscall spike (the M1 de-risk)

### The problem

`arch.h` requires (portability-critical contract, quoted from the header):

> the arch MUST run `syscall_dispatch()` in privileged **THREAD** context on the
> calling thread's own continuation -- NOT in ISR/handler context. A blocking
> syscall blocks by an ordinary synchronous context switch ... `arch_in_isr()` must
> read false during dispatch.

On Cortex-M, `SVC` traps into **handler mode**. If `syscall_dispatch()` ran in the
SVC handler, then during a blocking call:

- the IPSR would name SVCall. `arch_in_isr()` answers 0 for SVCall alone, because the register
  IPC fastpath switches inside the trap on the caller's behalf (`arch/arm/common/arch_arm_common.cc`),
  so the dispatch would not read as an ISR. The blocking switch below is what breaks;
- a blocking `arch_switch()` pends **PendSV**, but PendSV is lower priority than
  the active SVC handler, so it **cannot preempt** it. The switch would be
  deferred until SVC returns -- i.e. the syscall would return to the user instead
  of blocking. The kernel's blocking primitives would break.

The roadmap note: *validate this in M1 week one; if infeasible the fallback
(deferred syscall completion) is a core restructure.* **It is feasible.** Design:

### The design (implemented in `arch/arm/armv7m/switch.S`)

Dispatch runs in **privileged thread mode** via an exception-return trampoline.
Two observations make it small:

1. The hardware exception frame that `SVC` stacks **already carries the number and the
   first four arguments** (`r0`=nr, `r1..r3`=a0..a2, `r12`=a3, which the user stub loads
   before `svc`) and, in the stacked `LR`, the address in the stub to return to. The fifth
   argument, a4, rides `r4`, which the exception leaves live and the kernel copies. So the
   return can be steered into a trampoline: with `KICKOS_KERNEL_STACKS` at 0 the SVC handler
   rewrites the stacked `PC`, and at 1 it builds a fresh frame on the thread's kernel block
   and returns through that, so no word that steers the privileged return comes from memory a
   task-mate can write.
2. **Lowering** privilege in thread mode needs no trap -- a plain `MSR CONTROL`
   suffices. Only *raising* privilege needs the trap. The way out restores the caller's
   resting privilege, so a privileged thread keeps its own.

Flow:

```
user (PSP)                        arch_syscall:  push {r4, lr}
                                                 r12 := a3, r4 := a4, lr := .Lsys_back
                                                 svc #0
      |  hardware stacks {r0..r3,r12,lr,pc,xPSR} on PSP, enters handler mode
      v
SVC_Handler (handler mode)        on the thread's kernel block, top down: a header holding
                                  a3, a4, lr and the PSP to resume on, then a frame whose
                                  PC is svc_trampoline
                                  PSP := that frame
                                  CONTROL.nPRIV = 0            ; trampoline privileged
                                  bx lr (EXC_RETURN thread/PSP)
      |  hardware unstacks -> thread mode, r0..r3 = nr, a0..a2, sp = the header
      v
svc_trampoline (PRIVILEGED THREAD mode, on the thread's kernel block)
                                  bl syscall_dispatch         ; a3 at [sp], a4 at [sp+4]
                                  ... (may block: see below) ...
                                  lr and the resume PSP from the header
                                  b.w kickos_armv7m_svc_return
kickos_armv7m_svc_return          sp := the thread's own stack
                                  CONTROL.nPRIV = the caller's resting privilege
                                  bx lr                       ; -> .Lsys_back, r0:r1 = result
```

With `KICKOS_KERNEL_STACKS` at 0 there is no block: the trampoline stores a3, a4 and `lr` on the
thread's own stack, dispatches there, and restores the resting privilege itself.

**Why blocking now works.** `syscall_dispatch` runs in *thread* mode, so
`arch_in_isr()` reads false. A blocking call reaches `arch_switch`, which pends
PendSV. When the kernel's `IrqLock` (BASEPRI) is released, **PendSV -- a real
exception, higher priority than thread mode -- preempts the trampoline** and
performs the switch. PendSV freezes the entire mid-dispatch continuation on
*the stack this thread dispatches on* and resumes it inline when the thread is next
scheduled. This is precisely the sim's synchronous-`swapcontext` semantics,
achieved with the native exception mechanism. No deferred-completion restructure
is needed. **Feasibility: confirmed.**

### Registers and privilege across a blocking switch

- The trampoline clobbers only `r0-r3,r12,lr`; the user's `r4-r11` (live since
  `svc`, untouched by exception entry/return and by the SVC handler) pass through
  to the caller intact. `syscall_dispatch` preserves `r4-r11` per AAPCS.
- Kernel syscall work runs on a stack **the calling thread alone owns**, and
  `KICKOS_KERNEL_STACKS` says which of its two. At 1 the SVC handler moves
  `PSP` onto that thread's `ctx.kernel_sp` -- its slot in the
  thread slot count x `KICKOS_KERNEL_STACK_SIZE` array in kernel `.bss`
  (`kernel/thread/thread.cc`, `kstack_block` over `kickos_kernel_pools.kstacks`) -- and the trampoline calls
  `syscall_dispatch` there, below a continuation header laid at the block's top; the
  dispatch itself spends no byte of the thread's own stack
  (`arch/arm/armv7m/switch.S`, `SVC_Handler` and `svc_trampoline`). At 0 -- the
  no-MPU armv7m boards that keep a red zone instead -- dispatch stays on the
  caller's own thread stack and user stacks must be sized for kernel call
  depth. That was the M0 model on every backend; the separate per-thread kernel
  stack is the refinement, and it landed.
- **Privilege is a saved/restored register, not the resting privilege.** A thread
  blocked mid-syscall is *privileged* (the trampoline raised it). PendSV therefore
  **saves the outgoing thread's current `CONTROL.nPRIV`** into its context and
  restores the incoming thread's saved value -- so a mid-syscall thread resumes
  privileged, then the trampoline lowers privilege on the way back to the user.
  This is the ARM twin of the sim's `SimContext::raised` re-raise-on-switch-in.

#### Probing the ring: four design facts that are traps

All four are ARMv7-M architecture, not KickOS policy (ARM DDI 0403E.e). The prober that
pins them is `user/apps/common/ringpriv`.

- **A FAULT is the WRONG expectation for an unprivileged `MSR` to a privileged-only
  special register.** B5.2.3 gates the whole `MSR` group on `if CurrentModeIsPrivileged()`
  with no else clause, and its Exceptions clause reads "None". So an unprivileged write to
  `CONTROL.nPRIV` is **IGNORED, not trapped** -- a test asserting a fault would FAIL on
  correct hardware. The assertion has to be a READ-BACK.
- **Only `CONTROL` can carry that read-back.** B5.2.2's `MRS` pseudocode returns ZERO for
  `PRIMASK`/`BASEPRI`/`FAULTMASK` when unprivileged
  (`R[d]<7:0> = if CurrentModeIsPrivileged() then BASEPRI<7:0> else '00000000'`), so
  "wrote a mask, read back zero" is VACUOUS: it reads zero whether or not the write
  landed. `MRS CONTROL` carries no privilege guard in that same pseudocode. The obvious
  prober is the wrong one.
- **The read, the write, the `isb` and the read-back must be ONE asm block.** The syscall
  return path restores `CONTROL.nPRIV` from `ctx.resting_npriv`
  (`arch/arm/armv7m/switch.S`), so a single `print` between the `msr` and the read-back
  ERASES a real promotion and turns the gate GREEN on a broken system. Measured while
  building the prober: `0x2` before, `0x3` after a landed write, and back to `0x2` after
  one print. Capture first, print after -- this is the `switch-preserves-thread-state` invariant
  (`invariants.md`) seen from the userspace side.
- **Unprivileged PPB access is a DIFFERENT mechanism, and it is MPU-independent.** B3.1.1
  makes the PPB (`0xE0000000`-`0xE0100000`, which contains the System Control Space)
  privileged-access-only, so an unprivileged read of `SCB->CPUID` BusFaults with the MPU
  OFF. Confirmed on STM32F302 silicon (the since-retired `f302nucleo`) by debugger attach: `CFSR=0x00008200` (BFSR
  `0x82` = `PRECISERR | BFARVALID`), `BFAR=0xe000ed00` (the exact probed address), and
  `HFSR=0x40000000` (`FORCED`: that image left BusFault disabled; the core bring-up now enables
  it, so the read is taken as a BusFault with `HFSR` clear). Assert `BFAR`,
  not a banner.

The gates are `tests/integration/check_app_arms.sh` and `tests/integration/check_qemu_ringppb.sh`, and neither
is conditioned on enforcement: `cmake --preset qemu-flat` IS the ring-only posture (the
board's `flat` variant, its base one enforcing), which is what makes the ring gateable in
CI rather than only capturable on no-MPU silicon. Both run permanently on the MPS2 M3/M4/M7/M33
arms. `microbit` (Cortex-M0: no Unprivileged/Privileged Extension, so `msr CONTROL` is
discarded) asserts the OPPOSITE outcome with one arm rather than skipping, which
machine-checks the armv6m classification instead of leaving it as prose; it does not build
`ringppb`, because on a no-ring core the PPB read legitimately succeeds and a confinement
gate there would assert the reverse. **A porting obligation follows for armv6m:** the core's
class is per CHIP, not per arch (M0+ implements the extension, M0 does not, and no
predefined macro separates them). The class is the chip file's `protection` `privilege`
(`platform/<chip>/chip.yaml`), which the generator carries as `KICKOS_CHIP_PRIVILEGE` and
the top-level `CMakeLists.txt` turns into `KICKOS_HAVE_PRIV_RING`. An absent field reads as
`true`, so a new chip on a Cortex-M0 must state `privilege: false`, as `platform/nrf51/chip.yaml`
does, or the arm expects a ring the core does not have.

---

## Context switch (PendSV) & first-thread start

`arch_switch(from, to)` never switches inline: it records `to` in `g_arch_next`
and pends PendSV (the outgoing thread is always `g_arch_current`). PendSV:

- saves `{r4-r11, EXC_RETURN}` (and `{s16-s31}` iff the FP frame is active,
  keyed on `EXC_RETURN` bit 4) to the outgoing thread's PSP, stores its SP;
- loads the incoming thread's SP, restores the callee/FP registers, sets
  `CONTROL.nPRIV`, and exception-returns onto the incoming thread's PSP.

A thread carries the FP frame once its own code has touched a VFP register, which includes code
the compiler emits: on a Cortex-M4F GCC keeps a 64-bit value such as a `KOS_NEVER` deadline in
`d8` across calls, so a thread with no floating point of its own can pay the FP save on every
switch (65 to 72 cycles per call/reply round trip on f411disco). The kernel and the user runtime
use no VFP register.

**That PSP is either of the thread's two stacks, and PendSV must refuse neither.** A thread
preempted mid-dispatch is running on its own kernel block, so where `KICKOS_KERNEL_STACKS`
is 1 the handler first tests the PSP against THIS thread's `ctx.kernel_sp` window -- that
one and never the whole array -- and the block leg takes no room test, every byte below a
kernel PSP being written by privileged code through a pointer the kernel seated. Only a PSP
outside that window falls through to the user-stack bounds guard, which is also what an
unseated block (`kernel_sp` reads 0) and idle take.

The saved-frame layout (low->high address on PSP):

```
[r4 r5 r6 r7 r8 r9 r10 r11 EXC_RETURN]   <- PendSV-saved   (ctx.sp points here)
[r0 r1 r2 r3 r12 LR PC xPSR]             <- hardware frame
```

`arch_context_init` fabricates exactly this: `r0`=arg, `PC`=entry, hardware-frame
`LR`=`kickos_thread_return` (a returning entry lands there), `EXC_RETURN`
=`0xFFFFFFFD` (thread/PSP, non-FP).

`arch_start` reuses PendSV: it sets `g_arch_current = 0` (the "nothing to save"
sentinel), points `g_arch_next` at the first thread, and pends PendSV. The switch
fires when `sched::start()` releases its `IrqLock`; the boot MSP frame is
abandoned (the system never returns to boot).

---

## Critical section, timer, clock, NVIC

- **Critical section** = `BASEPRI`. `arch_irq_save` raises BASEPRI to
  `PRIO_LOCK_BASEPRI` (0x20); PendSV/SysTick/SVCall sit at 0xE0-0xF0 and device
  IRQs must be configured >= 0x30, so the lock masks all of them while leaving a
  future 0x00/0x10 zero-latency band unmaskable. ARMv6-M has no BASEPRI, so `armv6m` uses
  PRIMASK (`cpsid i`, `arch/arm/armv6m/include/kickos/arch/irq_inline.h`).
  Both halves are inline (`arch/arm/armv7m/include/kickos/arch/irq_inline.h`).
- **Monotonic clock** = a per-chip counter, never the DWT. `arch_clock_now` has no armv7m
  default, so each chip reads its own source: the CMSDK dual timer's first counter on `mps2`
  and `an505`, a free-running timer on silicon (TIM2 on `stm32f411`, the PIT on `mk64f`, the GPT on
  `imxrt1062`, ...), extended to 64 bits in software where the counter is narrower. The
  DWT cycle counter backs `arch_trace_now` only (see the QEMU note below).
- **One-shot timer** = **SysTick** in a disarm-on-fire (tickless) mode. Deadlines
  beyond the 24-bit range fire early and the kernel re-arms the remainder (a
  harmless extra wake). A dedicated chip compare timer is the refinement.
- **NVIC** backs `arch_irq_mask/unmask/inject`. `inject` latches a raise on a
  masked (disabled) line (ISPR holds pending independent of ISER): it coalesces
  one-deep and fires at the next `unmask`. `arch_irq_clear_pending` (ICPR) is the
  explicit discard, used at first-arm to drop pre-registration garbage.
- **MPU** -- the shared ARMv7-M **PMSA** backend (`arch_arm_mpu_pmsav7.cc`) provides per-domain
  enforcement at M2. `kickos_arch_mpu_load` programs the hardware where the switch lands, after the
  physical swap (*MPU load*). A chip with a non-PMSAv7 MPU defines its own (K64F SYSMPU, RP2350 PMSAv8).
  `arch_mpu_region_encodable` bounds a grant to what the backend can describe.
- **Rule 7 reserved blocks (M4)** -- an enforcing chip MUST state `arch_reserved_blocks`, through
  its chip file's `owner: kernel` devices (or `reserved: none`, which the host tool otherwise
  refuses) or, without a chip file, by defining it
  (its owns-for-life peripherals: timebase, IRQ controller, every access-permission controller
  -- the MPU/PMP twin AND any bus-side gate, e.g. the K64F AIPS PACR pages or the ESP32-C6
  HP_APM/HP_TEE -- and the clock/reset gates); without a chip file there
  is no fallback TU, so a missing one is a link error. A new **ARMv7-M chip with the
  Cortex-M bit-band alias (any M3/M4)** must also state `KICKOS_ARCH_BITBAND_PRESENT()`, which defines
  `arch_bitband_present()` to return **1** and tells the link's check of declared devices -- the
  fallback answers 0, which is fail-OPEN for the bit-band alias refusal (a device grant into a reserved
  block's `0x42000000`/`0x22000000` alias image would be admitted). A window in the peripherals' alias is
  admitted only where it is one row of the chip's `apertures` whole and images no reserved block, as the
  ports' levels of `stm32f411` are; one in the SRAM's never is.
  Silicon M7 (no bit-band) and non-ARM archs keep 0. The answer follows the machine, not the
  core: QEMU's `mps2` machines model the alias on all three of their cores, the AN500's M7
  included, so `mps2` answers 1 everywhere, and `an505`, which compiles the same chip file,
  answers 0.
  Every chip answers `arch_window_gate_open`, asked on every device window of a task
  create: 0 refuses it `-KOS_EPERM`. The generated chip tables answer it for a chip with no silent bus gate, opening
  everything, but on rv64imac on a node of an own-image AMP partition, where the arch refuses what the node's
  locked PMP entries close and the devices of the other nodes (`arch/riscv/rv64imac/node_rows.h`, `KICKOS_ARCH_NODE_GATE`). A chip whose bus gate refuses an access without a fault states
  `bus_gate: { traps: false }` in its chip file, which sets `KICKOS_CHIP_SILENT_BUS_GATE` to 1 in
  its `chip_limits.h`; the generated tables then leave the seam to the chip, so a port that declares
  its silent gate and forgets the seam fails to link, and one that does not declare it gets the
  fallback that opens everything. Its answer refuses every window the gate would refuse in
  silence, whatever the build enforces: on the ESP32-C6, one no row of this node opens, on the HP
  and the LP node alike, and any window over a bus master.
  A granted peripheral window that works beside an ungranted one that faults is proven on silicon on the
  XMC4800 and the STM32F411: `f411spi` is one task that holds SPI1's window, its line and its four pins.
  It muxes the pins, enables SPI1, moves four words on the line, then reads GPIOB, which it does not
  hold, and is killed for it.

---

## MPU descriptor encodings, per backend

The seam is the same on every chip (`{base, size, attr}`, `attr` = unprivileged rights); the
register encoding is not. These are the two encodings the Reference otherwise names only by
symbol, and both are the fastest path to a correct backend for the next part in their family.

**When the MPU is off on the ARM PMSA backends.** PMSAv7 enables the MPU as
`MPU_CTRL_ENABLE | MPU_CTRL_HFNMIENA | MPU_CTRL_PRIVDEFENA`, so HardFault and NMI handlers keep it,
the chip fixed rows included (`boards.md`, *Every PMSAv7 board*). PMSAv8 enables it without
`HFNMIENA`, so the MPU is off inside those handlers there and the default memory map applies. The PMSAv7
reprogram keeps the MPU on and leaves switched slot `j` unmapped only between its `MPU_RASR = 0`
and its rewrite; the PMSAv8 load writes `MPU_CTRL = 0` and reprograms with the MPU off. Both run
privileged with interrupts masked, on the PRIVDEFENA background. `kickos_arm_pmsav8_init`
refuses fixed rows (invariant `pmsa-reprogram-keeps-the-fixed-rows`), so a PMSAv8 part that needs one,
an anti-speculation wrap or a locked-down aperture, first needs a load that keeps the MPU on.

### ARMv8-M PMSAv8 (Cortex-M33: `rp2350`, and the next nRF5340 / STM32U5 / STM32H5)

`MPU_TYPE` (`0xE000ED90`), `MPU_CTRL` (`0xE000ED94`) and `MPU_RNR` (`0xE000ED98`) are
LAYOUT-COMPATIBLE with v7-M, so `MPU_CTRL = ENABLE | PRIVDEFENA` still turns the unit on and the
kernel stays the degenerate privileged domain on the background region. **The region descriptors
are not compatible, and they REUSE the same two addresses**, which is why pointing the v7-M
backend at an ARMv8-M MPU fails closed rather than under-programming:

| Address | v7-M | ARMv8-M |
|---|---|---|
| `0xE000ED9C` | `MPU_RBAR` = base[31:5], low 5 bits reserved | `MPU_RBAR` = base[31:5] + `SH[4:3]` + `AP[2:1]` + `XN[0]` |
| `0xE000EDA0` | `MPU_RASR` = ENABLE[0] + SIZE[5:1] + AP[26:24] + TEX/S/C/B + XN[28] | **`MPU_RLAR`** = limit[31:5] + `AttrIndx[3:1]` + `EN[0]` |
| `0xE000EDC0` / `0xE000EDC4` | -- | `MPU_MAIR0` / `MPU_MAIR1`, 8 attribute bytes selected by `AttrIndx` |

The v7-M path writes `base & ~0x1F`, which on ARMv8-M clears `AP` to `0b00` (privileged-only) and
so denies a thread its OWN stack on the first unprivileged access; and it writes its RASR word to
what is now `RLAR`, where bit 0 happens to be `EN` (the region enables) while limit[31:5] comes
out of the AP/TEX/S/C/B bits, i.e. a limit unrelated to base+size, with `AttrIndx` pointing into
an unprogrammed MAIR (reset MAIR = 0 = Device-nGnRnE everywhere).

Encoding actually used (`arch/arm/common/arch_arm_pmsav8.cc`, field defs in
`arch/arm/common/regs_v8m.h`):

- **base** -> `RBAR.BASE[31:5]` (`base & ~0x1F`); **base+size** -> `RLAR.LIMIT[31:5]` as an
  INCLUSIVE top, `(base + size - 1) & ~0x1F`. Because the limit is stated directly there is no
  power-of-two size and no natural-alignment gap: `arch_mpu_region_pow2()` is 0 and
  `arch_mpu_region_encodable` is the byte-granular form at a 32-byte granule
  (`size >= 32 and (base & 31) == 0 and ((base + size) & 31) == 0`).
- **`AP[2:1]`**, ARMv8-M ARM encoding: `00` = RW privileged-only, `01` = RW any, `10` = RO
  privileged-only, `11` = RO any ("any" = unprivileged permitted; the kernel reaches everything
  through PRIVDEFENA regardless). The encoder keys off X and W exactly as `mpu_rasr` does on
  v7-M: `ARCH_MPU_X` (code) gives `AP = 11` with `XN` CLEAR; everything else sets `XN` and takes
  `AP = 01` when `ARCH_MPU_W` is present, `AP = 11` when it is not. So a data or stack region is
  `01` + `XN`, read-only data is `11` + `XN`, and an MMIO grant (`ARCH_MPU_DEV`, issued `R|W`) is
  `01` + `XN` with the Device MAIR slot instead of the Normal one. `SH` is left 0 throughout.
- **MAIR is ONE-TIME, not per region**: three slots programmed once (index 0 = Normal
  write-back/write-allocate `0xFF`, index 1 = Device-nGnRE `0x04`, index 2 = Normal
  non-cacheable `0x44`) with `RLAR.AttrIndx` selecting among them (`pmsav8_rlar_attr` in
  `arch/arm/common/pmsav8_encode.h`: `ARCH_MPU_DEV` takes slot 1, `ARCH_MPU_NOCACHE` slot 2).
  It consumes no region slots. Under SMP it must run once PER CORE
  (`0xE000EDxx` is core-local and the MPU register file is banked), not once globally.
- **Region count** comes from `MPU_TYPE.DREGION` -- read it, do not hard-code; the M33 on
  RP2350 implements 8, the same budget as the rest of the fleet.
- Violations raise **MemManage** with `MMFSR`/`MMFAR` exactly as v7-M, so the shared ARMv7-M
  reporter needs no change.

### ARMv8-M stack limit registers (`PSPLIM`, `MSPLIM`)

Mainline adds one limit register per stack pointer. Every SP write (`push`, `sub sp`, `mov sp`)
and every exception entry is checked against the live one, and a violation raises UsageFault
with `CFSR.STKOF` (bit 20) before a byte lands under it. A chip opts in with `stack_limit: true`
in its chip file (`an505`, `rp2350`), which `arch_armv7m.cc` holds against
`__ARM_ARCH_8M_MAIN__`; the contract is invariant `v8m-psplim-names-the-live-stack`.

| Stack | Limit | Written by |
|---|---|---|
| a thread's user stack | `ceil8(stack_lo) + KICKOS_ARMV7M_SPLIM_ROOM` | `arch_context_init` into `ctx.splim`, restored on every switch-in |
| its kernel block | block base + `KICKOS_ARMV7M_SPLIM_ROOM` | `svc_trampoline` on the way in; the fault stub; `arch_context_init` on a rebuild |
| the privileged trampoline on the user stack | the caller's own limit | carried in the continuation header's `[T-4]` word |
| the main stack | `__kickos_ram_end`, per image and so per AMP node | `kickos_armv7m_init` |
| the panic seat | its base, in the live stack's register | `kickos_panic_stack_enter` |
| the main stack's overflow report | the base of `kickos_armv7m_stkof_stack` | `kickos_armv7m_stkof` |
| an RP2350 ROM call | its core's 512-byte slice base, both registers, the caller's put back before its SP | `kickos_rp_rom_call` |

- **The room is for software, not for the entry frame.** Entry stacking is itself checked, so a
  limit needs no room for it. What is not checked is the `{r4-r11, EXC_RETURN}` (and
  `{s16-s31}`) block PendSV and the SVC fastpath push through a general register below a PSP:
  `KICKOS_ARMV7M_SPLIM_ROOM` is that block, 100 bytes, rounded up to the registers' 8-byte
  granule. With it, PendSV's lower leg can never refuse and is not compiled.
- **Every stack crossing is masked.** In either order a limit write and an SP move leave one
  instruction where an entry is checked against the other stack's limit, and the kernel blocks
  sit below the user stacks here.
- **The SVC guard asks 184, not 180.** The trampoline runs privileged on the user stack, and a
  violation there would be the kernel's: the window's checked part (8 + 104 - 32) has to clear
  the limit.
- **A violation at entry stacks nothing.** SP is set to the limit, and the frame there may be
  the stack's own data (`armv7m_stkof_frame_clamped`); an instruction's violation can also land
  a whole frame exactly there, so the reporter prints those words as unverified. The interrupted exception stays pending, so
  the kill clears a pending SVCall; the lazy-FP reservation at `FPCAR` lies under the limit and is
  dropped. On the MSP the naked handler moves the report onto an array of its own, `MSPLIM` at
  its base, before any C runs: the main stack's base is the arena's top, so a report descending
  from there writes into the arena. The array is trap class `STKOF`, and a fault inside the
  report, its own overflow included, restarts at its top and terminates. A fault at HardFault
  priority inside that terminal outcome locks the core up, which the architecture defines.
- Both parts run Secure, so the `_S` registers are the live ones and no exception stacks the
  additional state context.

**A whole separate `armv8m` arch directory was rejected**, and the reason generalises to the next
ARMv8-M part: Mainline is a superset of v7-M for everything the arch layer touches -- BASEPRI
critical section, DWT, SysTick, NVIC, PendSV/SVCall -- so a new arch would duplicate a large,
identical backend to swap one file. The chip reuses `armv7m` verbatim and opts into PMSAv8
through its chip file's `pmsav8` unit (`KICKOS_ARM_PMSAV8_SOURCE`), which pulls the PMSAv8 TU into
the chip library so the v7-M encoder is never extracted. A v7-M chip's unit never adds
it and its fallback stands. Selection is by presence-in-link, not by an `#ifdef` fork inside one
function. The PMSAv8 TU enters the link only at
`KICKOS_HAVE_MPU=1`. A flat build of the same chip programs no region, and still admits any window
that is a multiple of 32 bytes on a 32-byte boundary, as the enforcing one does.

### RXv3 RX MPU (`rx72m`)

Eight access-control regions plus one background region, base `0x0008_6400` (HW UM section 17),
page granularity **16 bytes** -- the page number is address[31:4]:

| Register | Address | Contents |
|---|---|---|
| `RSPAGEn` | `0x00086400 + n*8` | `RSPN[27:0]` = START page = `base & 0xFFFFFFF0` |
| `REPAGEn` | `0x00086404 + n*8` | `REPN[27:0]` = END page, **INCLUSIVE**, plus `UAC[2:0]` and `V[0]` |
| `MPEN` | `0x00086500` | bit 0 global enable; checking begins on the `RTE`/`RTFI` that next shifts to user mode (UM 17.2.3) |
| `MPBAC` | `0x00086504` | background (whole 4 GiB) user access in `UBAC[2:0]`, same field layout as `UAC` |
| `MPOPI` | `0x00086526` (16-bit) | writing 1 to bit 0 clears `V` on every region (UM 17.2.10) |

`UAC` bit order is **R = bit 3, W = bit 2, X = bit 1** -- read is the HIGH bit and execute the
low, NOT `r/w/x` LSB-first, and `V` is bit 0 of the same `REPAGEn` word. Write `RSPAGEn` before
`REPAGEn` and put `V` in the `REPAGEn` write, so a slot is never briefly valid with a stale
end/attr.

**`MPBAC` must stay 0.** Overlapping regions OR their permission bits with the background
(UM 17.1.4), so any nonzero `MPBAC` silently grants every user thread everywhere -- it is the one
value that turns enforcement into a no-op with no other symptom. The RX MPU also checks USER mode
only, so there is no supervisor-field hazard and no privileged region to spend. Its registers are
supervisor-only and are NOT `PRCR`-gated (UM Table 13.1 omits them), so no unlock bracket.

**`UM section 17.4.3` requires a READBACK barrier**: read any MPU register after programming so
the writes are in effect before the scheduler's `RTE` drops into user mode. It is the RX analog
of ARM's `DSB`/`ISB`, and the read must be consumed (`arch/rx/rxv3/arch_rxv3.cc` feeds it to an
empty `asm` with a `"memory"` clobber) or the volatile load can be dropped or reordered past the
`RTE`. A region the 16-byte pages cannot represent EXACTLY is fail-closed (slot left `V = 0`),
never masked wider, matching the ARM PMSA and PMP skip: rounding to page bounds would grant up to
15 bytes past the region on each side.

## Clock retune: timer-clock domains and the wait-state ordering

**Widen flash wait-states and raise voltage BEFORE the frequency rises; relax them AFTER it
falls.** A raw core-clock increase past the current wait-state's access window makes an
instruction fetch return before the data is valid -- a fetch FAULT, not merely wrong timing --
and on the way down the old, higher wait-state count is safe across the whole descent, so
relaxing early is the only unsafe half. Four chips set flash wait-states on this rule at boot
(`xmc4800` `FCON.WSPFLASH`, `stm32f411` `FLASH_ACR.LATENCY`, `rx72m` `MEMWAIT`, `sam3x8e`
`EEFCn_FMR.FWS`), and `xmc4800`'s runtime retune is the only backend that walks BOTH directions:
widen then staircase `K2DIV` down on a rise, staircase up then relax on a fall. `mk64f` applies
the identical discipline to the divider it has instead -- `SIM_CLKDIV1` widened before the MCG
walks `FEI -> FBE -> PBE -> PEE`, and kept across the descent `PEE -> PBE -> FBE -> FEI`, PBE
being PEE's only permitted exit (K64 RM 25.4.1). Over-provisioning is always the
safe side: `sam3x8e` sets `FWS = 4` unconditionally because it also covers the RC and
crystal-less fallbacks. The voltage half has no in-tree implementation yet -- the RT1062's DCDC
higher-OPP step is part of its deferred 600 MHz tree -- so a port that raises voltage owes the
same ordering with nothing to copy from.

**A retune is a one-core operation.** The lock `cpu_clock_set` (`kernel/time/clock_select.cc`) holds quiets the
timer of the calling core alone. A kernel over several cores needs a barrier across them and a timer re-arm on
each before one of its chips may define `arch_cpu_clock_set`.

**Whether the monotonic clock survives a retune is a per-chip fact, and the console is a SECOND,
independent fact.** `arch_clock_now` is only immune where its counter sits in a clock domain the
retune does not move; where it is not immune the backend must RE-ANCHOR at the rate edge, inside
the chip code at the exact instruction that changes the divider, because every raw tick that
elapses between the `SystemCoreClock` update and the anchor is priced wrong and frozen into the
epoch permanently. Without the anchor, applying the new reciprocal to the whole accumulated tick
count reprices ALL of history: at 144 -> 24 MHz the multiplier is 6x larger and `now` jumps
forward by roughly `elapsed_since_boot * (ratio - 1)`. With the anchor, `reprice()` captures
`base_ns` under the old rate before the hardware moves, so only the ticks counted inside the masked
retune window are priced at the wrong rate, and `now` keeps that small error as a fixed skew.
On `xmc4800` that window is the K2DIV staircase: each step waits 50 to 84 us at the clock it
lands on (`clock_delay` in `arch/arm/chip/xmc4800/clock_bringup.h`, 3 to 5 cycles a spin), so
a LOW <-> MAX retune (four steps) masks for about 0.2 to 0.35 ms, unmeasured alone; with the
console's drain, MAX to LOW reads 0.7 ms on the board.
On `mk64f` MAX to LOW masks for 2.1 ms, drain included, of which 1.2 ms (`fll_acquire_wait` in
`arch/arm/chip/mk64f/clock_bringup.h`) lets the FLL acquire its new reference: the DCO reads about 10
percent fast for the first 0.25 ms, and a baud set over it garbles the console.

| Chip | Monotonic counter | Its clock domain | Immune to a retune? |
|---|---|---|---|
| `xmc4800` | CCU40 (64-bit, linked slices) | `fCCU = fSYS = SystemCoreClock` | **no** -- re-anchors at the rate edge |
| `mk64f` | PIT ch0+ch1 chained | bus = `SystemCoreClock / BUS_DIV` (`BUS_DIV` = 2) | **no** -- re-anchors at the rate edge |
| `stm32f411` | TIM2 (32-bit + software high word) | timer kernel clock = HCLK = `SystemCoreClock` | **no**, but LATENT -- see below |
| `rp2040` | 64-bit TIMER via the watchdog tick | `clk_ref` (stays on the 12 MHz XOSC) | yes for the CLOCK; **no for the CONSOLE** |
| `rp2350` | 64-bit TIMER0 via the TICKS generator | `clk_ref` | yes for the CLOCK, same console caveat |
| `nrf51` | TIMER0 (32-bit + software high word) | the 16 MHz HFCLK at PRESCALER 4, 1 MHz | yes: no retune exists on the chip |
| `sim` | host `CLOCK_MONOTONIC` | host | yes |

`xmc4800` and `mk64f` are also the only two chips that ship an `arch_cpu_clock_set` at all, so
today the not-immune set and the re-anchoring set coincide.

**`stm32f411` is the latent hazard, and a porter adding a retune there must not read its silence
as immunity.** TIM2 is same-domain -- with `HPRE = /1` and `PPRE1` in `{/1, /2}` the APB
timer-clock doubler makes the timer kernel clock equal HCLK, which is why the anchor is seeded
from `SystemCoreClock` and not from `PCLK1` (`PCLK1` is 42 MHz against an 84 MHz HCLK). So its
`now` WOULD jump under a retune. It does not today only because F411 implements no
`arch_cpu_clock_set` and takes the fallback: it carries the sole-writer cleanup (`mult` written
only by the boot anchor, never lazily recomputed inside `arch_clock_now`) but never re-anchors,
because there is no rate edge to re-anchor at. Adding a retune to this chip means adding the
re-anchor in the same commit. Note also that retuning `PPRE1` to `/4` or worse breaks the
doubler identity the anchor assumes.

**The RP2040/RP2350 console is the other half of the same trap.** Their TIMER is on `clk_ref` and
is genuinely immune, but `clk_peri` TRACKS `clk_sys`, so a `clk_sys` retune moves the UART baud
divisor and the console garbles unless the coherence tail re-derives it -- exactly like the three
not-immune chips. They are the reference model for the TIMER only, never for the console. The
general rule for the baud half: re-derive only after the TX shift register is SHIFT-IDLE
(transmission complete), not merely after the TX buffer is empty, or the byte still clocking out
is garbled; and a target rate whose clock cannot produce the console baud within tolerance is
REFUSED at the seam rather than landed with a silently lowered baud.

---

## The QEMU verification target (`boards`: `qemu`, chip `mps2`)

A runnable armv7m target validates the arch layer on real Cortex-M4:
`qemu-system-arm -M mps2-an386`. The `mps2` chip backend
(`arch/arm/chip/mps2/`) uses **semihosting** for the console (`SYS_WRITEC`) and
exit (`SYS_EXIT_EXTENDED`), so it needs no UART; its linker script maps code at
0x0 and SRAM at 0x20000000.

Two toolchain/QEMU gotchas the chip layer resolves (both documented at their fix
site):

- **Default linker script.** The pinned Arm GNU toolchain (newlib) injects no
  default linker script, so the app's board script applies cleanly. The app link
  passes its script with a **driver-level `-T`** (not `-Wl,-T`) regardless -- it
  is correct either way, and it is what the earlier Debian arm-none-eabi toolchain
  (picolibc) *required*, since picolibc's spec injected a default `-T picolibc.ld`
  unless it saw a driver-level `-T` (a `-Wl,-T` was invisible to that check and the
  two scripts collided at address 0). Keep the driver-level form. (See the `KickOS::kernel`
  interface `target_link_options`.)
- **QEMU's DWT cycle counter is frozen.** `arch_clock_now` has NO armv7m fallback at
  all -- it is a required per-chip definition (`arch_armv7m.cc`, "Monotonic clock"), so a
  board that forgets it fails to LINK. `mps2` supplies it from the
  CMSDK dual timer's first counter, free-running over 32 bits and extended to 64 in software
  (`arch/arm/chip/mps2/chip_mps2.cc`), at the SYSCLK the chip file states
  (`KICKOS_CHIP_TIMEBASE_HZ`: 25 MHz on `mps2`, 20 MHz on `an505`). SysTick counts the same
  SYSCLK, so the clock and the one-shot timer share one timebase. The DWT `CYCCNT` read is a
  *different* seam, `arch_trace_now`, whose fallback TU
  (`arch/arm/armv7m/arch_trace_now_default.cc`) real silicon keeps; `mps2` displaces that too,
  with the low word of the dual timer's count.

## The RP2040 chip (`board`: `picopi`, chip `rp2040`, armv6m) -- hardware-validated

The Raspberry Pi Pico (RP2040, Cortex-M0+) is the first KickOS target **confirmed
running on real silicon** (`apps/blink` blinks the onboard LED on GP25). Three
things make it the most involved chip bring-up so far:

- **Flash second stage (boot2) + XIP.** The RP2040 executes in place from external
  QSPI flash, but only after a 256-byte second stage configures the Synopsys SSI.
  The bootrom copies those 256 bytes to SRAM, checks a **CRC-32/MPEG-2** over bytes
  0..251 (little-endian at 0xFC), and jumps in. `boot2.S` does the minimum
  (datasheet section 4.10.3): disable the SSI, program the "03h serial read per access"
  XIP mode (`CTRLR0=0x001f0300`, `SPI_CTRLR0=0x03000218`, BAUDR=4), re-enable, then
  set VTOR and hand off to the app vector table at 0x1000_0100. It is
  position-independent (runs from a bootrom-chosen SRAM address). The build wires
  the multi-stage image: assemble+link `boot2.S` (own `boot2.ld`, <=252 bytes) ->
  `objcopy -O binary` -> `cmake/rp2040_checksum.py` (appends the CRC, emits a
  `.boot2` data blob) -> into the chip archive, force-linked with `-Wl,-u`.
  - **Driver-level `-T`, again.** The boot2 *sub-link* passes `boot2.ld` with a
    driver-level `-T` (not `-Wl,-T`) for the same reason as the app link -- required
    under the old picolibc apt toolchain, retained (harmless) under newlib.
- **No PLL -- one 12 MHz crystal drives everything.** For a first bring-up the clock
  tree is deliberately minimal (no PLL sequencing): enable the XOSC, switch
  `clk_ref` to it (so `clk_sys` follows to 12 MHz -- precise SysTick,
  `SystemCoreClock=12e6`), and point `clk_peri` at it (precise UART baud). A
  1 MHz watchdog tick feeds the 64-bit system TIMER, which is `arch_clock_now`
  (the RAW halves, hi/lo/hi re-read -- no DWT on v6-M, and core-safe if core 1 is
  ever launched). Every poll is **bounded**: a dead crystal degrades to the ROSC
  default instead of hanging.
- **Reset-release ordering is load-bearing.** A peripheral's `RESET_DONE` only
  asserts once it has a running clock. IO_BANK0/PADS_BANK0/TIMER (clk_sys/clk_ref,
  live at reset) are released first; **UART0 is clocked by `clk_peri` and must be
  released *after* the clock bring-up**: release it first and its `RESET_DONE` never
  asserts, hanging the boot with no sign of life. (This exact bug bit the first
  bring-up; the LED-bisection diagnostic localized it to the reset poll.)

No RP2040 model ships in mainline QEMU, so there is no CI run gate; the image is
build-verified (boot2 CRC recomputed, `.boot2` at 0x1000_0000, vectors at
0x1000_0100) and confirmed by flashing a Pico (BOOTSEL + `picotool load -x`).
The board is always BOOTSEL-recoverable, so a wrong boot2/clock config cannot
permanently brick it.

## The RISC-V RV32IMAC arch (boards `qemu-riscv`->chip `virt_rv32`, `esp32c6-wroom`->chip `esp32c6`)

The first RISC-V ISA (ESP32-C6 + the QEMU `virt` run target), sharing one arch
(`arch/riscv/rv32imac/`) across two chips. Closest to the RX72M model: a single
save-frame, deferred switch.

- **Instruction fetch after a store to code.** Every RISC-V chip's `-march` carries Zifencei
  (`arch/riscv/chip/<chip>/cpu.cmake`), and every hart runs `fence.i` where it starts on code a
  loader or another hart stored: `_start` on both QEMU `virt` chips, and the ESP32-C6 LP stub
  before it enters node 1's image (`lp_boot.S`). A map edit on rv64imac owes none: `sfence.vma`
  orders the fetches of later instructions, and no map edit stores to instruction memory.

- **Trap model** = a VECTORED `mtvec` table, all 32 of whose slots enter the SAME
  handler (`trap_entry`, switch.S; `kickos_rv32_init` sets the mode bit, the ESP32-C6
  core implementing vectored mode only). It saves the FULL interrupted context
  (28 GPRs + `mepc` + `mstatus` + the interrupted `sp`, 128 B), then demuxes on
  `mcause`: ecall (8/11), machine software / msip (the switcher), machine timer /
  mtip. **Which stack the frame lands on is the entry's decision, and there are
  three destinations**: a U-mode entry builds it on the interrupted thread's own
  KERNEL block (`ctx.kernel_sp`, after bounds-testing the interrupted `sp`; a U-mode
  thread with no block is refused as wild), the two M-mode causes whose frame the
  switcher stores as `outgoing->sp` (msip, ecall-from-M) keep the `sp` they
  interrupted, and every other M-mode trap uses the trusted per-hart trap stack. The
  ESP32-C6 LP core has no U-mode, so there an ecall or a deferred switch interrupting a
  thread on its own stack takes that thread's KERNEL block as a U-mode entry does.
  `gp` and `tp` stay OUT of the frame, both being U-mode writable, and are written
  from the kernel's own knowledge on every resume instead: `gp` from the link-time
  `__global_pointer$`, and `tp` from the running context's `tls_base`, the base of the
  carve below that thread's own stack. ONE frame format for a voluntary block and a
  preemptive wake -- the RX/PendSV property.
- **User trap CSRs (ESP32-C6 HP core)** = `uie`, `utvec`, `uepc` and `ucause` hold what user code
  writes there, so every switch clears them where it lands (`.Lland`): user code may use them, and
  loses them at the next switch. `ustatus` is a view of the `mstatus` each frame carries. The core
  differs from its TRM (v1.2, section 1.5.1) on three, checked on the part: `uscratch` is an illegal
  instruction in every mode, so the kernel must not touch it, `uip` keeps no write, and `utval`
  (`0x043`), which the TRM does not list, reads 0 and keeps no write. `mideleg`
  resets to `0x111`, the user software, timer and external interrupts, and nothing user code
  reaches raises one of them.
- **Context switch** = deferred via the **CLINT machine software interrupt
  (`msip`)**. `arch_switch` records `g_arch_next` + pends msip; the physical swap
  ALWAYS happens in the msip trap (`.Lswitch`). Held off while an IrqLock masks
  `mstatus.MIE`. The CLINT base is chip-provided (`g_clint_msip`).
- **Syscall** = **`ecall`** -> `svc_trampoline` running **M-mode (privileged) with `sp`
  at the saved frame** (mret with `MPP=M`): the calling thread's own KERNEL block for a
  U-mode caller or an LP-core thread, the `sp` the trap interrupted for any other M-mode
  one. Either way the
  continuation is per-thread (the arch.h contract) and the msip switcher freezes a
  blocking dispatch on that same stack, `sp` being callee-saved across it. This arch
  selects `ARCH_KERNEL_STACKS_MANDATORY` (`arch/Kconfig`), so `KICKOS_KERNEL_STACKS`
  resolves to 1 on every board and the entry compiles no red-zone path beside the
  transfer. The frame keeps the caller's `mstatus` (`MPP`=caller priv) for the return;
  `mepc`+4 skips the (4-byte) `ecall`.
- **Critical section** = `mstatus.MIE` (clear via `csrrci`, restore via `csrs`);
  `arch_in_isr` reads `g_isr_depth` (bumped only by the timer/external paths).
  `arch_idle_wait` = `wfi`.
- **Trace clock** = the `rdcycle` CSR (32-bit raw; `mcounteren` lets U-mode read
  it) **where the core implements Zicntr, which is a per-CHIP fact**: legal on
  `virt`, an illegal instruction on the ESP32-C6 HP core in every mode, so
  `CHIP_ESP32C6` selects no `HAS_TRACE_CLOCK` and telemetry there is refused at
  configure. **Clock/one-shot timer** are chip-provided (virt: CLINT
  `mtime`/`mtimecmp`; C6: the core-local CLINT `MTIME`/`MTIMECMP`, which count the CPU
  clock, so the boot refuses a CPU clock that is not 160 MHz >> n).
- **PMP**: a **permissive bootstrap entry** (one TOR entry, pmpaddr0 = `0xFFFFFFFF`,
  pmpcfg0 = TOR + RWX, U-accessible) is set in `kickos_rv32_init`. It is TOR and not the
  all-ones NAPOT idiom because the ESP32-C6 PMP does not treat all-ones NAPOT as
  match-everything. RISC-V is fail-CLOSED: once PMP is
  implemented, a U-mode access with no matching entry FAULTS (unlike ARM, where
  unprivileged is unrestricted until the MPU clamps). So without this, an
  unprivileged thread can't fetch its first instruction. Per-task PMP enforcement
  landed at **M2**: `kickos_arch_mpu_load` programs the data and stack PMP entries (0..7, NAPOT) where the
  switch lands, after the physical swap (+ `arch_mpu_region_encodable` for the grant check). The user code window is not in a task's set: `kickos_rv32_init` writes it once as a TOR pair (entry 8 OFF at the first image's code, entry 9 TOR, R and X, at the end of the last image's), turns off every entry the kernel does not program (1 to 7 until the first load, and 10 to 15), reads them all back, and refuses the boot when the code window did not take or an entry did not clear: a core with fewer entries ignores the writes, and an entry a boot stage locked refuses them until reset. `arch_mpu_code_window_holds` lets the kernel's pointer checks accept a range inside it. **Enforced on qemu-riscv
  and on the ESP32-C6**, whose peripherals also need its APM opened (`architecture.md`). No F/D extension -> soft-float, so the switch banks no FP.
- **`gp` anchor for full-C++ under MPU** -- RISC-V small-data addresses globals as
  `gp + imm` from one `__global_pointer$`. For a full-C++ app under per-domain
  enforcement the anchor MUST sit **inside the app's granted data region**: the
  runtime's small globals (`eh_globals`, `_impure_ptr`, the FDE registry heads) and a
  `-fexceptions` TU's `gp`-relative EH references (`DW.ref.*`, LSDA datarel) all live
  in that window, so an out-of-region anchor faults an unprivileged throw. Contract:
  link `PROVIDE(__global_pointer$ = ...)` within the app-data block, and compile the
  KickOS libs `-msmall-data-limit=0` so they emit no small-data and vacate the window
  (else granting it would hand a U-thread the kernel's own scheduler small-data). App
  TUs stay compiled *with* small-data so unwinding works. Folds into the app-data grant
  at +0 regions. `switch.S`'s restore epilogue reloads `gp` from `__global_pointer$` under
  `.option norelax` on every dispatch: the anchor sits in a window U-mode can write, so a
  thread-set `gp` would otherwise corrupt the next thread's small-data addressing. ARM and RX
  have no small-data model and skip this.
- **`arch_irq_inject`** (a line raised from software, as its device would) uses the
  **supervisor software interrupt** (`mip.SSIP`, `mcause`=1) as a private channel --
  the RISC-V analog of the host sim's `raise(SIGUSR1)`. The **PLIC has no
  software-generated interrupt** (unlike the Cortex-A GIC's SGIs; QEMU faithfully
  rejects a software pending-write), so a real device IRQ cannot be faked through
  it. Masking is a software bitmask (the sim's `irq_masked` twin), and on rv64imac a
  device line is also gated at the chip's controller through `arch_rv_hw_mask` and
  `arch_rv_hw_unmask`, on QEMU `virt` the PLIC enable bit of the calling hart's context;
  a raise on a masked line latches one-deep (redelivered at the next unmask). The bench's
  IRQ-entry-latency sample and the IRQ self-tests (`irq_thread_ctx` /
  `irq_as_event` / `irq_mask_coalesce`) run on `virt` this way.
  SSIP needs S-mode (present on the QEMU virt CPU); the C6 is M/U-only, so its
  inject routes to an interrupt-matrix "from-CPU" line. On rv64imac a
  device interrupt is received through the PLIC as the supervisor external interrupt
  (`sie.SEIE`, `scause` 9), which a chip enables by answering nonzero from
  `arch_rv_hw_init`.

### One frame for every RISC-V switch

A thread that blocks and a thread that is preempted are saved alike, 30 words each way, and every rv32
switch is a trap. A second, shorter frame for a thread that blocks was measured and refused. On the
ESP32-C6 the most it could save is 167 cycles a switch: 3.9 percent of an 8-byte call and reply (4326
cycles), 6.9 percent of a handoff between two threads (2420 cycles). The expected saving was about two thirds
of that. The price is two frame layouts at each of the four places that resume a thread. rv32 is not the
slow one either: the save, the restore and the protection commit take 219 cycles there and 327 on the
STM32F411. That Arm figure is a floor: neither the hardware's own stacking nor the MPU descriptor write is
in it.

The Zcmp push and pop instructions fit only that shorter frame. The RP2350's RISC-V cores have them, the
ESP32-C6 does not.

What would reopen it: a real workload where the switch is a tenth of the handoff or more, an rv32 target with F
or D registers, a round trip that takes more than one such switch, or a corrected Arm measurement below
219 cycles.

### The QEMU verification target (`board`: `qemu-riscv`, chip `virt`)

A runnable rv32imac target validates the arch on real emulated RISC-V:
`qemu-system-riscv32 -M virt -bios none -nographic -semihosting`. `-bios none`
runs our image directly in **machine mode** (no OpenSBI). The `virt` chip
(`arch/riscv/chip/virt_rv32/`) uses the standard CLINT (`mtime`/`mtimecmp` @ 10 MHz,
`msip`) + RISC-V **semihosting** for the console (`SYS_WRITEC`) and exit
(`SYS_EXIT_EXTENDED`) -- the mps2 model -- so it needs no UART; the image links to
run from DRAM at `0x8000_0000`. `ctest --preset qemu-riscv` boots `hello` and
asserts the ping-pong (reset -> scheduler(msip) -> ecall syscalls -> CLINT timer ->
semaphore reschedule). The C6 board (`esp32c6-wroom`, chip `esp32c6`) runs on hardware, its record in
[boards.md](boards.md).

---

## Verification status

The arch backend **cross-compiles clean** for Cortex-M4/M3, and the **spike is
empirically validated on QEMU Cortex-M4**: `ctest --preset qemu` boots `hello`
and asserts the two userspace threads ping-pong -- exercising reset -> C-runtime ->
scheduler start (PendSV first switch) -> **SVC-trampoline syscalls from both a
privileged and an unprivileged thread** -> SysTick one-shot driving `sleep` ->
semaphore block/wake reschedule, all on a real Cortex-M4 core. The #1 M1 risk is
retired.

Since then the chip layer has been brought up on real hardware across the fleet -- `mk64f` (M1
baseline + SYSMPU enforcement + the first unprivileged MMIO drivers), **`rp2040` running on a
real Raspberry Pi Pico** (see the RP2040 section), and the other boards `boards.md` lists. The
STM32 chips reuse the `mps2`/`mk64f`/`rp2040` patterns.

Hardware MPU enforcement is **done** (M2): the cross-domain trap is silicon-proven on SYSMPU,
PMSAv6-M/v7/v8, RISC-V PMP and the RX MPU. For a new port that means enforcement is part of the
seam you implement, not a later milestone -- `arch_mpu_encode` and `arch_mpu_encode_stack`,
`kickos_arch_mpu_load` (program a set now: where a switch lands, and for a self-grant),
`arch_mpu_region_encodable`, and `arch_reserved_blocks`, which a chip file generates from its
`owner: kernel` devices, the host tool refusing a protecting file that marks none and does not say
`reserved: none`, and which a chip without one defines, with no fallback TU, so omitting it is a link
error. See `architecture.md` (Memory domains) and `invariants.md`
(`mpu-apply-on-every-switch-in`, `grant-refuses-kernel-reserved-blocks`).
