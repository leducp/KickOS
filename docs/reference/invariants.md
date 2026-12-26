<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# KickOS invariants

> Reference (code-synced). The guarantees the project keeps: what holds for a user, an
> integrator or a porter, across the arch seam, the kernel, the per-arch backends and the
> docs. Each entry states a guarantee, not its mechanism: the mechanism lives in the files
> its `source` line names and on the reference pages (`porting.md` for what a port owes,
> `architecture.md` for the design). A change must not break a guarantee, and a changed
> guarantee needs the maintainer. A defect, a gap or a property no run proves is not an
> invariant and is recorded in `TODO.md`.
>
> An `applies` line that does not name an arch means "audit it too", not "exempt"; the
> per-arch N/A reasons are in `porting.md`. A `source` line cites symbols, not line
> numbers, and names the tests that witness the guarantee. "(was: ...)" lists the ids an
> entry replaced.

## Context switch & FP save/restore

- **`switch-preserves-thread-state`** -- A thread resumes with exactly the state it was switched out with: its registers, its flags, its FP, vector and accumulator state where the core has them, and its privilege, so a thread blocked inside a system call resumes privileged. Two exceptions: on LX6 a cooperative switch keeps FCR and FSR but leaves the caller-saved FP registers, BR and the MAC16 state to the compiler, as a call does; and on armv7m and armv6m at `KICKOS_KERNEL_STACKS` 1 a context saved off its own kernel block (the syscall return window) resumes at its resting privilege. A thread's first switch-in starts from its initial frame like any saved context. A system call returns its caller at exactly the privilege it was issued at: a privileged caller is never demoted, an unprivileged one never raised.
  - *applies:* context switch, syscall return; every arch. FP state: armv7m with an FPU, rxv3 (FPSW, accumulators, DPFPU file), xtensa lx6 (FCR/FSR across every switch; f-registers, BR and MAC16 across a preemptive one); privilege: armv7m, armv6m, rx
  - *source:* the `arch_context` offsetof static_asserts beside each arch's context (armv7m, rxv3, lx6, rv64imac `KICKOS_RV64_CTX_OFF_*`) and arch_context_init; arch/arm/armv7m/switch.S and arch/arm/armv6m/switch.S (PendSV_Handler, svc_trampoline); arch/rx/rxv3/switch.S; arch/xtensa/lx6/switch.S and arch/xtensa/chip/esp32/startup.S; user/apps/common/fp_switch; porting.md "Context switch and thread state, per arch" (was: switch-frame-matches-init, npriv-banked-on-switch, fp-armv7m-lazy-frame, fp-rx-full-context, fp-xtensa-caller-saved, syscall-restores-resting-priv)

- **`kernel-entry-leaves-thread-fp-state`** -- A trap, interrupt or system call never changes the interrupted thread's FP, vector or accumulator state. On x86_64 only a switch saves and restores it; on rxv3 the syscall fastpath also banks it and puts it back when it does not switch.
  - *applies:* kernel entry, FP save/restore; x86_64 (x87, SSE, AVX), rxv3 (FPSW, accumulators, DPFPU file)
  - *source:* arch/x86/x86_64/switch.S and arch_x86_64.cc (kickos_x86_64_isr); cmake/x86_64_boot.cmake (KICKOS_X86_64_KERNEL_FLAGS); tests/static/check_image_rules.sh (x86_64_kernel_vec); arch/rx/rxv3/arch_rxv3.cc (the first-level ISRs); porting.md "Kernel entry leaves FP state alone" (was: x86-64-kernel-no-vector-state, rx-kernel-irq-no-fp-state)

## Critical section & interrupt-priority bands

- **`irqlock-nesting-safe`** -- IrqLock sections nest: leaving one restores exactly the interrupt state that held on entry, so an inner section never unmasks what an outer one masked. While a core holds an IrqLock, no interrupt in the lock's band runs on that core, and every device interrupt is in that band (`device-irq-in-maskable-band`).
  - *applies:* critical section / IrqLock; all arches
  - *source:* kernel/include/kickos/irqlock.h (IrqLock); arch/include/kickos/arch/arch.h (the seam); each arch's arch_irq_save / arch_irq_restore (armv7m's with its DSB+ISB); porting.md "The critical section" and "Letting an interrupt in" (was: basepri-write-needs-barrier)

- **`device-irq-in-maskable-band`** -- Every device interrupt is masked by IrqLock from the moment its line is enabled: no device interrupt can preempt an IrqLock section.
  - *applies:* ISR priority bands; armv7m, armv6m, rx, xtensa
  - *source:* arch/arm/common/arch_arm_common.cc (arch_irq_unmask); arch/arm/armv7m/isa/arm_isa.h (kickos_arm_irq_line_prio); arch/arm/armv7m/regs.h (PRIO_DEVICE); arch/rx/rxv3/arch_rxv3.cc (arch_irq_unmask) and regs.h (IPL_DEVICE); arch/xtensa/lx6/include/kickos/arch/irq_inline.h (KICKOS_LX6_IRQ_LOCK_LEVEL); porting.md "Interrupt bands and the deferred switch"

- **`deferred-switch-lowest-band`** -- A switch requested from an ISR takes effect only after every interrupt handler has finished and after the requester's IrqLock section ends.
  - *applies:* deferred-switch model, ISR bands; armv7m, armv6m, rx, xtensa
  - *source:* arch/arm/armv7m/switch.S (PendSV_Handler) and regs.h (PRIO_PENDSV); arch/rx/rxv3/arch_rxv3.cc (kickos_rxv3_init, IPL_PENDSW); arch/xtensa/lx6/arch_xtensa.cc (g_arch_switch_pending) and arch/xtensa/chip/esp32/startup.S (the level-1 exit); porting.md "Interrupt bands and the deferred switch"

## Deferred switch & blocking model

- **`slay-claims-a-parked-frame`** (`KICKOS_KERNEL_CORES > 1`) -- Above one core, slaying a thread never rebuilds a context a core is still running on: the victim's context is rebuilt only once it is parked.
  - *applies:* slay, deferred switches above one core; kernel + every SMP backend
  - *source:* kernel/sched/policy_fifo_rr.cc (available_to); kernel/sched/sched.cc (switch_book, frame_live_on); kernel/sync/klock.cc (kickos_switch_unlock); tests/unit/slaypeer/peer_slay.cc; tests/unit/isrresume/isr_resume.cc

- **`no-block-from-isr`** -- A blocking call (a wait, a sleep, any park) is legal only from thread context; from an ISR it panics.
  - *applies:* deferred-switch model, sync primitives; kernel + all arches
  - *source:* kernel/sched/sched.cc (detach_current's arch_in_isr panic); kernel/sync/sync.cc (wq_block, word_wait)

- **`thread-exit-completes`** -- Thread exit always runs to its end on every arch: an exited thread runs no further user code, every thread joining it is woken, and termination runs when the last non-idle thread leaves.
  - *applies:* thread exit, deferred-switch model; every arch
  - *source:* kernel/sched/sched.cc (exit_current's waiter scan and its arch_idle_wait park, sched::wake's EXITED clause); tests/unit/schedwake/wake_dying.cc (was: exit-parks-for-deferred-switch, wake-from-a-thread-that-will-not-run-again-must-not-switch)

- **`cap-teardown-sweep-is-preemptible-and-must-resume`** -- A dying thread's capability teardown is preemptible: it never holds interrupts masked for longer than one chunk, and it always completes even when switched out mid-sweep, on every death path, a cancel taken at a park included.
  - *applies:* capability teardown, scheduler core; every arch
  - *source:* kernel/syscall/cap.cc (cap_teardown); kernel/sched/sched.cc (exit_current); tests/unit/schedwake/wake_dying.cc; tests/unit/parkdeath

## Syscall, privilege & the user/kernel boundary

- **`syscall-in-priv-thread-context`** -- Every system call that reaches `syscall_dispatch` runs there privileged in thread context, on a stack only the calling thread owns, so any such call may block and many threads may be blocked in system calls at once without touching each other's state. An IPC fastpath may instead complete a call inside its trap.
  - *applies:* syscall + privilege + resume-inline; armv7m, armv6m, rx, rv32imac, rv64imac, x86_64 (xtensa: plain call, trivially satisfied)
  - *source:* arch/include/kickos/arch/arch.h (the arch_syscall contract); arch/arm/armv7m/switch.S (SVC_Handler, svc_trampoline); Kconfig (KICKOS_KERNEL_STACKS); arch/xtensa/lx6/arch_xtensa.cc (arch_syscall); porting.md "The syscall entry, per arch"

- **`x86-64-entry-trusts-no-caller-stack`** -- On x86_64, ring 0 never dereferences a stack pointer the caller chose and runs no kernel C with RFLAGS.AC set: `SYSCALL` clears it, and an interrupt or exception entry, which arrives with the interrupted code's AC from either ring, clears it before it calls C.
  - *applies:* syscall, interrupt and exception entry; x86_64
  - *source:* arch/x86/x86_64/switch.S (kickos_x86_64_syscall_entry); arch/x86/x86_64/ring3_x86_64.cc (IA32_FMASK); arch/x86/x86_64/trap_x86_64.S (kickos_x86_64_trap_common); arch/x86/x86_64/include/kickos/arch/desc.h (ist_nmi, ist_machine_check); tests/static/check_x86_64_entry_cld.sh; porting.md "The syscall entry, per arch" (split from: syscall-in-priv-thread-context)

- **`trap-return-atomic`** -- A return from a trap or exception into a thread cannot be split by an interrupt: no interrupt is taken while the return state is staged and not yet consumed, so the return lands at the right PC with the right privilege.
  - *applies:* trap/syscall return, critical section; armv7m, armv6m, rx, xtensa, rv32imac, rv64imac
  - *source:* arch/riscv/rv32imac/switch.S (.Lrestore); arch/rx/rxv3/switch.S (RTE); arch/xtensa/chip/esp32/startup.S; arch/arm/armv7m/switch.S (svc_trampoline); porting.md "Trap return"

- **`user-cas-fails-across-a-return`** -- (1) A user `kickos_user_cas` interrupted between its load and its store never commits once the kernel has run anything in between: the store fails and the user loop retries. (2) No interrupt handler writes a user word; every kernel write of a user word runs in thread context.
  - *applies:* user compare-and-swap, every return to user mode, the kernel's word access; every arch
  - *source:* user/src/arch/armv6m/user_cas.S and user/src/arch/rxv3/user_cas.S; each arch's switch.S (the rewind, the `clrex`, `.Lrestore`'s sc, F_SCOMPARE1); arch/include/kickos/arch/atomic_cas_masked.h; tests/unit/atomiccas; selftest (`user_cas_switched_out`); user/apps/common/ucasrewind and tests/integration/check_rewind.sh; porting.md "Compare-and-swap at both levels"

- **`user-atomics-ride-the-user-cas`** -- In user code, a compiler read-modify-write of 1, 2 or 4 bytes is atomic against every thread of the same kernel instance on every arch, never blocks, and orders at least as its memory-order argument asks. An 8-byte one fails to link on armv6m and rxv3. It is not atomic against a thread of another AMP instance.
  - *applies:* the compiler's atomics in user code, libstdc++'s reference counts; armv6m and rxv3 (every other arch: the compare-and-swap instruction)
  - *source:* user/src/user_atomic.cc; conan/toolchain/conanfile.py (`_check_lock_policy`); tests/unit/useratomic; tests/integration/check_uatomic.sh

- **`mutex-word-is-keyed-on-its-memory`** -- A user word the kernel waits on is identified by the physical memory it lives in, so one frame mapped at two addresses, in one space or two, is one word, and a static in a space's private data is a separate word per space.
  - *applies:* the keyed wait's word, the user/kernel boundary; every backend
  - *source:* kernel/syscall/word.cc (word_ref, word_open, word_key); kernel/sync/sync.cc (record_find, record_take); tests/unit/sysdispatch/word_ref.cc; tests/unit/wordref; selftest (the contended word arms)

- **`word-call-admission`** -- Before reading a word, every word call refuses, in this order, a misaligned word (-KOS_EINVAL), a word in device memory (-KOS_EINVAL), a word the caller cannot write (-KOS_EFAULT), a word in memory other than normal cacheable memory (-KOS_EINVAL), and under `KICKOS_AMP_SHARE` a word in the partition's user share (-KOS_EINVAL). A call of one kind (mutex or plain wait) on a word parked as the other kind answers -KOS_EINVAL, and a mutex word naming anyone but its recorded owner answers -KOS_EINVAL. A cleared `KOS_WORD_WAITERS` on a live mutex record is set again.
  - *applies:* the keyed wait's word, the user/kernel boundary; every backend
  - *source:* kernel/syscall/word.cc (word_ref, word_open, word_writable); kernel/syscall/syscall_mem.cc (thread_writable_ok, thread_writable_found); kernel/sync/sync.cc (lock_attempt, unlock_attempt); tests/unit/sysdispatch/word_ref.cc; tests/unit/mutextimed; tests/unit/ampshare/share_word.cc (split from: mutex-word-is-keyed-on-its-memory)

- **`a-waiter-can-always-write-its-word`** -- A waiter can always write its word: any call that takes that write reach away (an unmap, a stack free, a retype) first ends those waits with -KOS_EFAULT. On a translating board a forged owner id counts only for a thread that can write the word, so in private memory an id naming a thread of another space is taken as if its owner had died, while one naming a live thread of the same space is waited on like any owner.
  - *applies:* the keyed wait's word, thread exit, unmap and retype; every backend (a region board's reach shrinks only by its own thread)
  - *source:* kernel/sync/sync.cc (word_reach_lost); kernel/syscall/word.cc (word_could_hold); kernel/include/kickos/aspace.h (aspace_remap_takes_write); tests/unit/sysdispatch/word_ref.cc; selftest (the unmap and retype arms) (split from: mutex-word-is-keyed-on-its-memory)

- **`trap-path-reseats-a-caller-owned-register-before-using-it`** -- No trap entry computes a kernel address through a register the interrupted thread controls (on RISC-V: gp, tp, sp).
  - *applies:* trap entry, privilege boundary; rv32imac (rv64imac seats its anchor from a link-time word)
  - *source:* arch/riscv/rv32imac/switch.S (the seat at trap entry, the re-anchor in .Lrestore, `.option norelax`); porting.md "The RISC-V RV32IMAC arch"

- **`riscv-tp-is-the-resuming-threads-own`** -- On RISC-V a resumed thread never sees a `tp` another thread left, so `tp` carries nothing between threads.
  - *applies:* context switch, isolation; rv32imac, rv64imac
  - *source:* arch/riscv/rv32imac/switch.S and arch/riscv/rv64imac/switch.S (.Lrestore); user/apps/common/selftest/main.cc (`tp_switched_in`)

- **`v8m-psplim-names-the-live-stack`** -- On a core with stack limit registers (ARMv8-M Mainline: an505, rp2350), every thread-mode stack overflow is caught: the hardware checks every SP write and exception entry against a limit that leaves room for the register blocks software pushes below SP. An unprivileged overflow kills its task, one in privileged code or on the main stack panics, and the report of a main-stack overflow never runs on the main stack.
  - *applies:* stack bounds, fault isolation; armv7m on `an505` and `rp2350` (qemu-m33 and every pizero2350 preset)
  - *source:* platform/an505/chip.yaml and platform/rp2350/chip.yaml (`stack_limit`); arch/arm/armv7m/include/kickos/arch/armv7m_trap_stack.h; arch/arm/armv7m/switch.S; arch/arm/armv7m/arch_armv7m.cc (kickos_armv7m_stkof); arch/arm/chip/rp2xxx/rom_call.S; tests/integration/check_faultsurvive.sh, check_pspguard.sh and check_splim_plant.sh (`stkof`); porting.md "ARMv8-M stack limit registers"

- **`no-return-takes-privilege-from-thread-memory`** -- At `KICKOS_KERNEL_STACKS` 1, no return into a thread takes its privilege state (return PC, status word, privilege bits) from memory that thread or any thread of its task can write, and no saved privileged context rests in such memory. At 0 (armv7m without an MPU, so with no privilege boundary) a system call enters its privileged trampoline and returns through a frame on the caller's own stack.
  - *applies:* every return into a thread, privilege; armv7m, armv6m, rv32imac, rxv3
  - *source:* arch/arm/armv7m/include/kickos/arch/context.h (arch_context::exc_return); arch/arm/armv7m/switch.S and arch/arm/armv6m/switch.S (SVC_Handler, PendSV_Handler, SCRUB_FRAME); arch/arm/common/fault_resume.h; arch/riscv/rv32imac/arch_rv32imac.cc (arch_context_init); arch/rx/rxv3/arch_rxv3.cc (kickos_rx_soft_trap_report); selftest (`parked_frame_exc_return`, `parked_frame_ipsr`, `svc_in_it_block`), `privwindow`, `faultsurvive` (`swtrap`, `forge`, `mppforge`, `wildspin`), `svcfp`; porting.md "Context switch and thread state, per arch" (was: npriv-banked-on-switch)

- **`user-thread-return-via-syscall`** -- A thread whose entry function returns exits cleanly, as if it called the exit system call, whatever its privilege.
  - *applies:* syscall + privilege, thread exit; armv7m, armv6m, rx, rv64imac
  - *source:* each arch's arch_context_init (the return address by privilege); kernel/task/image.cc (kickos_image_thread_return); user/src/syscall_stubs.cc (kickos_user_thread_return); kernel/thread/thread.cc (kickos_thread_return)

- **`task-within-its-budget-finds-its-slot`** -- Every task has a fixed budget per kind (`KOS_BUDGET_KINDS`), set when the system is built; a budget a task states below what its composition shows it holding is refused. A task within its budget always finds its slot whatever other tasks hold, and the endpoint the kernel's standard output keeps has a slot of its own; a take past the budget is refused before any slot is claimed (-KOS_EAGAIN, NULL from `kos_ram_alloc`). What a task uses is what it holds now, so a close, an unbind or a death gives it back; capability slots come back only when the holding thread's death sweep ends.
  - *applies:* syscall object pools, threads, memory; kernel (all arches)
  - *source:* user/include/kickos/sys/budget.h (`KOS_BUDGET_KINDS`); kernel/task/task.cc (`task_budget`, `task_usage`, `task_admit`); kernel/syscall/cap.cc (`task_object_usage`); tools/compose/kickos_compose/supply.py (`check_budgets`); tests/unit/taskbudget; user/apps/common/budgetwit; architecture.md "Task budgets"

- **`root-unprivileged-idle-alone-privileged`** -- Only the idle threads, one per kernel core, are privileged, for the life of the system: root and every spawned thread are unprivileged from their first instruction on every board, and no knob, preset or call changes that. A spawn cannot express privilege, so no path lets an unprivileged thread obtain it.
  - *applies:* kernel init, syscall, user/kernel boundary; kernel (all arches), every board
  - *source:* kernel/init/kmain.cc (idle_attr / root_attr); kernel/include/kickos/thread.h (ThreadAttr::privileged default); user/include/kickos/sys/abi.h (kos_thread_params); user/apps/common/rootfault (was: privilege-escalation-gated)

- **`panic-call-scope`** -- A panic call by root or by a holder of `AUTH_SYSTEM` ends the system (root's return: `init-return-is-shutdown`); a panic call by any other thread ends only its task with `KOS_EXIT_PANIC`.
  - *applies:* panic, syscall; kernel (all arches)
  - *source:* kernel/syscall/syscall.cc (the KOS_SYS_PANIC arm); user/apps/common/panicgate (case 6) (split from: root-unprivileged-idle-alone-privileged)

- **`no-core-holds-a-dead-space`** -- A core's translation base always names the space of the thread it runs or the boot root, so no core ever holds the root of a task that has lost its last member.
  - *applies:* address spaces, thread exit; every translating backend
  - *source:* kernel/sched/sched.cc (exit_current, aspace_install_boot, Thread::left_space); kernel/mem/aspace.cc (aspace_release); tests/unit/deathspace; tests/unit/reentseat; user/apps/common/taskleave (split from: root-unprivileged-idle-alone-privileged)

- **`fault-kills-the-unprivileged-thread-task`** -- Where fault isolation is built (`KICKOS_FAULT_ISOLATION`: a privilege ring and a backend that ports it, the sim on an x86_64 host only), a fault taken by unprivileged code in thread context kills that thread's whole task, and the system keeps running unless that thread was the last one live; every other fault (privileged code, ISR, syscall dispatch, a thread already dying, a fault the backend cannot contain, such as an armv8a SError) panics, as every fault does elsewhere. This holds on flat boards too, root included.
  - *applies:* fault handling, privilege, thread exit; armv7m, armv6m, armv8a, rv32imac, rv64imac, rxv3, x86_64, sim, where `KICKOS_FAULT_ISOLATION` is built
  - *source:* kernel/init/fault.cc (kickos_fault_kill_thread, kickos_thread_fault_exit); arch/include/kickos/arch/arch.h (arch_fault_is_user_thread); kernel/sched/sched.cc (exit_current, where `dying` is set); user/apps/common/faultsurvive and tests/integration/check_faultsurvive.sh; porting.md "Fault-isolation contract"

- **`contained-fault-keeps-the-console`** -- A contained fault never takes the console from its owner or wedges it: the system keeps a working console after a task dies. The fault record is printed later in thread context by whoever owns the console (the kernel or a published driver), ahead of any line sent after the fault, or once the driver has ended where the fault ends the driver too, and printing it never blocks the dying thread on a busy or dead driver: each line waits a bounded time for room and is dropped where that wait fails (the channel wedged, a wait on the dying thread's own task, a cancel while waiting). A stub never prints another thread's fault facts; a second fault can overwrite a record before its stub prints, and that stub then reports its PC lost.
  - *applies:* fault handling, console, diagnostics; armv7m, armv6m, rv32imac, rv64imac, rxv3, sim
  - *source:* each arch's fault reporter (the kill test ahead of any output); kernel/init/fault.cc (FaultRecord::owner, kickos_fault_record, kickos_thread_fault_exit); kernel/init/console.cc (krecord_end); kernel/init/console_tx.cc (console_held_*); tests/unit/consolehold; tests/unit/faultline; tests/integration/check_sim_pubpanic.sh and check_sim_faultsurvive_pub.sh; console.md "A fault record while a driver owns the console"; porting.md "Fault-isolation contract" (was: fault-kill-path-never-enters-panic, fault-record-is-printed-only-by-its-owner)

- **`fault-frame-untrusted-until-proved`** -- The kill path never reads a fault frame it has not proved the faulting thread really produced (stacked whole, inside the thread's own stack); a panic report reads one only where the read cannot fault again, and where the core has stack-limit registers marks a stack-overflow frame the limit clamped unverified. On ARM a wild or overflowed unprivileged stack, a stacking abort, or a fault taken from Non-secure state kills only the thread's task, never the system, unless the thread has no exit stack (no thread, idle, no recorded stack), where the fault panics; the record gives the PC only from a proved frame (so a fully stacked overflow frame inside the thread's stack supplies one, and an imprecise bus fault's PC is marked unverified) and says PC unknown otherwise. A privileged fault panics. An imprecise bus fault with no other fault status and a zero HFSR, that preempts a handler at its entry barrier while the interrupted thread is unprivileged and the handler's return names Secure thread mode on the PSP, is charged to that thread and its kill is deferred until the handler finishes; any other fault taken over a handler panics. Bring-up leaves Non-secure state nothing and refuses to boot if any of its settings did not take.
  - *applies:* fault handling, memory safety; armv7m, armv6m, rv32imac, rv64imac, rxv3 (sim: no guest frame)
  - *source:* kernel/init/fault.cc (kickos_fault_frame_trusted, kickos_fault_frame_on_kernel_stack, kickos_fault_stack_top); arch/arm/armv7m/arch_armv7m.cc (arch_fault_is_user_thread, armv7m_entry_fault_is_threads); arch/arm/armv7m/include/kickos/arch/armv7m_fault_frame.h; arch/arm/armv6m/arch_armv6m_fault.cc; arch/arm/common/fault_resume.h; tests/unit/v6mframe; tests/integration/check_faultsurvive.sh; porting.md "Fault-isolation contract"

- **`fault-exit-status-reaches-the-creator`** -- A task ended by a fault reports `KOS_EXIT_FAULT` (139) to its creator through `kos_task_state`, distinct from a panic's 132, and 139 is the process status when the faulting thread was the last one live. The first end not caused by a cancel latches the status, so a fault still answers 139 though its siblings leave later as cancelled; an essential thread's death answers 139 unless the task had already ended, and a task whose end a canceller caused answers `KOS_EXIT_CANCELLED`.
  - *applies:* thread exit, join, fault handling; kernel (all arches)
  - *source:* cmake/exit_geometry.cmake (KOS_EXIT_FAULT); kernel/sched/sched.cc (exit_current); kernel/task/task.cc (task_end, task_state_call); selftest (task_exit_member_fault) (was: task-scoped-death-and-a-cancel-that-reaches-every-park)

- **`every-syscall-caller-holds-a-pool-slot`** -- Root's thread slot is retired for the life of the system, so no later thread can ever be taken for root or inherit its authority.
  - *applies:* syscall, thread pool, kill gate; kernel (all arches), every board
  - *source:* kernel/init/kmain.cc (root's ThreadPool::alloc and the ROOT_INDEX assert); kernel/include/kickos/thread.h (ThreadPool::is_root); kernel/syscall/syscall.cc (KOS_SYS_EXIT); tests/unit/taskpool; architecture.md "Root's thread slot"

- **`user-args-validated-at-boundary`** -- Every user-supplied argument is checked at the system call boundary: a bad scalar, a buffer outside what the caller may reach (on a flat build, outside the chip's linker-defined memories), or one that stops being reachable mid-copy answers a negative -KOS_E* code (-KOS_EFAULT for a buffer), never a kernel panic or an out-of-bounds kernel access. One `KOS_SYS_KCONSOLE_WRITE` call takes at most 4096 bytes, and one that already sent bytes answers their count; the stdout writer calls again for the rest. A party whose buffer a refused copy partly wrote is always told it failed, never handed 0.
  - *applies:* user/kernel boundary; kernel (all arches)
  - *source:* kernel/syscall/syscall.cc (the dispatch `default:`, the KOS_SYS_KCONSOLE_WRITE clamp); kernel/irq/irq.cc (irq_line_admit); kernel/syscall/syscall_thread.cc (thread_create_call's prio bounds); kernel/syscall/syscall_mem.cc (user_range_ok, access_copy); kernel/syscall/syscall_ipc.cc (the ep_copy sites); arch/common/arch_ram_common.cc (the flat whitelist); user/apps/common/panicgate; selftest (ipc_one_buffer_both_ends, recv_buf_unmapped); ipc-call-reply.md "A copy the boundary check cannot promise"

- **`syscall-return-abi`** -- A system call that fails returns a negated -KOS_E* code whose magnitude and meaning mirror POSIX; success is non-negative. A call that also answers one 32-bit value, a new capability for instance, answers it in the result registers beside the status, and the library stores it through the caller's pointer: a null or misaligned pointer answers -KOS_EINVAL with nothing done. One the caller cannot write faults the caller where the library stores through it, as far as the board protects that memory. A call that creates a capability stores KOS_CAP_NONE there before it enters the kernel, so that fault leaves nothing created; a capability whose handle was never stored ends with the thread that holds it. For `kos_thread_create`, `kos_task_create`, `kos_frame_map` and `kos_window_get` the kernel writes through the pointer itself, and where it cannot it takes back what it did and answers -KOS_EFAULT. `kos_task_state` takes a null pointer from a caller that wants no exit status. The exceptions to the error codes are `kos_ram_alloc` (NULL on failure) and the clock calls `kos_cpu_clock_hz`, `kos_cpu_clock_set` and `kos_periph_clock_hz` (a rate in Hz, 0 meaning unknown or not done). -KOS_ETIMEDOUT means nothing happened for the caller (except a far send). -KOS_ENOMEM, -KOS_EAGAIN, -KOS_EOVERFLOW and -KOS_EMFILE are distinct exhaustions and never collapsed. -KOS_EOWNERDEAD returns with the mutex held.
  - *applies:* user/kernel boundary, syscall ABI; kernel (all arches) + userspace wrappers
  - *source:* system/include/kickos/sys/errno.h; user/include/kickos/sys.h; kernel/syscall/syscall.cc (every dispatch return site, answer); user/src/syscall_stubs.cc (value_call, mint_call); tests/unit/valuecall; tests/unit/sysdispatch/cap_deliver.cc; ipc-call-reply.md

- **`handle-not-pointer-across-boundary`** -- No kernel pointer crosses the user/kernel boundary: kernel objects are named by handles, and a stale handle fails to resolve rather than naming a recycled object.
  - *applies:* user/kernel boundary; kernel (all arches)
  - *source:* kernel/syscall/cap.cc (cap_resolve_e); kernel/include/kickos/instance.h (the generational slot pools)

- **`ring0-reaches-user-pages-only-through-kaccess`** -- On a translating backend the kernel never touches a user page through the user's own address. Where the hardware offers a guard (PAN or the reserved empty root, SUM clear, SMAP and SMEP), it is on for every kernel instruction on every core from bring-up and no frame the kernel builds or entry ring 3 makes lifts it, except that an x86_64 interrupt or exception entry runs its first instructions under the interrupted code's RFLAGS.AC until it clears it, and a kernel access to a user address faults and panics.
  - *applies:* user/kernel boundary; armv8a, rv64imac, x86_64 (region backends: N/A)
  - *source:* kernel/syscall/syscall_mem.cc (access_copy, kaccess_from_user, kaccess_to_user, kaccess_word_get, kaccess_word_put); kernel/include/kickos/word.h (WordAccess); arch/arm64/armv8a/arch_armv8a.cc (kickos_armv8a_uguard_init, kickos_armv8a_spsr_el1h); tests/integration/check_uaccess.sh; tests/unit/mapexec; porting.md "The kernel cannot reach a user page"

- **`object-access-via-per-thread-cap`** -- A kernel object a user names (endpoint, notification, IRQ binding) is reached only through the caller's own capability, never a global id. A closed capability or a destroyed object never resolves. Use rights (WAIT, SIGNAL) are checked at every use, TRANSFER at every delegation, and a delegated capability can only lose rights, except that an endpoint capability with HANDOUT may seat WAIT in a spawned child. An ISR never resolves a capability. Mutexes and semaphores are user words, not kernel objects.
  - *applies:* user/kernel boundary, capability object model; kernel (all arches)
  - *source:* kernel/include/kickos/cap.h; kernel/syscall/cap.cc (cap_resolve_e, handle_close, cap_teardown); kernel/syscall/syscall_thread.cc (thread_create_call's grant loop); kernel/irq/irq.cc (irq_event_isr); user/include/kickos/sys/abi.h (KOS_SPAWN_DELEGATED_CAP0)

- **`own-create-skips-reserved-cap-index`** -- The reserved capability indices (index 0 is stdout) are written only by the kernel: no create or grant lands on one, and a holder's close or narrow of one is refused -KOS_EPERM.
  - *applies:* user/kernel boundary, capability naming; kernel (all arches)
  - *source:* system/include/kickos/sys/cap_index.h; kernel/include/kickos/cap.h (cap_run_free_build); kernel/syscall/cap.cc (cap_install, cap_install_at, cap_console_publish)

- **`mutex-owner-death-reaches-the-next-taker`** -- When a mutex holder dies holding it, exactly one taker is told, by -KOS_EOWNERDEAD with the mutex held: the top waiter if any waited, else the next thread to take, try or wait. A taker that gives the mutex back unrepaired passes that on to the next, in the same order, for as long as it takes. The dying thread's borrowed priority boost ends once its words are handed over, and the hand-over costs time linear in the thread slot count. The death stays reported until a later occupant of the dead holder's slot reaches the same truncated generation.
  - *applies:* the mutex word's contended path, thread exit; every arch
  - *source:* kernel/sync/sync.cc (mutex_owner_exit, owner_resolve, lock_attempt); kernel/sched/sched.cc (leave_locked); kernel/include/kickos/lock_id.h; tests/unit/mutextimed; tests/unit/sysdispatch/word_ref.cc; selftest (mutex_owner_died, mutex_owner_died_nowaiter); user/apps/common/libcrace; architecture.md "What the mutex word reports, and to whom"

- **`libc-locks-belong-to-the-heap-owner`** -- The C library's locks belong to the address space that owns the heap (per space on a translating board, per task on region and flat boards); they cost no capability, kernel object or budget, and an uncontended take enters no kernel. No libc lock is ever taken from a dead holder: its next taker's task ends. Malloc's lock cannot deadlock with another libc lock: a thread taking another while holding malloc's traps.
  - *applies:* the C library's locks, the heap; every arch
  - *source:* user/src/newlib_lock.cc; user/src/mutex.cc; cmake/amp_share.cmake (kickos_multi_instance_heap_check); tests/unit/libclock; user/apps/common/libcrace; user/apps/common/libc_death

- **`authority-word-narrows-only`** -- A thread's authority word only ever shrinks: a spawn seats only bits the caller holds, `kos_cap_narrow` only clears bits and needs no authority, the word cannot be delegated or forged as a capability, and root holds every bit (`CAP_AUTH_ALL`) from its first instruction. Every act that needs authority asks for its bit at that act; an act that needs none reaches only what the caller already holds, or reads a public report (`kos_amp_count`).
  - *applies:* user/kernel boundary, authority model; kernel (all arches)
  - *source:* kernel/include/kickos/thread.h (Thread::authority); kernel/include/kickos/cap.h (CapAuthority, CAP_AUTH_ALL); system/include/kickos/sys/cap_index.h (KOS_CAP_AUTHORITY); kernel/syscall/cap.cc (cap_check_authority, cap_seat_authority, cap_narrow); kernel/init/kmain.cc (root's seat); architecture.md "Object model, capabilities & IPC" (was: privilege-escalation-gated)

- **`mpu-apply-on-every-switch-in`** -- On a build that enforces with an MPU (`KICKOS_HAVE_MPU`; a board's flat variant does not), a thread always runs under its own region set: at its first start and at every switch-in the whole set replaces the previous one, and a self-grant is live before the call returns. An unprivileged thread reaches only its explicit set (its code, its data, its domain regions, its stack). A region the backend cannot describe is never applied. A part with too few MPU regions for a full per-thread set is refused at boot or build, never silently truncated. A chip that resolves to enforcing without declaring a region unit fails to configure.
  - *applies:* context switch, MPU, user/kernel boundary; kernel + sim + the MCU MPU backends
  - *source:* kernel/sched/sched.cc (switch_book, start); kernel/include/kickos/mpuset.h (MpuSet::apply); arch/common/arch_mpu_stash.cc; each backend's kickos_arch_mpu_commit and arch_mpu_apply_now; tests/static/check_mpu_record.sh; porting.md "MPU commit" (was: mpu-commit-writes-what-changed)

- **`pmsa-reprogram-keeps-the-fixed-rows`** -- A chip's fixed MPU regions hold at every instant on PMSAv7, during a per-thread reprogram and inside HardFault and NMI included. A PMSAv8 chip cannot declare fixed regions (refused at boot), because its commit runs with the MPU off.
  - *applies:* MPU, context switch, fault/NMI paths; the ARM PMSA backends (armv7m, armv6m, PMSAv8), imxrt1062 above all
  - *source:* arch/arm/common/arch_arm_mpu_pmsav7.cc (kickos_arm_mpu_program, kickos_arm_mpu_fixed_init); arch/arm/common/arch_arm_pmsav8.cc (kickos_arm_pmsav8_init); porting.md "MPU descriptor encodings, per backend"

- **`grant-refuses-kernel-reserved-blocks`** (Rule 7) -- No grant, by any granter, privileged ones included, overlaps a block the kernel owns for life (timebase, interrupt controller, every access-permission controller and bus gate, clock and reset gates) or its bit-band alias. A device grant must lie inside one of the chip's bus apertures, and a window the chip's bus gate would refuse in silence is refused -KOS_EPERM. A RAM grant is confined to the user arena, the one exception being an own-image AMP partition's user share. An enforcing chip that does not declare its reserved blocks fails to link.
  - *applies:* memory-domain grant, MMIO isolation, single-ownership; kernel (grant/domain) + enforcing MPU chips
  - *source:* kernel/include/kickos/grant.h; kernel/grant/grant.cc (grant_hits_reserved, grant_region_admissible, grant_device_window_admit, grant_reserved_validate); kernel/thread/thread.cc (ram_region_admit); arch/include/kickos/arch/arch.h (arch_reserved_blocks, arch_window_gate_open)

- **`arena-block-owner-is-the-reserving-task`** -- An arena block can be named in a system call only by a thread of the task that reserved it; another task's is refused -KOS_EPERM. The kernel's own blocks and a dead task's blocks are nameable by nobody, even after the task's slot is reused. Every block is handed out zeroed, and the zeroes are what any mapping of it reads, an uncached one included. On a board without an MMU, a task's blocks lie in one range set aside at boot, as large as its RAM bytes budget; each start of the task finds the whole range free. A full owner table answers NULL from `kos_ram_alloc` without spending arena.
  - *applies:* memory-domain grant, spawn admission, single-ownership; kernel + every enforcing backend, region and translating
  - *source:* kernel/mem/ramown.cc (ram_owner_alloc, ram_owner_nameable, ram_block_clear, ram_range_reset); kernel/include/kickos/vrange.h (vr_caller_nameable); tests/unit/ramowner; tests/unit/sysdispatch/ram_clear.cc and ram_life.cc; selftest (cross_task_block)

- **`kernel-alias-maintained-over-uncached-memory`** -- When a task maps memory non-cacheable and the kernel's own view of it is cacheable, what the task (or a device) sees and what the kernel reads or writes for it always agree: no stale or dirty line of the kernel's view ever reaches the non-cacheable mapping, and a change of a mapping's memory type, either way, never exposes stale data. A wait on a word in uncached memory is refused. Under translation a mapping call that has to sync stays preemptible: a kill ends it at the next round's start and a slay at an interrupt window. On a region board the sync runs masked, bounded per backend.
  - *applies:* the kernel/user copy seam, frame hand-out, every change of a mapping's memory type; the translating backends (armv8a, x86_64) and region backends defining `KICKOS_ARCH_ARENA_DCACHE`
  - *source:* kernel/syscall/syscall_mem.cc (alias_sync, grant_sync); kernel/mem/aspace.cc (sync_frames, presync_run); kernel/mem/frame_pool_unwritten.h; kernel/include/kickos/presync.h; the host gates `alias_sync`, `alias_sync_aspace`, `region_sync` and `sys_presync`

- **`amp-user-share-is-roots-reservation`** -- An own-image AMP partition's user share is held by root's task on every node from before root's first instruction: only root's task can name it, other tasks reach it only through a partition region the init maps for them, and no thread stack lies in it. It has one memory type for the whole partition, and a mapping of the other type is refused -KOS_EBUSY. It is zeroed before any peer node is released. Its base, size and flags are in <kickos/amp.h>, and a share no board can honour is refused at configure, or panics at boot where root's reservation cannot be made. Under translation a window names whole granules of it (a part granule is -KOS_EINVAL), and a translating self-grant maps the whole share.
  - *applies:* AMP partitions, memory ownership; every own-image AMP build
  - *source:* kernel/amp/ampshare.cc (amp_share_seat); arch/common/amp_partition.ld.h; cmake/amp_share.cmake; tests/static/check_amp_share.sh; tests/unit/ampshare (the `amp_share_*` units)

- **`task-data-starts-from-its-image`** -- Every task's static data starts from its image's pristine data, never from a running task's: a create is not a fork, and a restart is a create. On a translating board no store one space makes reaches another space's copy. The image's startup (constructors, unwind tables) runs exactly once per space before any of its threads enters its entry, and a starter that dies inside it ends the task. A declaration with neither `restart` nor `start: on_request` starts once; a later create answers -KOS_EPERM.
  - *applies:* address spaces, task creation, restart, thread creation; every backend
  - *source:* kernel/mem/aspace.cc (aspace_image_seed, data_copy); kernel/task/image.cc; user/src/image_start.cc (kickos_image_crt0, kickos_image_start_once); user/src/root_entry.cc (kickos_task_start); tests/unit/presync; tests/unit/sysdispatch; selftest (process_data_from_image, image_foreign_unmapped); TODO.md "Known limits"

- **`dev-window-access-is-thread-scoped-its-lifetime-task-scoped`** -- A device window is held by exactly the one thread that asked for it, never by its task, and its access authority is that thread's alone. It is closed (device disabled, any per-privilege bus gate shut) when its holder dies, before anyone else can be granted it. A window has one holder at a time: a grant overlapping a live one, even partly, is refused -KOS_EBUSY, entries of one spawn list included. A dying holder lets go before its teardown wakes a supervisor, so the supervisor can respawn into the window at once. Channels that share one module gate go to two tasks only by explicit consent (`accepts: [coarse_gate]`). A window over a bus-master device needs `AUTH_BUS_MASTER` as well as `AUTH_MEMORY`. A thread spawned into an existing task may not bring a memory base of its own (-KOS_EINVAL).
  - *applies:* MMIO isolation, memory domains, thread lifecycle; kernel + every enforcing chip
  - *source:* kernel/include/kickos/mpuset.h (MpuSet::drop_devices); kernel/thread/thread.cc (dev_window_free); kernel/sched/sched.cc (exit_current); kernel/syscall/syscall_thread.cc (the window's admission); tools/compose/kickos_compose/composition.py (`coarse_gate`); tests/unit/windowclose (was: dev-window-has-one-holder)

- **`a-task-ends-whole`** -- A fault, the entry thread's death by any cause, or the death of a `KOS_THREAD_ESSENTIAL` thread ends the whole task: every other member is slain (`a-slay-needs-no-consent`). Every other death ends one thread. An ended task takes no new member (-KOS_EBUSY). The task is reported dead, and its slot reused, only once every member's capability sweep is done. When a thread ends, by any cause, every task it created ends too. A task starts again only once the tasks its last run created are gone.
  - *applies:* thread lifecycle, scheduler, driver teardown; kernel (all arches)
  - *source:* kernel/sched/sched.cc (exit_current); kernel/thread/park.cc (task_cancel_group); kernel/task/task.cc (task_end, task_report_death); tests/unit/taskdeath (was: task-scoped-death-and-a-cancel-that-reaches-every-park)

- **`a-cancel-reaches-every-park`** -- A cancel ends every kind of park; where the call can carry a code it answers -KOS_ECANCELED, and a cancelled mutex waiter never acquires. A kill takes effect only at the thread's next system call entry (or between rounds of a mapping call), like a POSIX deferred cancel, never inside a mutex unlock or a word wake, so a killed thread never dies holding a lock it was handing over. `kos_thread_cancel` returning 0 means accepted, not gone.
  - *applies:* thread lifecycle, IPC, sync primitives; kernel (all arches)
  - *source:* kernel/thread/park.cc (thread_abort_park, thread_cancel_kind); kernel/syscall/syscall.cc (the death point); user/src/mutex.cc; tests/unit/taskdeath; user/apps/common/libcrace (was: task-scoped-death-and-a-cancel-that-reaches-every-park)

- **`a-slay-needs-no-consent`** -- A slay ends its thread without its consent, even one running on another core with no system call, which loses that core at the core's next pass; a join of it answers only once it is off its core.
  - *applies:* thread lifecycle, scheduler above one core; kernel (all arches)
  - *source:* kernel/sched/sched.cc (switch_book); kernel/thread/park.cc (thread_cancel_kind, sched::reseat); kernel/include/kickos/thread.h (thread_slay_claim_pending); user/apps/common/slaypeer and tests/integration/check_slaypeer.sh (was: task-scoped-death-and-a-cancel-that-reaches-every-park)

- **`privileged-write-seam-possession-and-allowlist`** -- The peripheral calls (enable, disable, clock rate, register write) name a block by the place of a device window in the calling thread's spawn list, and act only on the block that window covers. The port write names a port window by its place the same way, and acts only on a port inside it. No call takes an address, so a block the caller does not hold cannot be named; a place that holds no such window answers -KOS_EBADF. The clock rate call has no error code: it answers 0 for a place that holds no device window, as it does for a block with no clock. A register write also needs the whole register inside the window (-KOS_EINVAL outside it) and the (block, offset) pair on the chip's exact allowlist, and a value with any bit outside the entry's mask is refused whole (-KOS_EPERM), never trimmed. Without a chip backend, enable and register write answer -KOS_ENOTSUP and the port write -KOS_ENOSYS, never a false success.
  - *applies:* MMIO isolation, syscall, user/kernel boundary; kernel + per-chip backends (every build)
  - *source:* arch/include/kickos/arch/arch.h (arch_periph_enable, arch_periph_disable, arch_periph_clock_hz, arch_periph_reg_write, arch_port_reg_write); kernel/syscall/syscall.cc (the KOS_SYS_PERIPH_* arms); kernel/syscall/syscall_mem.cc (caller_device_window, port_reg_write_call); arch/common/arch_periph_reg_write_default.cc; arch/arm/chip/xmc4800/chip_xmc4800.cc (the allowlist); tests/unit/sysdispatch (sys_periph_place, sys_memtype_admit, sys_window_flat); selftest (periph_enable_unheld, periph_reg_write_unheld, port_window); user/apps/xmc4800-relax/pvprobe; porting.md "Privileged register write"

- **`tls-carve-sits-below-stack-lo`** -- A thread's thread-local storage and C-library state sit below its stack's lower bound: every syscall and context switch refuses a stack pointer under that bound, and a core with a hardware stack limit refuses one at every stack pointer write. Their size comes from the link, not a knob, and every stack floor (the spawn minimum, the user and root stack sizes, the idle floor) includes it, refused at link or spawn otherwise. Only an idle on an arch that derives the thread pointer from SP takes no carve, and it reaches no `thread_local`.
  - *applies:* thread creation, TLS, stack bounds; armv7m, armv6m, armv8a, rv32imac, rxv3, lx6 (sim cannot: `ARCH_SIM` does not select `ARCH_HAS_TLS`)
  - *source:* kernel/thread/tls.cc (tls_carve, tls_stack_admissible); kernel/thread/reent.cc (reent_cell_seat); user/src/newlib_reent.cc; kernel/syscall/syscall_thread.cc (spawn_stack_admit); tests/unit/tlscarve; selftest (caller_stack); porting.md "Thread pointer and kernel stacks"

- **`tls-thread-pointer-forces-a-pow2-stack-stride`** -- On an arch that derives the thread pointer from SP (armv6m, armv7m, rxv3) with `thread_local` in use, every thread stack but an idle's is exactly one power-of-two stride, aligned on it: user and root stack sizes that do not round to one shared power of two are refused at configure, and a spawn on any other stack is refused. On an arch that seats a thread-pointer register (armv8a, lx6, rv32imac) a stack may be any size at the ABI's 16-byte alignment. Every stack that takes a carve is larger than it. With no `thread_local` declared the stride binds nothing.
  - *applies:* TLS, thread stack geometry, arena allocation; armv7m, armv6m, rxv3 (the stride); armv8a, lx6, rv32imac (the seat)
  - *source:* user/src/arch/arm/read_tp.S (__aeabi_read_tp); arch/Kconfig (ARCH_TLS_FROM_SP); CMakeLists.txt (the stride refusals); arch/include/kickos/arch/arch.h (arch_ram_region_align); kernel/thread/tls.cc (tls_stack_admissible); user/apps/common/tlsprobe; tests/unit/ramalign; tests/unit/tlscarve; porting.md "Thread pointer and kernel stacks"

## Tickless timer & clock

- **`timer-min-delta-guard`** -- A deadline is never armed in the past: one already passed when the timer is programmed fires within `KICKOS_TIMER_MIN_DELTA_NS`, a wait whose deadline has passed answers at once and a sleep yields. A round-robin quantum below the minimum delta is clamped to it, so no user value causes an interrupt storm. Switching threads never delays a pending deadline. A queued deadline keeps its value, except a realtime one, which every set of the realtime clock moves.
  - *applies:* tickless timer; kernel + all arches
  - *source:* kernel/time/time.cc (ktime_rearm, program, ktime_sleep, ktime_wall_shift); kernel/time/realtime.cc (realtime_deadline_arm); kernel/include/kickos/time.h (ktime_floored); kernel/sched/policy_fifo_rr.cc (arm_slice); tests/unit/ktime/ktime_rearm.cc; porting.md "Clock and timer"

- **`rr-quantum-is-wall-clock`** -- A round-robin quantum is wall-clock time: no equal-priority peer waits more than one quantum of real time behind an RR thread, however often higher-priority threads preempt it. A slice spent while preempted is not refunded. A park, an exit, or a yield behind a peer forfeits the rest of the slice and the next run gets a full quantum; a yield with no peer keeps the core and the slice. The cost of seating the incoming thread is not charged to its slice. The incoming thread's slice is armed before it runs.
  - *applies:* scheduler policy, tickless timer; kernel (all arches)
  - *source:* kernel/sched/policy_fifo_rr.cc (arm_slice, policy_on_switch_in, policy_on_slice_expire, policy_on_yield); kernel/sched/sched.cc (tick_rr, switch_book, the ktime_rearm calls); kernel/time/time.cc (ktime_on_timer); tests/unit/rrslice (was: rearm-before-switch)

- **`timer-delta-clamp-before-convert`** -- A far deadline, up to UINT64_MAX, never overflows: a sleep's deadline saturates, and a deadline beyond the counter's range fires early and is re-armed for the rest, never late or wrapped.
  - *applies:* tickless timer, ns<->tick; armv7m, armv6m, rx, xtensa
  - *source:* each arch's arch_timer_arm (the clamp ahead of the ns*freq multiply); kernel/time/time.cc (ktime_sleep)

- **`cycle64-wrap-extend-atomic`** -- Where the clock extends a 32-bit counter in software, it reads monotonic from any context, thread or interrupt at any priority, without masking, provided the counter's overflow interrupt runs within half a wrap period of the wrap; if it runs later, a read that finds the overflow still pending in that time reads one wrap behind.
  - *applies:* tickless clock; armv7m and armv6m (per chip: imxrt1062, stm32f411, sam3x8e, mps2, nrf51), rx (CMTW1)
  - *source:* arch/include/kickos/arch/wrap_extend.h (arch_wrap_extend); arch/arm/chip/imxrt1062/chip_imxrt1062.cc (kickos_gpt1_clock_isr); arch/rx/rxv3/arch_rxv3.cc

- **`clock-change-keeps-time`** -- A core-clock change, at boot (PLL bring-up) or at run time, keeps time right: `now` stays continuous and never jumps, every ns deadline and RR slice holds without rescaling, the timer and console baud follow the new rate, and no byte on the console is garbled by the change. A run-time clock change is refused, the rate unchanged, unless the kernel owns the console; `kos_cpu_clock_set` answers the landed rate in Hz (the unchanged rate when refused), and 0 only without `AUTH_PSTATE` or when the chip cannot change its clock.
  - *applies:* tickless timer, ns<->tick, clock retune, console baud; armv7m, armv6m, rx, xtensa; the retuning chips (xmc4800, mk64f)
  - *source:* kernel/time/clock_select.cc (cpu_clock_set); kernel/init/console_tx.cc (console_tx_reprime); arch/include/kickos/arch/clk_anchor.h; each arch's arch_timer_arm (the cached max_delta); tests/unit/consoleown/clock_retune.cc; tests/unit/clkanchor; console.md clause 11; porting.md "Clock and timer" (was: conversions-track-live-clock, clock-retune-coherence-tail, clock-anchor-sole-writer-at-rate-edge)

- **`timer-disarm-clears-pend`** -- Once the kernel disarms or reprograms the one-shot timer, no callback for the old setting fires, not even one latched while the line was masked.
  - *applies:* tickless timer; armv7m, armv6m, rx, rv64imac
  - *source:* arch/arm/common/arch_arm_common.cc and arch/rx/rxv3/arch_rxv3.cc (arch_timer_disarm); porting.md "Clock and timer"

- **`deadline-owned-by-park-core`** -- Above one kernel core, a deadline expires on the core its thread parked on, and a core with no deadline of its own and no running RR slice has its comparator disarmed and takes no timer interrupt, except that a cross-core removal leaves the comparator armed for the removed deadline: that core takes that one fire, which wakes nothing and re-arms from its own queue.
  - *applies:* tickless timer, shared multicore model; kernel (armv8a, rv64imac, x86_64, xtensa)
  - *source:* kernel/time/time.cc (sleepq_insert, sleepq_remove, ktime_rearm, ktime_on_timer, ktime_deadline_cancel, ktime_wall_shift); kernel/include/kickos/instance.h (Kernel::sleepq); tests/unit/ktime/sleepq_cores.cc

## IRQ dispatch

- **`irq-table-no-null-slots`** -- An enabled IRQ line with no driver is masked and counted as spurious: it can never storm and is never silently dropped.
  - *applies:* IRQ dispatch; kernel + all arches
  - *source:* kernel/irq/irq.cc (irq_default_handler, irq_init); kernel/init/kmain.cc (irq_init)

- **`one-driver-per-line`** -- A line has at most one driver: a second claim or attach fails (-KOS_EBUSY, or false), never displacing the first.
  - *applies:* IRQ dispatch; kernel
  - *source:* kernel/irq/irq.cc (irq_attach, irq_claim)

- **`no-driver-on-a-kernel-vector`** -- A line the kernel drives itself (tick and clock-wrap timers, cross-core doorbells, group parent vectors) can never be claimed or attached (-KOS_EPERM, or false), so no thread can mask a line the kernel needs.
  - *applies:* IRQ dispatch; kernel + any arch routing a line to its own vector
  - *source:* kernel/irq/irq.cc (irq_line_kernel_owned); arch/include/kickos/arch/arch.h (arch_irq_line_kernel_owned); cmake/kernel_lines.cmake (KICKOS_KERNEL_LINES); tests/unit/irqquiesce

- **`console-returns-to-the-kernel`** -- A console handed to a userspace driver comes back to the kernel when that driver's task ends, and on any panic. If a driver dies while its replacement is being started, the console goes to the replacement, or back to the kernel if that start fails. Once the console is handed over, a user write to the kernel console is refused -KOS_EBUSY, and the kernel prints a line when a console driver dies. If a driver fails before it starts running, the console goes back to what it was, for users too. A publish points the standard output of every thread outside the driver's own task at the console: it is one entry of the kernel's, which no task's budget pays for and none can refuse, and a dead console is charged to nobody. Threads waiting to print move to the next driver when it starts running.
  - *applies:* console ownership; kernel + every board that publishes a console
  - *source:* kernel/init/console.cc (console_on_driver_death, console_handover_undo, kpanic_enter); kernel/task/task.cc (task_end); kernel/syscall/cap.cc (cap_console_task_ended, cap_console_publish); tests/unit/consolepub; tests/unit/consolehold; tests/unit/windowholder; console.md clauses 7 and 8

- **`kos-print-is-stdout`** -- `kos_print` is a stdout write: it takes the same route as `write(1)`, blocks where `write(1)` would, and on a refusal falls back to no other route (-KOS_ECONNREFUSED for a console gone for good, -KOS_EBUSY for the kernel console once it is handed over, unless the handover was cancelled). The console's own serving task gets no stdout. Only `kos_kconsole_write` drops. A write is atomic per chunk of `KICKOS_KCONSOLE_CHUNK` bytes, 128 at most.
  - *applies:* every userspace print; every app, whatever console its compositions name; every console driver's own threads
  - *source:* user/src/print.cc; user/include/kickos/sys/emit.h; kernel/syscall/cap.cc (stdout_entry_of, cap_console_serve); tests/unit/stdoutwrite; tests/unit/consolehold; tests/integration/check_sim_conrestart.sh

- **`publish-then-prove-before-any-client`** -- During a console handover no client runs until the driver is proven receiving or has died; the publisher waits with no deadline, and a driver that dies in bring-up gives the console back and is reported as a failed start. A driver that neither serves nor ends holds every later start; the only bound is the driver's own: a driver thread waiting at its readiness barrier ends its task once `KOS_DRV_READY_WAIT` (1 s) runs out. A publish needs HANDOUT (-KOS_EACCES otherwise) and leaves its caller holding WAIT and HANDOUT on the endpoint, so the endpoint receives from the publish on and a send parks until the driver takes it. If the handover is cancelled, waiting prints go back to the previous console, and a sender with its own capability on the endpoint keeps waiting.
  - *applies:* console handover; every board with a userspace console service
  - *source:* system/init/compose/driver_path.cc (start, handover); kernel/syscall/cap.cc (cap_console_publish_through); kernel/syscall/syscall_thread.cc (console_publish_call, task_name_and_start); kernel/task/task.cc (KOS_TASK_READY); tests/unit/initwalk/driver_rules.cc; tests/unit/consolepub/publish_through.cc; tests/integration/check_sim_drvdeath.sh; console.md "The publisher's obligations" (was: console-publish-leaves-a-wait)

- **`irq-line-is-a-capability`** -- An IRQ line binding is reached only through a `CAP_IRQ` capability: minting it needs `AUTH_IRQ`, the watch, ack and discard need the capability with `CAP_WAIT`, and a raise needs it with `CAP_SIGNAL`. The task that holds a pin chooses what triggers the pin's interrupt, even where another task waits on it; the choice is lost when that task ends or lends the pin. Dropping the last capability, by close, exit or fault, detaches the line, and every stale capability naming it becomes inert. Dropping it while a driver waits strands nobody. The ISR does no lookup, except one table read for a pin.
  - *applies:* IRQ dispatch, capability layer; kernel
  - *source:* kernel/include/kickos/cap.h (CapType); kernel/irq/irq.cc (irq_claim, irq_ref_drop); kernel/syscall/cap.cc (the CAP_IRQ arms); ipc-call-reply.md

- **`notification-is-the-delivery-object`** -- A raise lands in a notification object, never in a thread, so pending bits survive the bound thread's death and a driver handover loses no event. A badged capability reaches its own bit and no other, and an already badged one cannot be badged again. The bind and each attached IRQ binding keep the notification alive and count against the task's budget. No authority bit gates use: `CAP_WAIT` binds, `CAP_SIGNAL` signals.
  - *applies:* IRQ dispatch, IPC, capability layer; kernel
  - *source:* kernel/include/kickos/notify.h; kernel/notify/notify.cc; kernel/irq/irq.cc (irq_event_isr); kernel/notify/watch.cc; tests/unit/irqbindown; tests/unit/capbadge

- **`isr-mask-then-wake-wait-rearm`** -- A claimed line is masked when it fires and unmasked by its driver's next `kos_notify_wait` over its bit, so a plain wait-then-service loop keeps receiving interrupts with no ack; `irq_ack` is optional and idempotent. A pin's line works the same: one wake per wait, and an edge that comes before the wait is kept, several as one. A raise on a masked line is latched once and delivered at the next unmask. A claim does not arm the line: the first wait does, and drops any raise from before the claim; a level line drops its latch at every re-arm, after the driver's own device clear. A take re-arms only lines whose own raise it took. A line tied to no notification cannot be armed (-KOS_EINVAL). A parent that injects onto a line it delegated must arm it first. No dispatcher adds masking its handler tier never undoes, so a bound line keeps delivering after every service.
  - *applies:* IRQ dispatch, ISR wakes pre-bound target; kernel + all arches
  - *source:* kernel/irq/irq.cc (irq_event_isr, irq_signallers_rearm, irq_ack); kernel/irq/irq_pin.cc; kernel/include/kickos/irq.h (IrqBinding); arch/include/kickos/arch/arch.h (the latch-and-coalesce contract); arch/include/kickos/arch/pin_irq.h; tests/unit/irqlinecore; tests/unit/irqpin; tests/unit/irqquiesce; selftest (t_irq_cross_core_wake, t_irq_reclaim_stale_raise); porting.md "IRQ dispatch from a doorbell" (was: line-masking-owned-by-handler)

- **`irq-handler-does-not-migrate`** -- Above one kernel core a thread handling a line must be pinned to exactly that line's core: a claim, a wait over a notification carrying lines (the fused receive included), `irq_ack` and `irq_discard` from a thread whose own mask is not exactly that core are refused -KOS_EPERM. The kernel never moves the thread; it pins itself or its spawner does.
  - *applies:* IRQ claim, wait, ack, discard, fused receive; kernel above one kernel core, every claimer in the tree
  - *source:* kernel/irq/irq.cc (irq_claim, irq_ack, irq_discard, admit_claim_core); kernel/notify/notify.cc (notify_wait_admit); kernel/syscall/syscall_ipc.cc (endpoint_reply_recv); tests/unit/irqlinecore; tests/unit/fusedwake

## Console

- **`console-line-atomic`** -- Console output is atomic per line: writers on any core interleave whole lines, never bytes. Nothing bypasses the ring while it holds bytes, and every byte put in the ring is sent, with no lost wakeup. A fault record's line waits for room and is dropped after one 50 ms stall in which no byte left the ring, or at once where the wait would depend on the faulting thread's own task.
  - *applies:* console ring, ISR band; kernel + every chip with a buffered backend
  - *source:* kernel/init/console.cc (console_emit); kernel/init/console_tx.cc (console_tx_insert_line, console_tx_isr); lib/include/kickos/console_tx.h; tests/unit/consolehold/record_room.cc and room_wait.cc; console.md clauses 1 to 4 (was: console-publish-prime-atomic)

- **`panic-console-probe-independent`** -- Panic and terminal-fault output always reaches the device over a real polled transport, in order after what the ring held, whatever owned the console before (a userspace driver included), and needs no debug probe. A contained fault never reclaims the console.
  - *applies:* panic and fault output, console ownership; kernel + every chip
  - *source:* kernel/init/console.cc (kpanic_enter and its reclaim); kernel/init/console_tx.cc (console_tx_disarm); arch/seam_defaults.cmake; console.md clause 8; porting.md "Fault-reporter contract"

## Telemetry

- **`telemetry-emit-atomic-one-lock`** -- A telemetry record's sequence number and timestamp are taken in emission order, never interleaved by a preempting context, and the attempted and dropped counts are exact.
  - *applies:* telemetry emit; kernel + all arches
  - *source:* kernel/include/kickos/ktrace.h (ktrace_detail::put and the emitters); telemetry.md

- **`telemetry-record-atomic-drop`** -- A telemetry record is written whole or dropped whole, never torn, so the decoder never loses sync; a zeroed buffer never decodes as a record.
  - *applies:* telemetry sink; kernel + every RTT build
  - *source:* lib/rtt.cc (kickos_rtt_write_record_ch1); include/kickos/trace/record.h; telemetry.md

- **`switch-record-from-physical-contexts`** -- A SWITCH record names the two threads that really swapped, never a decision an interrupt later rewrote; several wakes in one ISR give exactly one SWITCH record; the first switch's from-id is 0xFFFF.
  - *applies:* telemetry, context switch; armv7m, sim and every arch that emits switches
  - *source:* arch/include/kickos/arch/arch.h (arch_trace_stamp_id); arch/arm/armv7m/switch.S (PendSV_Handler's kickos_trace_switch_done call); arch/sim/sim.cc; kernel/thread/thread.cc (thread_create); telemetry.md

- **`idle-is-trace-id-zero`** -- In telemetry, the boot core's idle is always thread id 0, and no other thread ever gets 0 or 0xFFFF (no thread), even after the id counter wraps.
  - *applies:* telemetry, thread ids; kernel
  - *source:* kernel/thread/thread.cc (assign_thread_id); kernel/init/kmain.cc (the idle_tcb.id assert); kernel/include/kickos/thread.h (KICKOS_TID_IDLE, KICKOS_TID_NONE)

- **`telemetry-off-zero-cost`** -- With telemetry compiled out, the kernel's structure layout and switch paths are byte-identical to a build that never had it: no symbols, no extra context field, unchanged hot paths. Turning telemetry on or off changes only record emission, never masking, ordering or object lifetime.
  - *applies:* telemetry build gate; kernel + all arches
  - *source:* kernel/include/kickos/ktrace.h (the telemetry-off empty inlines); arch/arm/armv7m/include/kickos/arch/context.h (arch_context::trace_tid); arch/sim/sim.cc (arch_context_init, arch_shutdown) (was: telemetry-gate-emission-only)

- **`trace-clock-u32-anchored`** -- No record lands after the closing SESSION record's counts are taken.
  - *applies:* telemetry clock and session close; kernel + all arches
  - *source:* arch/include/kickos/arch/arch.h (arch_trace_now); arch/sim/sim.cc (arch_shutdown's masked final drain); kernel/include/kickos/ktrace.h (ktrace_session); telemetry.md

## Scheduler & instance state

- **`instance-scoped-state-no-arch-crossing`** -- Several kernel instances in one host process (the sim) share no kernel state: each has its own ready lists, pools, IRQ table and telemetry counters.
  - *applies:* kernel state, sim multi-instance; kernel + sim
  - *source:* kernel/include/kickos/instance.h (struct Kernel, kernel()); arch/sim/sim.cc (SimInstance)

- **`ready-member-is-placeable`** (`KICKOS_KERNEL_CORES > 1`) -- Above one kernel core, a thread runs only on cores in its affinity mask; a running thread whose mask is narrowed away from its core leaves that core at the core's next switch.
  - *applies:* scheduler, affinity; kernel above one kernel core
  - *source:* kernel/sched/sched.cc (publish_ready, switch_book); kernel/sched/policy_fifo_rr.cc (available_to)

- **`sched-ring-cannot-fill`** (`KICKOS_KERNEL_CORES > 1`) -- A wake or placement toward another core is never refused or lost for lack of room.
  - *applies:* scheduler, cross-core wake; kernel above one kernel core
  - *source:* kernel/include/kickos/pool_storage.h (RING_DEPTH); kernel/sched/sched.cc (ring_stage); architecture.md "Scheduler internals"

- **`ready-never-waits-while-a-core-below-idles`** (`KICKOS_KERNEL_CORES > 1`) -- Above one kernel core, a ready thread never waits behind equal or higher priority while a started core in its mask has a level strictly below it, a core's level counting what is ready or on its way there as well as what runs; a thread whose slay claim is pending stays for its claiming pass. A same-core handoff is had only by pinning.
  - *applies:* scheduler, placement; kernel above one kernel core
  - *source:* kernel/sched/policy_fifo_rr.cc (policy_place, policy_push_candidate, policy_declined); kernel/sched/sched.cc (place, drop_scan, push_take); architecture.md "Scheduler internals"

- **`tcb-link-node-shared-ready-xor-wait`** -- A timed wait keeps its one deadline across every phase of the wait (a timed `KOS_SYS_CALL` across both its send and its reply phases), and a wake and that deadline's expiry never both claim the same park.
  - *applies:* wait queues, timed waits; kernel (all arches)
  - *source:* kernel/sync/sync.cc (wq_block, wq_pop_highest); kernel/sched/sched.cc (wake_no_resched); kernel/time/time.cc (ktime_on_timer); kernel/syscall/syscall_ipc.cc (the timed parks)

- **`abandoned-reply-cap-cannot-reach-a-later-call`** -- A reply capability left behind by a call that timed out can never reach that caller's later calls: a reply through it answers -KOS_ESRCH and a close of it answers 0; either consumes it and touches nothing of the caller.
  - *applies:* IPC call/reply, capability layer; kernel (all arches)
  - *source:* kernel/syscall/cap.cc (cap_reply_caller); kernel/syscall/syscall_ipc.cc (endpoint_reply); kernel/thread/park.cc (thread_abort_park); selftest (t_reply_abandoned_cap, t_reply_stale_caller)

- **`a-blocked-send-is-a-rendezvous`** -- A blocked send or call is a rendezvous, local or far: it is refused -KOS_ECONNREFUSED only when its endpoint can never be served again (no receiver and no holder of `CAP_WAIT` or HANDOUT left), and otherwise parks under its own deadline, a dropped last holder refusing every sender parked there. A far send returns only once a receiver on the serving node has taken it, or when it is refused or withdrawn; under `KOS_POLL` it is refused -KOS_EAGAIN. Senders parked on a replaced console endpoint move to the new one.
  - *applies:* IPC send and call, local and far; kernel (all arches)
  - *source:* kernel/include/kickos/endpoint.h (endpoint_servable); kernel/syscall/cap.cc (refuse_senders, senders_move); kernel/syscall/syscall_ipc.cc (rendezvous_once, far_rendezvous); tests/unit/amphold/hold.cc; tests/unit/capsweep/nested_teardown.cc; ipc-call-reply.md (the far send)

- **`amp-hold-landed-by-its-holder-or-given-back-at-exit`** (`KICKOS_AMP_NODE`) -- A far message's payload is copied only by the thread that receives it, inside its own system call with interrupts open; a hold its thread never lands is given back when the thread exits, so no far slot is lost or handed to a stranger, and a landing made stale by a resynchronisation discloses nothing.
  - *applies:* AMP far IPC; every AMP node
  - *source:* kernel/syscall/syscall_ipc.cc (far_call_land, far_reply_land); kernel/syscall/cap.cc (cap_teardown); kernel/amp/ampwindow.cc; tests/unit/amphold/hold.cc; tests/unit/ampwindow/window.cc; ipc-call-reply.md "A FAR call"

- **`join-accepts-the-unreclaimed-exit`** -- A join of a thread that has already exited returns 0 at once, for as long as its slot has not been reused; a cancel of such a thread answers -KOS_EBADF. A thread handle goes stale only when its slot is reused.
  - *applies:* thread join and cancel; kernel (all arches)
  - *source:* kernel/include/kickos/thread.h (ThreadPool::alloc, ThreadPool::resolve); kernel/syscall/syscall_thread.cc; selftest (t_thread_join)

- **`sem-post-direct-handoff`** -- A semaphore post that finds a waiter hands its unit straight to the highest-priority waiter (FIFO among equals), so an uncontended take never overtakes a parked waiter. No unit is ever lost or counted twice, across cores included. A timed waiter is either handed a unit (answers 1) or times out (-KOS_ETIMEDOUT), never both, and a later post that finds no waiter banks its unit.
  - *applies:* semaphores, the plain word; kernel (all arches)
  - *source:* kernel/sync/sync.cc (word_wait, wake_attempt, word_wake); user/src/sem.cc; tests/unit/semtimed/word_timed.cc

## App entry & init seam

- **`app-entry-via-init-seam`** -- A plain app writes only `int main` and a composition. Once kernel init is complete the root thread enters the init through one seam, `kickos_init_entry`, and the composed init grants each task exactly the authority its declaration lists.
  - *applies:* app entry, init; every image
  - *source:* user/src/root_entry.cc (kickos_root_entry); system/init/compose/entry.cc; system/include/kickos/sys/init.h

- **`init-return-is-shutdown`** -- Returning from the init, or root's own exit (`exit()`, `abort()`, a failed assert in main), shuts the whole system down with that status, children still alive, after the console is drained. If the init faults, every task ends, then the system ends with the init's status; the fault record is printed first, on a console that can hold it. It needs `AUTH_SYSTEM`: a root that dropped the bit panics loudly instead of running on. A persistent init must never return.
  - *applies:* init, shutdown; every image
  - *source:* user/src/root_entry.cc; kernel/init/console.cc (kickos_terminate); kernel/syscall/syscall.cc (the KOS_SYS_SHUTDOWN and KOS_SYS_EXIT arms); user/src/newlib_stubs.cc (_exit); tests/unit/sysdispatch/shutdown.cc

- **`ctors-run-before-their-image-entry`** -- An image's global constructors run once per start (on a translating board, once per space), in thread context with the kernel live so they may make system calls, before the entry of whichever of its threads runs first; a constructor must not assume the init's bring-up came before it, nor that it did not.
  - *applies:* image startup, C++ runtime; every image
  - *source:* user/src/image_start.cc (kickos_image_start_once); user/src/root_entry.cc; user/src/task_enter.cc; kernel/init/kmain.cc (__kickos_app_init_array_start / _end); user/apps/common/cxxtest; porting.md "Linker-script bounds"
