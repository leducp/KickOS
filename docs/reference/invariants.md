<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# KickOS invariants

> Reference (code-synced). This page lists the guarantees that the project keeps for a user,
> an integrator or a porter. They cover the arch seam, the kernel, the per-arch backends and
> the docs. Each entry states a guarantee, not how it works. How it works is in the files that
> its `source` line names and on the reference pages (`porting.md` for what a port must
> provide, `architecture.md` for the design). A change must not break a guarantee. Changing a
> guarantee needs the maintainer. A defect, a gap or a property that no run proves is not an
> invariant: it goes to `TODO.md`.
>
> When an `applies` line does not name an arch, audit that arch too: it is not exempt. The
> reasons why an entry does not apply to an arch are in `porting.md`. A `source` line names
> symbols, not line numbers, and names the tests that check the guarantee. "(was: ...)" lists
> the ids that an entry replaced.

## Context switch & FP save/restore

- **`switch-preserves-thread-state`** -- When a thread resumes, it has exactly the state it had when it was switched out: its registers, its flags, its privilege, and its FP, vector and accumulator state where the core has them. So a thread that blocked inside a system call resumes privileged. The first switch-in of a thread starts from its initial frame, like any saved context. A system call returns to its caller with exactly the privilege the caller had when it made the call: a privileged caller stays privileged, and an unprivileged caller stays unprivileged. There are two exceptions to "exactly the state":
  - On LX6, a cooperative switch keeps FCR and FSR. It leaves the caller-saved FP registers, BR and the MAC16 state to the compiler, as a function call does.
  - On armv7m and armv6m with `KICKOS_KERNEL_STACKS` 1, a context that is saved outside the thread's own kernel block (during the return from a system call) resumes at the thread's resting privilege.
  - *applies:* context switch, syscall return; every arch. FP state: armv7m with an FPU, rxv3 (FPSW, accumulators, DPFPU file), xtensa lx6 (FCR/FSR across every switch; f-registers, BR and MAC16 across a preemptive one); privilege: armv7m, armv6m, rx
  - *source:* the `arch_context` offsetof static_asserts beside each arch's context (armv7m, rxv3, lx6, rv64imac `KICKOS_RV64_CTX_OFF_*`) and arch_context_init; arch/arm/armv7m/switch.S and arch/arm/armv6m/switch.S (PendSV_Handler, svc_trampoline); arch/rx/rxv3/switch.S; arch/xtensa/lx6/switch.S and arch/xtensa/chip/esp32/startup.S; user/apps/common/fp_switch; porting.md "Context switch and thread state, per arch" (was: switch-frame-matches-init, npriv-banked-on-switch, fp-armv7m-lazy-frame, fp-rx-full-context, fp-xtensa-caller-saved, syscall-restores-resting-priv)

- **`kernel-entry-leaves-thread-fp-state`** -- A trap, an interrupt or a system call never changes the FP, vector or accumulator state of the interrupted thread. On x86_64, only a switch saves and restores this state. On rxv3, the syscall fastpath also saves it, and puts it back when it does not switch.
  - *applies:* kernel entry, FP save/restore; x86_64 (x87, SSE, AVX), rxv3 (FPSW, accumulators, DPFPU file)
  - *source:* arch/x86/x86_64/switch.S and arch_x86_64.cc (kickos_x86_64_isr); cmake/x86_64_boot.cmake (KICKOS_X86_64_KERNEL_FLAGS); tests/static/check_image_rules.sh (x86_64_kernel_vec); arch/rx/rxv3/arch_rxv3.cc (the first-level ISRs); porting.md "Kernel entry leaves FP state alone" (was: x86-64-kernel-no-vector-state, rx-kernel-irq-no-fp-state)

## Critical section & interrupt-priority bands

- **`irqlock-nesting-safe`** -- `IrqLock` sections nest. Leaving a section restores exactly the interrupt state from before that section, so an inner section never unmasks what an outer one masked. While a core holds an `IrqLock`, no interrupt in the lock's band runs on that core. Every device interrupt is in that band (`device-irq-in-maskable-band`).
  - *applies:* critical section / IrqLock; all arches
  - *source:* kernel/include/kickos/irqlock.h (IrqLock); arch/include/kickos/arch/arch.h (the seam); each arch's arch_irq_save / arch_irq_restore; porting.md "The critical section" and "Letting an interrupt in" (was: basepri-write-needs-barrier)

- **`device-irq-in-maskable-band`** -- From the moment its line is enabled, every device interrupt is masked by `IrqLock`. No device interrupt can preempt an `IrqLock` section.
  - *applies:* ISR priority bands; armv7m, armv6m, rx, xtensa
  - *source:* arch/arm/common/arch_arm_common.cc (arch_irq_unmask); arch/arm/armv7m/isa/arm_isa.h (kickos_arm_irq_line_prio); arch/arm/armv7m/regs.h (PRIO_DEVICE); arch/rx/rxv3/arch_rxv3.cc (arch_irq_unmask) and regs.h (IPL_DEVICE); arch/xtensa/lx6/include/kickos/arch/irq_inline.h (KICKOS_LX6_IRQ_LOCK_LEVEL); porting.md "Interrupt bands and the deferred switch"

- **`deferred-switch-lowest-band`** -- When an ISR requests a switch, the switch happens only after every interrupt handler has finished and after the requester's `IrqLock` section has ended.
  - *applies:* deferred-switch model, ISR bands; armv7m, armv6m, rx, xtensa
  - *source:* arch/arm/armv7m/switch.S (PendSV_Handler) and regs.h (PRIO_PENDSV); arch/rx/rxv3/arch_rxv3.cc (kickos_rxv3_init, IPL_PENDSW); arch/xtensa/lx6/arch_xtensa.cc (g_arch_switch_pending) and arch/xtensa/chip/esp32/startup.S (the level-1 exit); porting.md "Interrupt bands and the deferred switch"

## Deferred switch & blocking model

- **`slay-claims-a-parked-frame`** (`KICKOS_KERNEL_CORES > 1`) -- With more than one core, killing a thread never rebuilds a context that a core is still running on. The kernel rebuilds the context of the killed thread only once that thread is parked.
  - *applies:* slay, deferred switches above one core; kernel + every SMP backend
  - *source:* kernel/sched/policy_fifo_rr.cc (available_to); kernel/sched/sched.cc (switch_book, frame_live_on); kernel/sync/klock.cc (kickos_switch_unlock); tests/unit/slaypeer/peer_slay.cc; tests/unit/isrresume/isr_resume.cc

- **`no-block-from-isr`** -- Only thread context may make a blocking call (a wait, a sleep, any park). A blocking call from an ISR panics.
  - *applies:* deferred-switch model, sync primitives; kernel + all arches
  - *source:* kernel/sched/sched.cc (detach_current's arch_in_isr panic); kernel/sync/sync.cc (wq_block, word_wait)

- **`thread-exit-completes`** -- A thread exit always runs to its end, on every arch. An exited thread runs no more user code, and every thread that waits in a join on it is woken. When the last non-idle thread leaves, the system ends.
  - *applies:* thread exit, deferred-switch model; every arch
  - *source:* kernel/sched/sched.cc (exit_current's waiter scan and its arch_idle_wait park, sched::wake's EXITED clause); tests/unit/schedwake/wake_dying.cc (was: exit-parks-for-deferred-switch, wake-from-a-thread-that-will-not-run-again-must-not-switch)

- **`cap-teardown-sweep-is-preemptible-and-must-resume`** -- When the last thread of a task has ended, the kernel releases the task's capabilities, and this work can be preempted. It never keeps interrupts masked for longer than one chunk. It always completes, even when the thread is switched out in the middle. This holds on every death path, including a cancel taken at a park.
  - *applies:* capability teardown, scheduler core; every arch
  - *source:* kernel/syscall/cap.cc (cap_teardown); kernel/sched/sched.cc (exit_current); tests/unit/schedwake/wake_dying.cc; tests/unit/parkdeath; tests/unit/capsweep

## Syscall, privilege & the user/kernel boundary

- **`syscall-in-priv-thread-context`** -- Every system call that reaches `syscall_dispatch` runs there privileged, in thread context, on a stack that only the calling thread owns. So any such call may block. Many threads may be blocked in system calls at the same time, and none touches the state of another. An IPC fastpath may instead complete a call inside its trap.
  - *applies:* syscall + privilege + resume-inline; armv7m, armv6m, rx, rv32imac, rv64imac, x86_64 (xtensa: plain call, trivially satisfied)
  - *source:* arch/include/kickos/arch/arch.h (the arch_syscall contract); arch/arm/armv7m/switch.S (SVC_Handler, svc_trampoline); Kconfig (KICKOS_KERNEL_STACKS); arch/xtensa/lx6/arch_xtensa.cc (arch_syscall); porting.md "The syscall entry, per arch"

- **`x86-64-entry-trusts-no-caller-stack`** -- On x86_64, ring 0 never reads or writes memory through a stack pointer that the caller chose, and it never runs kernel C code with RFLAGS.AC set. `SYSCALL` clears AC. An interrupt or exception entry, from either ring, starts with the AC of the interrupted code and clears it before it calls C.
  - *applies:* syscall, interrupt and exception entry; x86_64
  - *source:* arch/x86/x86_64/switch.S (kickos_x86_64_syscall_entry); arch/x86/x86_64/ring3_x86_64.cc (IA32_FMASK); arch/x86/x86_64/trap_x86_64.S (kickos_x86_64_trap_common); arch/x86/x86_64/include/kickos/arch/desc.h (ist_nmi, ist_machine_check); tests/static/check_x86_64_entry_cld.sh; porting.md "The syscall entry, per arch" (split from: syscall-in-priv-thread-context)

- **`trap-return-atomic`** -- An interrupt cannot split the return from a trap or an exception into a thread. No interrupt is taken between the moment the return state is prepared and the moment it is used. So the return reaches the right PC with the right privilege.
  - *applies:* trap/syscall return, critical section; armv7m, armv6m, rx, xtensa, rv32imac, rv64imac
  - *source:* arch/riscv/rv32imac/switch.S (.Lrestore); arch/rx/rxv3/switch.S (RTE); arch/xtensa/chip/esp32/startup.S; arch/arm/armv7m/switch.S (svc_trampoline); porting.md "Trap return"

- **`user-cas-fails-across-a-return`** -- (1) When a user `kickos_user_cas` is interrupted between its load and its store, and the kernel runs anything in between, the store fails and the user loop retries. (2) No interrupt handler writes a user word. Every kernel write of a user word runs in thread context.
  - *applies:* user compare-and-swap, every return to user mode, the kernel's word access; every arch
  - *source:* user/src/arch/armv6m/user_cas.S and user/src/arch/rxv3/user_cas.S; each arch's switch.S (the rewind, the `clrex`, `.Lrestore`'s sc, F_SCOMPARE1); arch/include/kickos/arch/atomic_cas_masked.h; tests/unit/atomiccas; selftest (`user_cas_switched_out`); user/apps/common/ucasrewind and tests/integration/check_rewind.sh; porting.md "Compare-and-swap at both levels"

- **`user-atomics-ride-the-user-cas`** -- In user code, a compiler read-modify-write of 1, 2 or 4 bytes is atomic against every thread of the same kernel instance, on every arch. It never blocks. Its ordering is at least as strong as its memory-order argument asks. A read-modify-write of 8 bytes fails to link on armv6m and rxv3. A read-modify-write is not atomic against a thread of another AMP instance.
  - *applies:* the compiler's atomics in user code, libstdc++'s reference counts; armv6m and rxv3 (every other arch: the compare-and-swap instruction)
  - *source:* user/src/user_atomic.cc; conan/toolchain/conanfile.py (`_check_lock_policy`); tests/unit/useratomic; tests/integration/check_uatomic.sh

- **`mutex-word-is-keyed-on-its-memory`** -- The kernel identifies a user word it waits on by the physical memory that holds it. One frame mapped at two addresses, in one space or in two, is one word. A static in a space's private data is a separate word in each space.
  - *applies:* the keyed wait's word, the user/kernel boundary; every backend
  - *source:* kernel/syscall/word.cc (word_ref, word_open, word_key); kernel/sync/sync.cc (record_find, record_take); tests/unit/sysdispatch/word_ref.cc; tests/unit/wordref; selftest (the contended word arms)

- **`word-call-admission`** -- A call of one kind (mutex or plain wait) on a word where threads already wait as the other kind answers -KOS_EINVAL. A mutex word that names anyone but its recorded owner answers -KOS_EINVAL. If `KOS_WORD_WAITERS` was cleared on a live mutex record, the kernel sets it again. Before it reads a word, every word call refuses these words, in this order:
  - a misaligned word (-KOS_EINVAL);
  - a word in device memory (-KOS_EINVAL);
  - a word that the caller cannot write (-KOS_EFAULT);
  - a word in memory that is not normal cacheable memory (-KOS_EINVAL);
  - under `KICKOS_AMP_SHARE`, a word in the partition's user share (-KOS_EINVAL).
  - *applies:* the keyed wait's word, the user/kernel boundary; every backend
  - *source:* kernel/syscall/word.cc (word_ref, word_open, word_writable); kernel/syscall/syscall_mem.cc (thread_writable_ok, thread_writable_found); kernel/sync/sync.cc (lock_attempt, unlock_attempt); tests/unit/sysdispatch/word_ref.cc; tests/unit/mutextimed; tests/unit/ampshare/share_word.cc (split from: mutex-word-is-keyed-on-its-memory)

- **`a-waiter-can-always-write-its-word`** -- A waiting thread can always write the word it waits on. A call that takes this write access away (an unmap, a stack free, a retype) first ends the waits on that word with -KOS_EFAULT. On a translating board, a forged owner id counts only when it names a thread that can write the word. So in private memory, an id that names a thread of another space is treated as if its owner had died. An id that names a live thread of the same space is waited on, like any owner.
  - *applies:* the keyed wait's word, thread exit, unmap and retype; every backend
  - *source:* kernel/sync/sync.cc (word_reach_lost); kernel/syscall/word.cc (word_could_hold); kernel/include/kickos/aspace.h (aspace_remap_takes_write); kernel/thread/thread.cc (task_self_grant); tests/unit/sysdispatch/word_ref.cc; tests/unit/regionsync; selftest (the unmap and retype arms) (split from: mutex-word-is-keyed-on-its-memory)

- **`trap-path-reseats-a-caller-owned-register-before-using-it`** -- A trap entry never computes a kernel address from a register that the interrupted thread controls (on RISC-V: gp, tp, sp).
  - *applies:* trap entry, privilege boundary; rv32imac (rv64imac seats its anchor from a link-time word)
  - *source:* arch/riscv/rv32imac/switch.S (the seat at trap entry, the re-anchor in .Lrestore, `.option norelax`); porting.md "The RISC-V RV32IMAC arch"

- **`riscv-tp-is-the-resuming-threads-own`** -- On RISC-V, a resumed thread never sees a `tp` value that another thread left. So `tp` carries nothing from one thread to another.
  - *applies:* context switch, isolation; rv32imac, rv64imac
  - *source:* arch/riscv/rv32imac/switch.S and arch/riscv/rv64imac/switch.S (.Lrestore); user/apps/common/selftest/main.cc (`tp_switched_in`)

- **`v8m-psplim-names-the-live-stack`** -- On a core with stack limit registers (ARMv8-M Mainline: an505, rp2350), every thread-mode stack overflow is caught. The hardware checks every SP write and every exception entry against a limit, and this limit leaves room for the register blocks that software pushes below SP. An unprivileged overflow kills its task. An overflow in privileged code or on the main stack panics. The report of a main-stack overflow never runs on the main stack.
  - *applies:* stack bounds, fault isolation; armv7m on `an505` and `rp2350` (qemu-m33 and every pizero2350 preset)
  - *source:* platform/an505/chip.yaml and platform/rp2350/chip.yaml (`stack_limit`); arch/arm/armv7m/include/kickos/arch/armv7m_trap_stack.h; arch/arm/armv7m/switch.S; arch/arm/armv7m/arch_armv7m.cc (kickos_armv7m_stkof); arch/arm/chip/rp2xxx/rom_call.S; tests/integration/check_faultsurvive.sh, check_pspguard.sh and check_splim_plant.sh (`stkof`); porting.md "ARMv8-M stack limit registers"

- **`no-return-takes-privilege-from-thread-memory`** -- With `KICKOS_KERNEL_STACKS` 1, a return into a thread never takes its privilege state (return PC, status word, privilege bits) from memory that this thread or any thread of its task can write, and no saved privileged context is ever kept in such memory. With `KICKOS_KERNEL_STACKS` 0 (armv7m without an MPU, so with no privilege boundary), a system call enters its privileged trampoline and returns through a frame on the caller's own stack.
  - *applies:* every return into a thread, privilege; armv7m, armv6m, rv32imac, rxv3
  - *source:* arch/arm/armv7m/include/kickos/arch/context.h (arch_context::exc_return); arch/arm/armv7m/switch.S and arch/arm/armv6m/switch.S (SVC_Handler, PendSV_Handler, SCRUB_FRAME); arch/arm/common/fault_resume.h; arch/riscv/rv32imac/arch_rv32imac.cc (arch_context_init); arch/rx/rxv3/arch_rxv3.cc (kickos_rx_soft_trap_report); selftest (`parked_frame_exc_return`, `parked_frame_ipsr`, `svc_in_it_block`), `privwindow`, `faultsurvive` (`swtrap`, `forge`, `mppforge`, `wildspin`), `svcfp`; porting.md "Context switch and thread state, per arch" (was: npriv-banked-on-switch)

- **`user-thread-return-via-syscall`** -- When the entry function of a thread returns, the thread exits cleanly, as if it had called the exit system call. This holds whatever the thread's privilege.
  - *applies:* syscall + privilege, thread exit; armv7m, armv6m, rx, rv64imac
  - *source:* each arch's arch_context_init (the return address by privilege); kernel/task/image.cc (kickos_image_thread_return); user/src/syscall_stubs.cc (kickos_user_thread_return); kernel/thread/thread.cc (kickos_thread_return)

- **`task-within-its-budget-finds-its-slot`** -- Every task has a fixed budget for each kind in `KOS_BUDGET_KINDS`, set when the system is built. A stated budget is refused when it is lower than what the composition shows the task holds. A task within its budget always finds its slot, whatever other tasks hold. The endpoint that the kernel's standard output keeps has a slot of its own. A request past the budget is refused before any slot is claimed (-KOS_EAGAIN, or NULL from `kos_ram_alloc`). What a task uses is what it holds now, so a close, an unbind or a death gives it back. Capability slots are different: the table is the task's from its create to the end of its death sweep.
  - *applies:* syscall object pools, threads, memory; kernel (all arches)
  - *source:* user/include/kickos/sys/budget.h (`KOS_BUDGET_KINDS`); kernel/task/task.cc (`task_budget`, `task_usage`, `task_admit`); kernel/syscall/cap.cc (`task_object_usage`); tools/compose/kickos_compose/supply.py (`check_budgets`); tests/unit/taskbudget; user/apps/common/budgetwit; architecture.md "Task budgets"

- **`root-unprivileged-idle-alone-privileged`** -- Only the idle threads, one per kernel core, are privileged, for the whole life of the system. Root and every spawned thread are unprivileged from their first instruction, on every board. No knob, preset or call changes this. A spawn has no way to ask for privilege, so an unprivileged thread has no way to get it.
  - *applies:* kernel init, syscall, user/kernel boundary; kernel (all arches), every board
  - *source:* kernel/init/kmain.cc (idle_attr / root_attr); kernel/include/kickos/thread.h (ThreadAttr::privileged default); user/include/kickos/sys/abi.h (kos_thread_params); user/apps/common/rootfault (was: privilege-escalation-gated)

- **`panic-call-scope`** -- A panic call by root, or by a holder of `AUTH_SYSTEM`, ends the system (root's return: `init-return-is-shutdown`). A panic call by any other thread ends only its task, with `KOS_EXIT_PANIC`.
  - *applies:* panic, syscall; kernel (all arches)
  - *source:* kernel/syscall/syscall.cc (the KOS_SYS_PANIC arm); user/apps/common/panicgate (case 6) (split from: root-unprivileged-idle-alone-privileged)

- **`no-core-holds-a-dead-space`** -- The translation base of a core always names the space of the thread it runs, or the boot root. So no core ever holds the root of a task that has lost its last member.
  - *applies:* address spaces, thread exit; every translating backend
  - *source:* kernel/sched/sched.cc (exit_current, aspace_install_boot, Thread::left_space); kernel/mem/aspace.cc (aspace_release); tests/unit/deathspace; tests/unit/reentseat; user/apps/common/taskleave (split from: root-unprivileged-idle-alone-privileged)

- **`fault-kills-the-unprivileged-thread-task`** -- Fault isolation is built where `KICKOS_FAULT_ISOLATION` is set. It needs a privilege ring and a backend that ports it (for the sim, only on an x86_64 host). Where it is built, a fault taken by unprivileged code in thread context kills the whole task of that thread. The system keeps running, unless that thread was the last live one. Every other fault panics: a fault in privileged code, in an ISR, in syscall dispatch, in a thread that is already dying, or one that the backend cannot contain, such as an armv8a SError. Flat boards follow these rules too, root included. Where fault isolation is not built, every fault panics.
  - *applies:* fault handling, privilege, thread exit; armv7m, armv6m, armv8a, rv32imac, rv64imac, rxv3, x86_64, sim, where `KICKOS_FAULT_ISOLATION` is built
  - *source:* kernel/init/fault.cc (kickos_fault_kill_thread, kickos_thread_fault_exit); arch/include/kickos/arch/arch.h (arch_fault_is_user_thread); kernel/sched/sched.cc (exit_current, where `dying` is set); user/apps/common/faultsurvive and tests/integration/check_faultsurvive.sh; porting.md "Fault-isolation contract"

- **`contained-fault-keeps-the-console`** -- A contained fault never takes the console from its owner and never leaves it stuck. The system still has a working console after a task dies.
  - The owner of the console (the kernel or a published driver) prints the fault record later, in thread context.
  - The record comes before any line sent after the fault. There is one exception: when the fault also ends the driver, the record comes once the driver has ended.
  - Printing the record never blocks the dying thread on a busy or dead driver. Each line waits a limited time for room. The line is dropped when that wait fails: the channel is stuck, the wait is on the dying thread's own task, or a cancel comes during the wait.
  - A dying thread never prints the fault facts of another thread. A second fault can overwrite a record before it is printed. The thread that lost its record then reports its PC as lost.
  - *applies:* fault handling, console, diagnostics; armv7m, armv6m, rv32imac, rv64imac, rxv3, sim
  - *source:* each arch's fault reporter (the kill test ahead of any output); kernel/init/fault.cc (FaultRecord::owner, kickos_fault_record, kickos_thread_fault_exit); kernel/init/console.cc (krecord_end); kernel/init/console_tx.cc (console_held_*); tests/unit/consolehold; tests/unit/faultline; tests/integration/check_sim_pubpanic.sh and check_sim_faultsurvive_pub.sh; console.md "A fault record while a driver owns the console"; porting.md "Fault-isolation contract" (was: fault-kill-path-never-enters-panic, fault-record-is-printed-only-by-its-owner)

- **`fault-frame-untrusted-until-proved`** -- These rules say when the kernel reads a fault frame, and whether a fault ends one task or the whole system.
  - The kill path reads a fault frame only when it has proved that the faulting thread really produced it: the whole frame was stacked, inside the thread's own stack.
  - A panic report reads a frame only where the read cannot fault again. Where the core has stack limit registers, the report marks as unverified a stack-overflow frame that the limit clamped.
  - On ARM, a wild or overflowed unprivileged stack, a stacking abort, or a fault taken from Non-secure state kills only the thread's task, not the system. There is one exception: when the thread has no exit stack (no thread, idle, no recorded stack), the fault panics.
  - On ARM, the record gives the PC only from a proved frame, and says that the PC is unknown otherwise. So an overflow frame that was fully stacked inside the thread's stack gives a PC. The PC of an imprecise bus fault is marked unverified.
  - A privileged fault panics.
  - An imprecise bus fault taken over a handler is charged to the interrupted thread when all of these are true: it preempts the handler at the handler's entry barrier, there is no other fault status, HFSR is zero, the interrupted thread is unprivileged, and the handler's return names Secure thread mode on the PSP. The kill then waits until the handler finishes. Any other fault taken over a handler panics.
  - Bring-up leaves nothing to Non-secure state. It refuses to boot if any of its settings for this did not take effect.
  - *applies:* fault handling, memory safety; armv7m, armv6m, rv32imac, rv64imac, rxv3 (sim: no guest frame)
  - *source:* kernel/init/fault.cc (kickos_fault_frame_trusted, kickos_fault_frame_on_kernel_stack, kickos_fault_stack_top); arch/arm/armv7m/arch_armv7m.cc (arch_fault_is_user_thread, armv7m_entry_fault_is_threads); arch/arm/armv7m/include/kickos/arch/armv7m_fault_frame.h; arch/arm/armv6m/arch_armv6m_fault.cc; arch/arm/common/fault_resume.h; tests/unit/v6mframe; tests/integration/check_faultsurvive.sh; porting.md "Fault-isolation contract"

- **`fault-exit-status-reaches-the-creator`** -- When a fault ends a task, any thread of the task that owns it reads `KOS_EXIT_FAULT` (139) from `kos_task_state`. A panic gives a different value, 132. When the faulting thread was the last live one, 139 is also the process status. The first end that a cancel did not cause sets the status, and later ends do not change it. So a fault still answers 139 when the other threads of the task leave later as cancelled. The death of an essential thread answers 139, unless the task had already ended. A task that a canceller ended answers `KOS_EXIT_CANCELLED`.
  - *applies:* thread exit, join, fault handling; kernel (all arches)
  - *source:* cmake/exit_geometry.cmake (KOS_EXIT_FAULT); kernel/sched/sched.cc (exit_current); kernel/task/task.cc (task_end, task_state_call); selftest (task_exit_member_fault) (was: task-scoped-death-and-a-cancel-that-reaches-every-park)

- **`every-syscall-caller-holds-a-pool-slot`** -- Root's thread slot is never given to another thread, for the whole life of the system. So no later thread can be taken for root or get root's authority.
  - *applies:* syscall, thread pool, kill gate; kernel (all arches), every board
  - *source:* kernel/init/kmain.cc (root's ThreadPool::alloc and the ROOT_INDEX assert); kernel/include/kickos/thread.h (ThreadPool::is_root); kernel/syscall/syscall.cc (KOS_SYS_EXIT); tests/unit/taskpool; architecture.md "Root's thread slot"

- **`user-args-validated-at-boundary`** -- The kernel checks every argument from a user at the system call boundary. A bad argument answers a negative -KOS_E* code. It never causes a kernel panic or a kernel access out of bounds.
  - These arguments are bad: a bad scalar, a buffer outside what the caller may reach (on a flat build, this means outside the chip's linker-defined memories), and a buffer that stops being reachable during the copy. For a buffer, the code is -KOS_EFAULT.
  - One `KOS_SYS_KCONSOLE_WRITE` call takes at most 4096 bytes. A call that already sent bytes answers their count, and the stdout writer calls again for the rest.
  - When a refused copy wrote a part of someone's buffer, that party is always told that the call failed, and never gets 0.
  - *applies:* user/kernel boundary; kernel (all arches)
  - *source:* kernel/syscall/syscall.cc (the dispatch `default:`, the KOS_SYS_KCONSOLE_WRITE clamp); kernel/irq/irq.cc (irq_line_admit); kernel/syscall/syscall_thread.cc (thread_create_call's prio bounds); kernel/syscall/syscall_mem.cc (user_range_ok, access_copy); kernel/syscall/syscall_ipc.cc (the ep_copy sites); arch/common/arch_ram_common.cc (the flat whitelist); user/apps/common/panicgate; selftest (ipc_one_buffer_both_ends, recv_buf_unmapped); ipc-call-reply.md "A copy the boundary check cannot promise"

- **`syscall-return-abi`** -- A system call that fails returns a negative -KOS_E* code. Its number and its meaning follow POSIX. Success is zero or positive.
  - Some calls also answer one 32-bit value, for instance a new capability. The value comes back in the result registers, beside the status, and the library stores it through the caller's pointer. A null or misaligned pointer answers -KOS_EINVAL, and nothing is done. When the caller cannot write through the pointer, the caller faults where the library stores the value, as far as the board protects that memory.
  - A call that creates a capability stores `KOS_CAP_NONE` through that pointer before it enters the kernel. So that fault leaves nothing created. A capability whose handle was never stored ends with the task that holds it.
  - For `kos_thread_create`, `kos_task_create`, `kos_frame_map` and `kos_window_get`, the kernel writes through the pointer itself. When it cannot, it takes back what it did and answers -KOS_EFAULT.
  - `kos_task_state` and `kos_thread_join` accept a null pointer from a caller that wants no exit status.
  - These calls do not answer an error code: `kos_ram_alloc` answers NULL on failure. `kos_cpu_clock_hz`, `kos_cpu_clock_set` and `kos_periph_clock_hz` answer a rate in Hz, and 0 means unknown or not done.
  - -KOS_ETIMEDOUT means that what the caller waited for did not come in time. It does not undo what was done before: a server may have taken the request of a call, a receiver may have taken a far send, and `kos_reply_recv` may have delivered its reply.
  - -KOS_ENOMEM, -KOS_EAGAIN, -KOS_EOVERFLOW and -KOS_EMFILE each name a different shortage. They are never merged into one.
  - -KOS_EOWNERDEAD returns with the mutex held.
  - *applies:* user/kernel boundary, syscall ABI; kernel (all arches) + userspace wrappers
  - *source:* system/include/kickos/sys/errno.h; user/include/kickos/sys.h; kernel/syscall/syscall.cc (every dispatch return site, answer); user/src/syscall_stubs.cc (value_call, mint_call); tests/unit/valuecall; tests/unit/sysdispatch/cap_deliver.cc; ipc-call-reply.md

- **`handle-not-pointer-across-boundary`** -- No kernel pointer crosses the user/kernel boundary. A user names a kernel object by a handle. A stale handle fails to resolve, and never names a new object in the same slot.
  - *applies:* user/kernel boundary; kernel (all arches)
  - *source:* kernel/syscall/cap.cc (cap_resolve_e); kernel/include/kickos/instance.h (the generational slot pools)

- **`ring0-reaches-user-pages-only-through-kaccess`** -- On a translating backend, the kernel never touches a user page through the user's own address. Some hardware offers a guard against this (PAN or the reserved empty root, SUM clear, SMAP and SMEP). Where it does:
  - The guard is on for every kernel instruction, on every core, from bring-up.
  - No frame that the kernel builds and no entry from ring 3 lifts the guard. There is one exception: an x86_64 interrupt or exception entry runs its first instructions with the RFLAGS.AC of the interrupted code, until the entry clears AC.
  - A kernel access to a user address faults and panics.
  - *applies:* user/kernel boundary; armv8a, rv64imac, x86_64 (region backends: N/A)
  - *source:* kernel/syscall/syscall_mem.cc (access_copy, kaccess_from_user, kaccess_to_user, kaccess_word_get, kaccess_word_put); kernel/include/kickos/word.h (WordAccess); arch/arm64/armv8a/arch_armv8a.cc (kickos_armv8a_uguard_init, kickos_armv8a_spsr_el1h); tests/integration/check_uaccess.sh; tests/unit/mapexec; porting.md "The kernel cannot reach a user page"

- **`object-access-via-task-cap`** -- A user thread reaches a kernel object (endpoint, notification, IRQ binding) only through a capability that its task holds, never through a global id. All threads of a task hold the same capabilities, under the same handles. A closed capability or a destroyed object never resolves. The kernel checks the use rights (WAIT, SIGNAL) at every use, and TRANSFER when a task is created. A delegated capability can only lose rights, with one exception: an endpoint capability with HANDOUT may give WAIT to a new task. When the last capability to receive on an endpoint goes, each thread waiting to receive there gets -KOS_EBADF. An ISR never resolves a capability. Mutexes and semaphores are user words, not kernel objects.
  - *applies:* user/kernel boundary, capability object model; kernel (all arches)
  - *source:* kernel/include/kickos/cap.h; kernel/syscall/cap.cc (cap_resolve_e, handle_close, cap_teardown); kernel/syscall/syscall_thread.cc (task_caps_give); kernel/irq/irq.cc (irq_event_isr); user/include/kickos/sys/abi.h (KOS_SPAWN_DELEGATED_CAP0); tests/unit/capsweep/task_table.cc (was: object-access-via-per-thread-cap)

- **`own-create-skips-reserved-cap-index`** -- Only the kernel writes the reserved capability indices (index 0 is stdout). A create or a grant never lands on one. When a holder closes or narrows one, the call is refused -KOS_EPERM.
  - *applies:* user/kernel boundary, capability naming; kernel (all arches)
  - *source:* system/include/kickos/sys/cap_index.h; kernel/include/kickos/cap.h (cap_run_free_build); kernel/syscall/cap.cc (cap_install, cap_install_at, cap_console_publish)

- **`mutex-owner-death-reaches-the-next-taker`** -- When a thread dies while it holds a mutex, exactly one taker is told: it gets -KOS_EOWNERDEAD, and it holds the mutex. This taker is the top waiter if any thread waited. If none waited, it is the next thread that takes, tries or waits. When a taker gives the mutex back unrepaired, the next taker is told, in the same order, for as long as it takes. The priority boost that the dying thread borrowed ends once its mutexes are handed over. This hand-over takes a time linear in the number of thread slots. The death stays reported until the dead holder's thread slot has been reused so many times that a new thread in it gets the same lock id.
  - *applies:* the mutex word's contended path, thread exit; every arch
  - *source:* kernel/sync/sync.cc (mutex_owner_exit, owner_resolve, lock_attempt); kernel/sched/sched.cc (leave_locked); kernel/include/kickos/lock_id.h; tests/unit/mutextimed; tests/unit/sysdispatch/word_ref.cc; selftest (mutex_owner_died, mutex_owner_died_nowaiter); user/apps/common/libcrace; architecture.md "What the mutex word reports, and to whom"

- **`libc-locks-belong-to-the-heap-owner`** -- The locks of the C library belong to the address space that owns the heap: per space on a translating board, per task on region and flat boards. They cost no capability, no kernel object and no budget. Taking a lock that is free does not enter the kernel. No thread ever takes a libc lock from a dead holder: the task of the next taker ends instead. Malloc's lock cannot deadlock with another libc lock: a thread that holds malloc's lock and takes another one traps.
  - *applies:* the C library's locks, the heap; every arch
  - *source:* user/src/newlib_lock.cc; user/src/mutex.cc; cmake/amp_share.cmake (kickos_multi_instance_heap_check); tests/unit/libclock; user/apps/common/libcrace; user/apps/common/libc_death

- **`authority-word-narrows-only`** -- The authority word of a task can only shrink, and it holds for all its threads. The create of a task gives only bits that the creator's task holds. A new thread is given none of its own. `kos_cap_narrow` only clears bits, and needs no authority. The word cannot be delegated or forged as a capability. Root holds every bit (`CAP_AUTH_ALL`) from its first instruction. Every action that needs authority checks its bit at that action. An action that needs none reaches only what the caller already holds, or reads a public report (`kos_amp_count`).
  - *applies:* user/kernel boundary, authority model; kernel (all arches)
  - *source:* kernel/include/kickos/task.h (Task::authority); kernel/include/kickos/cap.h (CapAuthority, CAP_AUTH_ALL); system/include/kickos/sys/cap_index.h (KOS_CAP_AUTHORITY); kernel/syscall/cap.cc (cap_check_authority, cap_seat_authority, cap_narrow); kernel/init/kmain.cc (root's seat); architecture.md "Object model, capabilities & IPC" (was: privilege-escalation-gated)

- **`mpu-apply-on-every-switch-in`** -- On a build that enforces with an MPU (`KICKOS_HAVE_MPU`; a board's flat variant does not), a thread always runs under the region set of its task and the region of its own stack. At its first start and at every switch-in, the whole set replaces the previous one. A grant is active for every thread of the task before the call returns. An unprivileged thread reaches only that: its code, its data, its domain regions and its stack. A region that the backend cannot describe is never applied. A part with too few MPU regions for a full per-thread set is refused at boot or at build, never silently cut short. A chip that resolves to enforcing but declares no region unit fails to configure.
  - *applies:* context switch, MPU, user/kernel boundary; kernel + sim + the MCU MPU backends
  - *source:* kernel/time/time.cc (kickos_switch_landed); kernel/include/kickos/thread.h (thread_regions_load); kernel/thread/thread.cc (task_self_grant, thread_stack_seat); each backend's kickos_arch_mpu_load; tests/unit/mpuload; tests/unit/rrlanding/region_landing.cc; porting.md "MPU load" (was: mpu-commit-writes-what-changed)

- **`pmsa-reprogram-keeps-the-fixed-rows`** -- On PMSAv7, the fixed MPU regions of a chip hold at every moment. This includes the time when a thread's regions are being written, and the time inside HardFault and NMI. A PMSAv8 chip cannot declare fixed regions: boot refuses them, because the PMSAv8 commit runs with the MPU off.
  - *applies:* MPU, context switch, fault/NMI paths; the ARM PMSA backends (armv7m, armv6m, PMSAv8), imxrt1062 above all
  - *source:* arch/arm/common/arch_arm_mpu_pmsav7.cc (kickos_arch_mpu_load, kickos_arm_mpu_init); arch/arm/common/arch_arm_pmsav8.cc (kickos_arm_pmsav8_init); porting.md "MPU descriptor encodings, per backend"

- **`grant-refuses-kernel-reserved-blocks`** (Rule 7) -- No grant overlaps a block that the kernel owns for life (timebase, interrupt controller, every access-permission controller and bus gate, clock and reset gates), or the bit-band alias of such a block. This holds for every granter, privileged ones included. A device grant must lie inside one of the chip's bus apertures. A window that the chip's bus gate would refuse in silence is refused -KOS_EPERM. A RAM grant must lie in the user arena, with one exception: the user share of an own-image AMP partition. An enforcing chip that does not declare its reserved blocks fails to link.
  - *applies:* memory-domain grant, MMIO isolation, single-ownership; kernel (grant/domain) + enforcing MPU chips
  - *source:* kernel/include/kickos/grant.h; kernel/grant/grant.cc (grant_hits_reserved, grant_region_admissible, grant_device_window_admit, grant_reserved_validate); kernel/thread/thread.cc (ram_region_admit); arch/include/kickos/arch/arch.h (arch_reserved_blocks, arch_window_gate_open)

- **`arena-block-owner-is-the-reserving-task`** -- Only a thread of the task that reserved an arena block can name that block in a system call. Naming a block of another task is refused -KOS_EPERM. Nobody can name the kernel's own blocks or the blocks of a dead task, even after the task's slot is reused. Every block is handed out zeroed, and any mapping of it reads these zeroes, even an uncached one. On a board without an MMU, the blocks of a task lie in one range set aside at boot, as large as its RAM bytes budget. Each start of the task finds the whole range free. When the owner table is full, `kos_ram_alloc` answers NULL and spends no arena.
  - *applies:* memory-domain grant, spawn admission, single-ownership; kernel + every enforcing backend, region and translating
  - *source:* kernel/mem/ramown.cc (ram_owner_alloc, ram_owner_nameable, ram_block_clear, ram_range_reset); kernel/include/kickos/vrange.h (vr_caller_nameable); tests/unit/ramowner; tests/unit/sysdispatch/ram_clear.cc and ram_life.cc; selftest (cross_task_block)

- **`dma-memory-belongs-to-the-device`** -- A device can have its own memory for DMA. The composition gives the size. The boot reserves this memory, and nothing frees it until the system stops. It belongs to the device, not to the driver. If the driver dies, the memory does not go to another task. Only a task that holds the device can use it, and only one task at a time. The next driver finds the same memory at the same address. It is full of zeroes, if the driver stopped the device before asking for it.
  - *applies:* memory-domain grant, device windows, driver death and restart; kernel + every backend with a bus master a task can hold
  - *source:* kernel/mem/dma.cc (dma_blocks_seat, dma_blocks_carve); kernel/syscall/syscall_dma.cc (dma_get_call); tests/unit/sysdispatch/dma_space.cc and ram_life.cc; tests/unit/ramowner/dma_carve.cc; `dmawit`

- **`a-held-device-reaches-only-its-dma-memory`** -- Some chips can hold a device to its own DMA memory. On such a chip, the boot does this before any task runs, and it stays until the next reset. The device then cannot read or write anything else, even if its driver is wrong or hostile. The chip refuses the access, and nothing changes. On the other chips, a wrong address can reach all of memory.
  - *applies:* memory-domain grant, device windows; `mk64f`, for its Ethernet controller
  - *source:* kernel/mem/dma.cc (dma_blocks_carve); arch/include/kickos/arch/arch.h (arch_dma_confine); arch/arm/chip/mk64f/chip_mk64f.cc (arch_dma_confine, kickos_arch_mpu_load); arch/arm/chip/mk64f/sysmpu_rights.h; tests/unit/ramowner/dma_carve.cc; tests/unit/k64fsysmpu; `k64eth` on the board

- **`kernel-alias-maintained-over-uncached-memory`** -- A task can map memory non-cacheable while the kernel's own view of it is cacheable. What the task (or a device) sees and what the kernel reads or writes for it then always agree: no stale or dirty line of the kernel's view ever reaches the non-cacheable mapping. A change of a mapping's memory type, in either direction, never exposes stale data. A wait on a word in uncached memory is refused. Under translation, a mapping call that has to sync can still be preempted: a cancel ends it at the start of the next round, and a kill ends it at an interrupt window. On a region board, the sync runs with interrupts masked, for a time that each backend bounds.
  - *applies:* the kernel/user copy seam, frame hand-out, every change of a mapping's memory type; the translating backends whose entries carry a memory type (armv8a, x86_64, rv64imac on `cv1800b`) and region backends defining `KICKOS_ARCH_ARENA_DCACHE`
  - *source:* kernel/syscall/syscall_mem.cc (alias_sync, grant_sync); kernel/mem/aspace.cc (sync_frames, presync_run); kernel/mem/frame_pool_unwritten.h; kernel/include/kickos/presync.h; the host gates `alias_sync`, `alias_sync_aspace`, `region_sync` and `sys_presync`

- **`amp-user-share-is-roots-reservation`** -- In an own-image AMP partition, root's task holds the user share on every node, from before root's first instruction.
  - Only root's task can name the share. Other tasks reach it only through a partition region that the init maps for them. No thread stack lies in it.
  - The share has one memory type for the whole partition. A mapping of the other type is refused -KOS_EBUSY.
  - The share is zeroed before any peer node is released.
  - Its base, size and flags are in `<kickos/amp.h>`.
  - A share that no board can honour is refused at configure, or boot panics where root's reservation cannot be made.
  - Under translation, a window names whole granules of the share (a part of a granule is -KOS_EINVAL), and a translating self-grant maps the whole share.
  - *applies:* AMP partitions, memory ownership; every own-image AMP build
  - *source:* kernel/amp/ampshare.cc (amp_share_seat); arch/common/amp_partition.ld.h; cmake/amp_share.cmake; tests/static/check_amp_share.sh; tests/unit/ampshare (the `amp_share_*` units)

- **`rv64-amp-node-is-held-to-its-own-memory`** -- Once the nodes run, none of them can touch another node's memory, node 0 included. Each kernel can reach the devices, unless its composition refuses it. This holds for a node's tasks, its kernel and its machine-mode code, from before its kernel starts until its core resets.
  - An access to another node's memory faults. A fault of a node's kernel stops that node alone, and the other nodes are told.
  - Node 0 is trusted: it starts the other nodes. Its own stray access to another node's memory faults too.
  - A device belongs to the node whose composition names it or one of its pins, or whose kernel has it as its console.
  - The region every node writes is open to every node, and so is what the chip file says every node needs.
  - A device that writes memory by physical address (a bus master) is not held by this.
  - *applies:* AMP partitions, memory ownership; rv64imac, every own-image AMP build
  - *source:* tools/compose/kickos_compose/partition.py (pmp_rows), pmp.py, composition.py (`own_devices_only`); arch/riscv/common/rv64_start.inc (_start); tools/compose/tests/test_pmp.py; tests/integration/check_amp_gate.sh

- **`task-data-starts-from-its-image`** -- The static data of every task starts from the original data of its image, never from the data of a running task. A create is not a fork, and a restart is a create. On a translating board, a write in one space never reaches the copy of another space. The image's startup (constructors, unwind tables) runs exactly once per space, before any thread of that space enters its entry. If the thread that runs the startup dies inside it, the task ends. A declaration with neither `restart` nor `start: on_request` starts once, and a later create answers -KOS_EPERM.
  - *applies:* address spaces, task creation, restart, thread creation; every backend
  - *source:* kernel/mem/aspace.cc (aspace_image_seed, data_copy); kernel/task/image.cc; user/src/image_start.cc (kickos_image_crt0, kickos_image_start_once); user/src/root_entry.cc (kickos_task_start); tests/unit/presync; tests/unit/sysdispatch; selftest (process_data_from_image, image_foreign_unmapped); TODO.md "Known limits"

- **`a-device-window-belongs-to-one-task`** -- Exactly one task holds a device window. All its threads have access to the device through it, on every board.
  - The window is closed (device disabled, any per-privilege bus gate shut) when its task gives it back or ends, before anyone else can be granted it. The end of one thread closes none.
  - A window has one holder at a time. A grant that overlaps a live one, even partly, is refused -KOS_EBUSY. This includes two entries of one window list.
  - An ending task lets go of its windows before it is reported dead. So a supervisor can start the next one at once.
  - Two tasks can hold channels that share one module gate only with explicit consent (`accepts: [coarse_gate]`).
  - A window over a bus-master device needs `AUTH_BUS_MASTER` as well as `AUTH_MEMORY`.
  - A memory window stays to the task's end. So does a device while the task holds its DMA memory or serves the console with it.
  - *applies:* MMIO isolation, memory domains, thread lifecycle; kernel + every enforcing chip
  - *source:* kernel/thread/thread.cc (dev_window_free, task_window_seat); kernel/sched/sched.cc (window_step); kernel/task/task.cc (task_release, task_device_drop); kernel/syscall/syscall_thread.cc (window_admit, windows_give, window_take_call, window_release_call); tools/compose/kickos_compose/composition.py (`coarse_gate`); tests/unit/windowclose; tests/unit/windowholder; tests/unit/sysdispatch/window_space.cc and window_region.cc (was: dev-window-has-one-holder, dev-window-access-is-thread-scoped-its-lifetime-task-scoped)

- **`a-task-ends-whole`** -- The whole task ends when one of its threads faults, makes a panic call, or calls `exit()` or `abort()`. It also ends when its entry thread ends for any reason, when a `KOS_THREAD_ESSENTIAL` thread ends, or when a thread of the task that owns it kills it. Every other member is then killed (`a-slay-needs-no-consent`). A thread that ends in any other way ends alone. An ended task takes no new member (-KOS_EBUSY). The task is reported dead, and its slot is reused, only once every thread has ended and the task's capabilities are released. When a task ends, by any cause, every task it still owns ends too. A task starts again only once the tasks that its last run owned are gone.
  - *applies:* thread lifecycle, scheduler, driver teardown; kernel (all arches)
  - *source:* kernel/sched/sched.cc (exit_current); kernel/thread/park.cc (task_cancel_group); kernel/task/task.cc (task_end, task_gone); tests/unit/taskdeath (was: task-scoped-death-and-a-cancel-that-reaches-every-park)

- **`a-cancel-reaches-every-park`** -- A cancel ends every kind of park. Where the call can return a code, it answers -KOS_ECANCELED. A cancelled mutex waiter never gets the mutex. A cancel takes effect only at the thread's next system call entry (or between two rounds of a mapping call), like a POSIX deferred cancel. It never takes effect inside a mutex unlock or a word wake, so a cancelled thread never dies holding a lock that it was handing over. When `kos_thread_cancel` returns 0, the cancel is accepted, but the thread may not be gone yet. Any thread of a task may cancel another thread of it, and no other task may. A thread may cancel itself: the call returns, and the thread ends at its next system call.
  - *applies:* thread lifecycle, IPC, sync primitives; kernel (all arches)
  - *source:* kernel/thread/park.cc (thread_abort_park, thread_cancel_kind); kernel/syscall/syscall.cc (the death point); kernel/syscall/syscall_thread.cc (cancel_target); user/src/mutex.cc; tests/unit/taskdeath; tests/unit/sysdispatch/thread_join.cc; selftest (t_thread_slay_gate); user/apps/common/libcrace (was: task-scoped-death-and-a-cancel-that-reaches-every-park)

- **`a-slay-needs-no-consent`** -- A kill ends its thread without the thread's consent. This includes a thread that runs on another core and makes no system call: it loses that core at the core's next scheduler pass. A join of a killed thread answers only once the thread is off its core.
  - *applies:* thread lifecycle, scheduler above one core; kernel (all arches)
  - *source:* kernel/sched/sched.cc (switch_book); kernel/thread/park.cc (thread_cancel_kind, sched::reseat); kernel/include/kickos/thread.h (thread_slay_claim_pending); user/apps/common/slaypeer and tests/integration/check_slaypeer.sh (was: task-scoped-death-and-a-cancel-that-reaches-every-park)

- **`privileged-write-seam-possession-and-allowlist`** -- The peripheral calls (enable, disable, clock rate, register write) and the port write name a window by its place in the task's window list. No call takes an address, so a thread cannot name a block that its task does not hold.
  - A peripheral call acts only on the block that its device window covers. The port write acts only on a port inside its port window.
  - A place that holds no such window answers -KOS_EBADF. The clock rate call has no error code: it answers 0 for a place that holds no device window, and also for a block with no clock.
  - A register write needs the whole register inside the window (-KOS_EINVAL otherwise). It also needs the (block, offset) pair on the chip's exact allowlist (-KOS_EPERM otherwise). A value with any bit outside the entry's mask is refused whole (-KOS_EPERM), never trimmed. A write to a block whose clock is off, or that is in reset, is refused -KOS_EIO.
  - Without a chip backend, enable and register write answer -KOS_ENOTSUP and the port write answers -KOS_ENOSYS, never a false success.
  - *applies:* MMIO isolation, syscall, user/kernel boundary; kernel + per-chip backends (every build)
  - *source:* arch/include/kickos/arch/arch.h (arch_periph_enable, arch_periph_disable, arch_periph_clock_hz, arch_periph_reg_write, arch_port_reg_write); kernel/syscall/syscall.cc (the KOS_SYS_PERIPH_* arms); kernel/syscall/syscall_mem.cc (caller_device_window, port_reg_write_call); arch/common/arch_periph_reg_write_default.cc; arch/arm/chip/xmc4800/chip_xmc4800.cc (the allowlist); tests/unit/sysdispatch (sys_periph_place, sys_memtype_admit, sys_window_flat); selftest (periph_enable_unheld, periph_reg_write_unheld, port_window); user/apps/xmc4800-relax/pvprobe; porting.md "Privileged register write"

- **`tls-carve-sits-below-stack-lo`** -- The thread-local storage and the C-library state of a thread sit below the lower bound of its stack. Every system call and every context switch refuses a stack pointer under that bound. A core with a hardware stack limit refuses one at every write of the stack pointer. The size of this area comes from the link, not from a knob. Every minimum stack size (the spawn minimum, the user and root stack sizes, the idle minimum) includes this area. A size that does not include it is refused at link or at spawn. Only an idle thread on an arch with no register for the thread pointer has no such area, and it reaches no `thread_local`.
  - *applies:* thread creation, TLS, stack bounds; armv7m, armv6m, armv8a, rv32imac, rxv3, lx6, sim (which checks no stack pointer)
  - *source:* kernel/thread/tls.cc (tls_carve, tls_stack_admissible); kernel/thread/reent.cc (reent_cell_seat); user/src/newlib_reent.cc; kernel/syscall/syscall_thread.cc (spawn_stack_admit); tests/unit/tlscarve; selftest (caller_stack); porting.md "Thread pointer and kernel stacks"

- **`thread-stack-any-size`** -- A thread stack may have any size and any place, on every arch, with or without `thread_local`. It needs the ABI's 16-byte alignment, the size and alignment that the memory protection unit can name, and room for the area of `tls-carve-sits-below-stack-lo` above the minimum stack size. Two threads of one program may have stacks of different sizes.
  - Where the arch has a register for the thread pointer (armv8a, lx6, rv32imac, the sim), the kernel writes it at every switch. Elsewhere (armv6m, armv7m, rxv3) a program finds its thread pointer from the word that holds its libc state, which the kernel writes at every switch.
  - *applies:* TLS, thread stack geometry, arena allocation; every arch
  - *source:* user/src/arch/arm/read_tp.S (__aeabi_read_tp); user/src/arch/rxv3/emutls.cc (__emutls_get_address); arch/Kconfig (ARCH_TLS_REGISTER); kernel/thread/reent.cc (reent_seat); kernel/thread/tls.cc (tls_stack_admissible); user/apps/common/tlsprobe; tests/unit/ramalign; tests/unit/tlscarve; porting.md "Thread pointer and kernel stacks" (was: tls-thread-pointer-forces-a-pow2-stack-stride)

## Tickless timer & clock

- **`timer-min-delta-guard`** -- A deadline is never armed in the past. A deadline that has already passed when the timer is programmed fires within `KICKOS_TIMER_MIN_DELTA_NS`. A wait whose deadline has passed answers at once, and a sleep whose deadline has passed yields. A round-robin quantum below the minimum delta is raised to it, so no user value causes an interrupt storm. Switching threads never delays a pending deadline. A queued deadline keeps its value, except a realtime one: every set of the realtime clock moves it.
  - *applies:* tickless timer; kernel + all arches
  - *source:* kernel/time/time.cc (ktime_rearm, program, ktime_sleep, ktime_wall_shift); kernel/time/realtime.cc (realtime_deadline_arm); kernel/include/kickos/time.h (ktime_floored); kernel/sched/policy_fifo_rr.cc (policy_on_switch_in); tests/unit/ktime/ktime_rearm.cc; porting.md "Clock and timer"

- **`rr-quantum-is-run-time`** -- A round-robin (RR) quantum is time that its thread runs, the interrupts taken meanwhile included. A thread that a higher priority preempts keeps the rest of its slice. If it stays on the same core, it also keeps its place ahead of its equals. So a thread never waits behind an RR thread of equal priority for more than one quantum of that thread's run time, however often that thread is preempted. If less than `KICKOS_TIMER_MIN_DELTA_NS` of a slice is left at a preemption, the slice ends there. A park, an exit, or a yield behind a peer gives up the rest of the slice, and the next run gets a full quantum. A yield with no peer keeps the core and the slice. Time run under a lent priority is charged like any other, and a lend that ends inside the slice costs the thread neither its place nor the rest. A slice that began under a lent priority gives the thread no place ahead of its equals when the lend ends. The time that the kernel needs to set up a thread before the switch (its address space, its memory regions) is not charged to its slice. The slice of a thread is armed before the thread runs.
  - *applies:* scheduler policy, tickless timer; kernel (all arches)
  - *source:* kernel/sched/policy_fifo_rr.cc (policy_on_switch_in, policy_on_switch_out, policy_on_slice_expire, policy_on_yield, policy_on_ready); kernel/sched/sched.cc (tick_rr, switch_book); kernel/time/time.cc (ktime_slice_start, ktime_land, ktime_on_timer); tests/unit/rrslice; tests/unit/rrlanding (was: rr-quantum-is-wall-clock, rearm-before-switch)

- **`timer-delta-clamp-before-convert`** -- A far deadline, up to UINT64_MAX, never overflows. The deadline of a sleep stops at the maximum value. A deadline beyond the counter's range fires early and is armed again for the rest. It is never late and never wraps.
  - *applies:* tickless timer, ns<->tick; armv7m, armv6m, rx, xtensa
  - *source:* each arch's arch_timer_arm (the clamp ahead of the ns*freq multiply); kernel/time/time.cc (ktime_sleep)

- **`cycle64-wrap-extend-atomic`** -- Where the clock extends a 32-bit counter in software, it never goes backwards, and any context can read it, thread or interrupt, at any priority, without masking. This needs one condition: the counter's overflow interrupt runs within half a wrap period of the wrap. If the interrupt runs later than that, a read made after the half period and before the interrupt runs is one wrap behind when it finds the overflow still pending.
  - *applies:* tickless clock; armv7m and armv6m (per chip: imxrt1062, stm32f411, sam3x8e, mps2, nrf51), rx (CMTW1)
  - *source:* arch/include/kickos/arch/wrap_extend.h (arch_wrap_extend); arch/arm/chip/imxrt1062/chip_imxrt1062.cc (kickos_gpt1_clock_isr); arch/rx/rxv3/arch_rxv3.cc

- **`clock-change-keeps-time`** -- A change of the core clock, at boot (PLL bring-up) or at run time, keeps time correct.
  - `now` stays continuous and never jumps.
  - Every ns deadline and every RR slice stays correct, with no rescaling.
  - The timer and the console baud rate follow the new clock rate.
  - The change garbles no byte on the console.
  - A change at run time is refused, and the rate stays the same, unless the kernel owns the console.
  - `kos_cpu_clock_set` answers the resulting rate in Hz (the unchanged rate when it is refused). It answers 0 only without `AUTH_PSTATE` or when the chip cannot change its clock.
  - *applies:* tickless timer, ns<->tick, clock retune, console baud; armv7m, armv6m, rx, xtensa; the retuning chips (xmc4800, mk64f)
  - *source:* kernel/time/clock_select.cc (cpu_clock_set); kernel/init/console_tx.cc (console_tx_reprime); arch/include/kickos/arch/clk_anchor.h; each arch's arch_timer_arm (the cached max_delta); tests/unit/consoleown/clock_retune.cc; tests/unit/clkanchor; console.md clause 11; porting.md "Clock and timer" (was: conversions-track-live-clock, clock-retune-coherence-tail, clock-anchor-sole-writer-at-rate-edge)

- **`timer-disarm-clears-pend`** -- Once the kernel disarms or reprograms the one-shot timer, no callback fires for the old setting. This includes a callback that was latched while the line was masked.
  - *applies:* tickless timer; armv7m, armv6m, rx, rv64imac
  - *source:* arch/arm/common/arch_arm_common.cc and arch/rx/rxv3/arch_rxv3.cc (arch_timer_disarm); porting.md "Clock and timer"

- **`deadline-owned-by-park-core`** -- With more than one kernel core, a deadline expires on the core where its thread parked. A core with no deadline of its own and no running RR slice has its comparator disarmed and takes no timer interrupt. There is one exception: when another core removes a deadline, the comparator stays armed for it. The core then takes that one interrupt, which wakes nothing, and re-arms from its own queue. With `KICKOS_SCHED_PERIODIC_TICK`, every core also takes the periodic tick.
  - *applies:* tickless timer, shared multicore model; kernel (armv8a, rv64imac, x86_64, xtensa)
  - *source:* kernel/time/time.cc (sleepq_insert, sleepq_remove, ktime_rearm, ktime_on_timer, ktime_deadline_cancel, ktime_wall_shift); kernel/include/kickos/instance.h (Kernel::sleepq); tests/unit/ktime/sleepq_cores.cc

## IRQ dispatch

- **`irq-table-no-null-slots`** -- An enabled IRQ line with no driver is masked and counted as spurious. It can never storm, and it is never silently dropped.
  - *applies:* IRQ dispatch; kernel + all arches
  - *source:* kernel/irq/irq.cc (irq_default_handler, irq_init); kernel/init/kmain.cc (irq_init)

- **`one-driver-per-line`** -- A line has at most one driver. A second claim or attach fails (-KOS_EBUSY, or false) and never replaces the first.
  - *applies:* IRQ dispatch; kernel
  - *source:* kernel/irq/irq.cc (irq_attach, irq_claim)

- **`no-driver-on-a-kernel-vector`** -- The kernel drives some lines itself: the tick and clock-wrap timers, the cross-core doorbells and the group parent vectors. Such a line can never be claimed or attached (-KOS_EPERM, or false). So no thread can mask a line that the kernel needs.
  - *applies:* IRQ dispatch; kernel + any arch routing a line to its own vector
  - *source:* kernel/irq/irq.cc (irq_line_kernel_owned); arch/include/kickos/arch/arch.h (arch_irq_line_kernel_owned); cmake/kernel_lines.cmake (KICKOS_KERNEL_LINES); tests/unit/irqquiesce

- **`console-returns-to-the-kernel`** -- A console handed to a userspace driver comes back to the kernel when the driver's task ends, and on any panic.
  - If a driver dies while its replacement is being started, the console goes to the replacement, or back to the kernel if that start fails.
  - Once the console is handed over, a user write to the kernel console is refused -KOS_EBUSY. After a driver's death, once the kernel has the device back, any thread may write to the kernel console until the next publish. When the driver is gone for good, the standard output goes back to the kernel console.
  - The kernel prints a line when a console driver dies.
  - If a driver fails before it starts running, the console goes back to what it was, for users too. The same holds when the task that is handing the console over ends. The end of one of its threads changes nothing once the hand-over call has returned, unless that thread is creating the driver.
  - A publish points the standard output of every thread outside the driver's own task at the console. This standard output uses one entry that belongs to the kernel. No task's budget pays for it, and no budget can refuse it. A dead console is charged to nobody.
  - Threads waiting to print move to the next driver when it starts running.
  - A create may give the child a standard output of its own. The child's budget pays for it. If nobody serves it any more, a write is refused and never goes elsewhere. A task that was given none uses the system's.
  - *applies:* console ownership; kernel + every board that publishes a console
  - *source:* kernel/init/console.cc (console_on_driver_death, console_handover_undo, kpanic_enter); kernel/task/task.cc (task_end); kernel/syscall/cap.cc (cap_console_task_ended, cap_console_back, cap_console_publish); tests/unit/consolepub; tests/unit/consolehold; tests/unit/windowholder; tests/unit/sysdispatch/spawn_refs.cc; user/apps/common/ownout; console.md clauses 7 and 8, and "A task's own standard output"

- **`kos-print-is-stdout`** -- `kos_print` is a write to stdout. It takes the same route as `write(1)`, and blocks where `write(1)` would. When it is refused, it tries no other route. It answers -KOS_EBUSY for the kernel console once it is handed over, unless the handover was cancelled. The task that serves the console gets no stdout. Only `kos_kconsole_write` drops output. A write is atomic per chunk of `KICKOS_KCONSOLE_CHUNK` bytes, 128 at most.
  - *applies:* every userspace print; every app, whatever console its compositions name; every console driver's own threads
  - *source:* user/src/print.cc; user/include/kickos/sys/emit.h; kernel/syscall/cap.cc (stdout_entry_of, cap_console_serve); tests/unit/stdoutwrite; tests/unit/consolehold; tests/integration/check_conrestart.sh

- **`publish-then-prove-before-any-client`** -- During a console handover, no client runs until the driver is proven to be receiving, or has died.
  - The publisher waits with no deadline. A driver that dies in bring-up gives the console back, and its start is reported as failed.
  - A driver that does not serve and does not end holds back every later start. KickOS sets no limit: the wait ends only when the driver serves or ends.
  - A publish needs HANDOUT (-KOS_EACCES otherwise). It leaves its caller with WAIT and HANDOUT on the endpoint. So from the publish on, the endpoint counts as served, and a send parks until the driver takes it.
  - If the handover is cancelled, waiting prints go back to the previous console. A sender with its own capability on the endpoint keeps waiting.
  - *applies:* console handover; every board with a userspace console service
  - *source:* system/init/compose/walk.cc (attempt, prove); kernel/syscall/cap.cc (cap_console_publish_through); kernel/syscall/syscall_thread.cc (console_publish_call, create_start); kernel/task/task.cc (KOS_TASK_READY); tests/unit/initwalk/driver_rules.cc; tests/unit/consolepub/publish_through.cc; tests/integration/check_sim_drvdeath.sh; console.md "The publisher's obligations" (was: console-publish-leaves-a-wait)

- **`irq-line-is-a-capability`** -- An IRQ line binding is reached only through a `CAP_IRQ` capability. Creating this capability needs `AUTH_IRQ`. The watch, the ack and the discard need it with `CAP_WAIT`, and a raise needs it with `CAP_SIGNAL`. The task that holds a pin chooses what triggers the pin's interrupt, even when another task waits on it. This choice is lost when that task ends or lends the pin. When the last capability is dropped, by a close or the end of the task, the line is detached, and every stale capability that names it does nothing. If a driver waits at that moment, this is safe: it waits on its notification, which still exists. When nobody can wait on a line's notification any more, the line is masked, and a task that still holds the line can attach it again. The ISR does no lookup, except one table read for a pin. A claim of a line that was just released waits until no core is still in its handler.
  - *applies:* IRQ dispatch, capability layer; kernel
  - *source:* kernel/include/kickos/cap.h (CapType); kernel/irq/irq.cc (irq_claim, irq_ref_drop, irq_signallers_release); kernel/syscall/cap.cc (the CAP_IRQ arms); kernel/syscall/syscall.cc (KOS_SYS_IRQ_CLAIM); tests/unit/irqbindown; tests/unit/sysdispatch/grace_drive.cc; selftest (t_irq_next_driver); ipc-call-reply.md

- **`notification-is-the-delivery-object`** -- A raise goes to a notification object. Several threads may wait on it at once. Each raised bit goes to one of them: the highest-priority thread that waits for it, the first come among equals. A bit nobody waits for stays pending. One given to a thread that ends before it runs again goes back. So a driver handover loses no event. A badged capability reaches its own bit and no other, and it cannot be badged again. Each capability and each attached IRQ binding keep the notification alive, and count against the task's budget. When the last capability to wait on it goes, each thread waiting there gets -KOS_EBADF. No authority bit controls the use of a notification: `CAP_WAIT` waits, `CAP_SIGNAL` signals, and attaching an interrupt line needs both.
  - *applies:* IRQ dispatch, IPC, capability layer; kernel
  - *source:* kernel/include/kickos/notify.h; kernel/notify/notify.cc; kernel/irq/irq.cc (irq_event_isr); kernel/notify/watch.cc; tests/unit/irqbindown; tests/unit/capbadge; tests/unit/amphold; selftest (t_notify_waiters_order, t_notify_waiters_leave, t_notify_waiters_recv, t_notify_waiters_end)

- **`isr-mask-then-wake-wait-rearm`** -- A claimed line is masked when it fires. The driver's next `kos_notify_wait` over its bit unmasks it. So a plain loop that waits and then services keeps receiving interrupts with no ack. `irq_ack` is optional. Calling it twice has the same effect as calling it once.
  - A pin's line works the same way: one wake per wait. An edge that comes before the wait is kept, and several edges are kept as one.
  - A raise on a masked line is latched once and delivered at the next unmask.
  - A claim does not arm the line. The first wait arms it, and drops any raise from before that wait.
  - A level line drops its latch at every re-arm, after the driver has cleared its device.
  - When a thread takes pending bits, only the lines whose own raise it took are re-armed.
  - A line tied to no notification cannot be armed (-KOS_EINVAL).
  - A parent that injects onto a line it delegated must arm the line first.
  - No interrupt dispatcher adds a mask that its handler tier never removes. So a bound line keeps delivering after every service.
  - *applies:* IRQ dispatch, ISR wakes pre-bound target; kernel + all arches
  - *source:* kernel/irq/irq.cc (irq_event_isr, irq_signallers_rearm, irq_ack); kernel/irq/irq_pin.cc; kernel/include/kickos/irq.h (IrqBinding); arch/include/kickos/arch/arch.h (the latch-and-coalesce contract); arch/include/kickos/arch/pin_irq.h; tests/unit/irqlinecore; tests/unit/irqpin; tests/unit/irqquiesce; selftest (t_irq_cross_core_wake, t_irq_reclaim_stale_raise); porting.md "IRQ dispatch from a doorbell" (was: line-masking-owned-by-handler)

- **`irq-handler-does-not-migrate`** -- With more than one kernel core, a thread that handles a line must be pinned to exactly the core of that line. These calls are refused -KOS_EPERM when the thread's own mask is not exactly that core: a claim, a wait over a notification that carries lines (the fused receive included), `irq_ack` and `irq_discard`. The kernel never moves the thread. The thread pins itself, or its spawner does.
  - *applies:* IRQ claim, wait, ack, discard, fused receive; kernel above one kernel core, every claimer in the tree
  - *source:* kernel/irq/irq.cc (irq_claim, irq_ack, irq_discard, admit_claim_core); kernel/notify/notify.cc (notify_named); kernel/syscall/syscall_ipc.cc (endpoint_reply_recv); tests/unit/irqlinecore; tests/unit/fusedwake

## Console

- **`console-line-atomic`** -- The kernel writes each console line whole: the bytes of two lines do not mix. There are three exceptions: two cores that panic together, a fault record that cuts into a line written without the ring, and a driver that still runs on another core when the kernel takes the console from it. While the ring holds bytes, no line goes around it. Every byte in the ring is sent, unless the device is stuck, or a panic comes at a point where it cannot take the kernel lock. A line of a fault record waits for room. It is dropped after one 50 ms stall in which no byte left the ring, or at once when the wait would depend on the faulting thread's own task.
  - *applies:* console ring, ISR band; kernel + every chip with a buffered backend
  - *source:* kernel/init/console.cc (console_emit); kernel/init/console_tx.cc (console_tx_insert_line, console_tx_isr); lib/include/kickos/console_tx.h; tests/unit/consolehold/record_room.cc and room_wait.cc; console.md clauses 1 to 4 (was: console-publish-prime-atomic)

- **`panic-console-probe-independent`** -- The output of a panic or of a terminal fault is best effort. On an image with a UART console, the kernel writes it to the UART by polling, whatever owned the console before, a userspace driver included. It needs no debug probe. What the ring still held goes out first, except when the panic cannot take the kernel lock: that part is then lost. A stuck UART loses the output but does not block the panic. A contained fault never takes the console back.
  - *applies:* panic and fault output, console ownership; kernel + every chip
  - *source:* kernel/init/console.cc (kpanic_enter and its reclaim); kernel/init/console_tx.cc (console_tx_disarm); arch/seam_defaults.cmake; console.md clause 8; porting.md "Fault-reporter contract"

## Telemetry

- **`telemetry-emit-atomic-one-lock`** -- Telemetry records take their sequence number and their timestamp in emission order. A context that preempts never breaks this order. The attempted and dropped counts are exact.
  - *applies:* telemetry emit; kernel + all arches
  - *source:* kernel/include/kickos/ktrace.h (ktrace_detail::put and the emitters); telemetry.md

- **`telemetry-record-atomic-drop`** -- A telemetry record is written whole or dropped whole, never torn. So the decoder never loses sync. A zeroed buffer never decodes as a record.
  - *applies:* telemetry sink; kernel + every RTT build
  - *source:* lib/rtt.cc (kickos_rtt_write_record_ch1); include/kickos/trace/record.h; telemetry.md

- **`switch-record-from-physical-contexts`** -- A SWITCH record names the two threads that really swapped, never a decision that an interrupt changed later. Several wakes in one ISR give exactly one SWITCH record. The from-id of the first switch is 0xFFFF.
  - *applies:* telemetry, context switch; armv7m, sim and every arch that emits switches
  - *source:* arch/include/kickos/arch/arch.h (arch_trace_stamp_id); arch/arm/armv7m/switch.S (PendSV_Handler's kickos_trace_switch_done call); arch/sim/sim.cc; kernel/thread/thread.cc (thread_create); telemetry.md

- **`idle-is-trace-id-zero`** -- In telemetry, the idle thread of the boot core always has thread id 0. No other thread ever gets 0 or 0xFFFF (no thread), even after the id counter wraps.
  - *applies:* telemetry, thread ids; kernel
  - *source:* kernel/thread/thread.cc (assign_thread_id); kernel/init/kmain.cc (the idle_tcb.id assert); kernel/include/kickos/thread.h (KICKOS_TID_IDLE, KICKOS_TID_NONE)

- **`telemetry-off-zero-cost`** -- When telemetry is compiled out, the kernel's structure layout and switch paths are byte-identical to a build that never had it: no symbols, no extra context field, no change in the hot paths. Turning telemetry on or off changes only the emission of records. It never changes masking, ordering or object lifetime.
  - *applies:* telemetry build gate; kernel + all arches
  - *source:* kernel/include/kickos/ktrace.h (the telemetry-off empty inlines); arch/arm/armv7m/include/kickos/arch/context.h (arch_context::trace_tid); arch/sim/sim.cc (arch_context_init, arch_shutdown) (was: telemetry-gate-emission-only)

- **`trace-clock-u32-anchored`** -- The closing SESSION record carries counts. No record is written after these counts are taken.
  - *applies:* telemetry clock and session close; kernel + all arches
  - *source:* arch/include/kickos/arch/arch.h (arch_trace_now); arch/sim/sim.cc (arch_shutdown's masked final drain); kernel/include/kickos/ktrace.h (ktrace_session); telemetry.md

## Scheduler & instance state

- **`instance-scoped-state-no-arch-crossing`** -- Several kernel instances share no kernel state. Each has its own ready lists, pools, IRQ table and telemetry counters. The nodes of an AMP image that share one copy of it are such instances. Several boards of one sim run are processes, and share nothing but the standard streams.
  - *applies:* kernel state; AMP on a shared image, several sim boards
  - *source:* kernel/include/kickos/instance.h (struct Kernel, kernel()); include/kickos/instance_local.h; arch/sim/start.cc (fork_boards)

- **`ready-member-is-placeable`** (`KICKOS_KERNEL_CORES > 1`) -- With more than one kernel core, a thread runs only on the cores in its affinity mask. When the mask of a running thread is changed and its core is no longer in it, the thread leaves that core at the core's next switch.
  - *applies:* scheduler, affinity; kernel above one kernel core
  - *source:* kernel/sched/sched.cc (publish_ready, switch_book); kernel/sched/policy_fifo_rr.cc (available_to)

- **`sched-ring-cannot-fill`** (`KICKOS_KERNEL_CORES > 1`) -- A wake or a placement toward another core is never refused or lost because there is no room.
  - *applies:* scheduler, cross-core wake; kernel above one kernel core
  - *source:* kernel/include/kickos/pool_storage.h (RING_DEPTH); kernel/sched/sched.cc (ring_stage); architecture.md "Scheduler internals"

- **`ready-never-waits-while-a-core-below-idles`** (`KICKOS_KERNEL_CORES > 1`) -- With more than one kernel core, a ready thread never waits behind a thread of equal or higher priority while a started core in its mask has a level strictly below its own priority. The level of a core counts what runs there, what is ready there, and what is on its way there. There is one exception: a thread with a pending kill stays on its core until the scheduler pass that handles the claim. The only way to get a handoff on the same core is to pin the threads.
  - *applies:* scheduler, placement; kernel above one kernel core
  - *source:* kernel/sched/policy_fifo_rr.cc (policy_place, policy_push_candidate, policy_declined); kernel/sched/sched.cc (place, drop_scan, push_take); architecture.md "Scheduler internals"

- **`tcb-link-node-shared-ready-xor-wait`** -- A timed wait keeps its one deadline through every phase of the wait. For a timed `KOS_SYS_CALL`, these are the send phase and the reply phase. A wake and the expiry of that deadline never both claim the same park.
  - *applies:* wait queues, timed waits; kernel (all arches)
  - *source:* kernel/sync/sync.cc (wq_block, wq_pop_highest); kernel/sched/sched.cc (wake_no_resched); kernel/time/time.cc (ktime_on_timer); kernel/syscall/syscall_ipc.cc (the timed parks)

- **`abandoned-reply-cannot-reach-a-later-call`** -- A server may keep the reply address of a call for as long as it likes, and use it after that call timed out or its caller died. The address then reaches nobody: not a later call of the same thread, not a thread that took the dead one's place, not a caller that waits for another task. The reply touches nothing and answers -KOS_ESRCH. Any thread of the task that received a call can answer it.
  - A server does not learn that a caller on another node gave up. Its reply to that one answers 0, and the caller's node drops it.
  - *applies:* IPC call/reply, local and far; kernel (all arches)
  - *source:* kernel/include/kickos/reply.h; kernel/syscall/syscall_ipc.cc (reply_caller, endpoint_far_reply_deliver); kernel/thread/thread.cc (thread_create); kernel/amp/ampwindow.cc (inbound_of); tests/unit/fusedwake/reply_address.cc; tests/unit/amphold; selftest (t_reply_abandoned, t_reply_slot_reuse, t_reply_stale_caller, t_reply_by_sibling, t_reply_other_task)

- **`a-blocked-send-is-a-rendezvous`** -- A blocked send or call is a rendezvous, local or far.
  - It is refused -KOS_ECONNREFUSED only when its endpoint can never be served again: no receiver is left, and no holder of `CAP_WAIT` or HANDOUT is left. Otherwise it parks under its own deadline. When the last such holder goes, every sender parked there is refused.
  - A far send returns only once a receiver on the serving node has taken it, or when it is refused or withdrawn, or when that node stops (`amp-a-stopped-node-holds-nobody`). Under `KOS_POLL` it is refused -KOS_EAGAIN while that node runs.
  - Senders parked on a replaced console endpoint move to the new one.
  - *applies:* IPC send and call, local and far; kernel (all arches)
  - *source:* kernel/include/kickos/endpoint.h (endpoint_servable); kernel/syscall/cap.cc (refuse_senders, senders_move); kernel/syscall/syscall_ipc.cc (rendezvous_once, far_rendezvous); tests/unit/amphold/hold.cc; tests/unit/capsweep/nested_teardown.cc; ipc-call-reply.md (the far send)

- **`amp-hold-landed-by-its-holder-or-given-back-at-exit`** (`KICKOS_AMP_NODE`) -- Only the thread that receives a far message copies its payload. It does so inside its own system call, with interrupts open. If the thread never makes this copy, its hold on the message is given back when the thread exits. So no far slot is lost or handed to a stranger. A copy that a resynchronisation made stale discloses nothing.
  - *applies:* AMP far IPC; every AMP node
  - *source:* kernel/syscall/syscall_ipc.cc (far_call_land, far_reply_land); kernel/syscall/cap.cc (cap_teardown); kernel/amp/ampwindow.cc; tests/unit/amphold/hold.cc; tests/unit/ampwindow/window.cc; ipc-call-reply.md "A FAR call"

- **`amp-nodes-map-their-shared-memory-alike`** (`KICKOS_AMP_NODE`) -- All nodes of an AMP partition map their shared memory the same way. It is cached only when the chip file says that their caches stay in step.
  - This holds for the kernels' part and for the tasks' part.
  - A build that cannot map it this way is refused. So are two images that map it differently, when they are put together.
  - *applies:* AMP partitions, memory type; every AMP build
  - *source:* cmake/amp_share.cmake; tools/compose/kickos_compose/partition.py; tools/amp/build-partition.sh; kernel/amp/ampshare.cc; tests/static/check_amp_share.sh; tests/static/check_image_rules.sh; tests/unit/ampshare

- **`amp-a-stopped-node-holds-nobody`** (`KICKOS_AMP_NODE`) -- When the kernel of an AMP node stops, by a panic, a terminal fault or an ordered shutdown, no thread of another node stays parked on it. Its peers run on.
  - Each call or send parked on that node ends with -KOS_EPIPE, whatever its deadline. A reply that the node published before it stopped is still delivered.
  - Each later call or send to it is refused -KOS_EPIPE at once, until the chip resets.
  - A call of that node that no receiver has taken yet is dropped. Its sends stay (`amp-a-stopped-nodes-send-is-still-received`).
  - A peer that was masked, or had not booted yet, learns of the stop all the same.
  - A node that was never loaded counts as stopped from the start. Calls and sends to it are refused at once.
  - A task that watches that node is told once: with the end of the parked calls, or as its watch starts where the node had stopped before.
  - This does not cover a node that hangs without a panic. That needs a deadline or a watchdog.
  - *applies:* AMP far IPC, panic and shutdown; every AMP node
  - *source:* kernel/amp/ampwindow.cc (stop_tell, node_service); kernel/init/console.cc (kpanic_enter, kickos_terminate); kernel/syscall/syscall_ipc.cc (rendezvous_once, endpoint_far_stopped_abort, kickos_amp_node_absent); kernel/notify/notify.cc (notify_nodes_stopped); kernel/notify/watch.cc (watch_node); tests/unit/amphold/hold.cc; tests/unit/ampwindow/window.cc; tests/integration/check_ampstop.sh; selftest (t_amp_node_gone, t_amp_far_call); ipc-call-reply.md "A node that stops"

- **`amp-a-stopped-nodes-send-is-still-received`** (`KICKOS_AMP_NODE`) -- A send that an AMP node published before it stopped is still delivered to a later receive, while its endpoint can still be served.
  - *applies:* AMP far IPC, panic and shutdown; every AMP node
  - *source:* kernel/amp/ampwindow.cc (dispatch_call, take_call); kernel/syscall/syscall_ipc.cc (endpoint_far_stopped_abort); tests/unit/amphold/hold.cc; tests/integration/check_ampstop.sh; ipc-call-reply.md "A node that stops"

- **`join-accepts-the-unreclaimed-exit`** -- Any thread of a task may join another thread of the same task, before or after its exit, and no other task may. A join of a thread that has already exited returns 0 and its exit status at once, for as long as its slot has not been reused. A cancel of such a thread answers -KOS_EBADF. A thread handle goes stale only when its slot is reused.
  - *applies:* thread join and cancel; kernel (all arches)
  - *source:* kernel/include/kickos/thread.h (ThreadPool::alloc, ThreadPool::resolve); kernel/syscall/syscall_thread.cc; selftest (t_thread_join)

- **`sem-post-direct-handoff`** -- When a semaphore post finds a waiter, it gives its unit directly to the highest-priority waiter (FIFO among equals). So an uncontended take never overtakes a parked waiter. No unit is ever lost or counted twice, across cores included. A timed waiter either gets a unit (answers 1) or times out (-KOS_ETIMEDOUT), never both. A later post that finds no waiter keeps its unit in the semaphore.
  - *applies:* semaphores, the plain word; kernel (all arches)
  - *source:* kernel/sync/sync.cc (word_wait, wake_attempt, word_wake); user/src/sem.cc; tests/unit/semtimed/word_timed.cc

## App entry & init seam

- **`app-entry-via-init-seam`** -- A plain app writes only `int main` and a composition. Once kernel init is complete, the root thread enters the init through one function, `kickos_init_entry`. The composed init grants each task exactly the authority that its declaration lists.
  - *applies:* app entry, init; every image
  - *source:* user/src/root_entry.cc (kickos_root_entry); system/init/compose/entry.cc; system/include/kickos/sys/init.h

- **`init-return-is-shutdown`** -- The whole system shuts down, with that status, when the init returns, when root exits, or when any thread of root's task calls `exit()` or `abort()` (a failed assert does). This happens even when children are still alive. The console is drained first. Root must hold `AUTH_SYSTEM`: if it dropped the bit, the kernel panics instead. If the init faults, every task ends, then the system ends with the init's status. The fault record is printed first, on a console that can hold it. A persistent init must never return.
  - *applies:* init, shutdown; every image
  - *source:* user/src/root_entry.cc; kernel/init/console.cc (kickos_terminate); kernel/syscall/syscall.cc (the KOS_SYS_SHUTDOWN and KOS_SYS_EXIT arms); user/src/newlib_stubs.cc (_exit); tests/unit/sysdispatch/shutdown.cc

- **`ctors-run-before-their-image-entry`** -- The global constructors of an image run once per start (on a translating board, once per space). They run in thread context with the kernel live, so they may make system calls. They run before the first thread of the image, whichever it is, enters its entry function. A constructor must not assume that the init's bring-up came before it, and must not assume that it did not.
  - *applies:* image startup, C++ runtime; every image
  - *source:* user/src/image_start.cc (kickos_image_start_once); user/src/root_entry.cc; user/src/task_enter.cc; kernel/init/kmain.cc (__kickos_app_init_array_start / _end); user/apps/common/cxxtest; porting.md "Linker-script bounds"
