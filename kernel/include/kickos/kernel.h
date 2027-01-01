// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#ifndef KICKOS_KERNEL_H
#define KICKOS_KERNEL_H

#include <stddef.h>
#include <stdint.h>

#include <kickos/diag.h>
#include <kickos/instance_local.h>
#include <kickos/thread.h>
#include <kickos/held.h>

namespace kickos
{

    // Kernel entry, after arch_init. The host argv is forwarded to the app entry.
    int kmain(int argc, char** argv);

    // The completed input bytes, n or fewer. A kernel caller may ignore it. The SYSCALL may
    // not, or a dropped middle chunk leaves a hole in a line whose later chunks were taken.
    int kconsole_write(char const* buf, size_t n);
    // -KOS_EBUSY once the kernel console is not KERNEL_OWNED: a publish, a reclaim or a panic
    // took it, and nothing was written. Where `wait` holds it waits for room in a full ring and
    // writes then; where it does not, it answers -KOS_EAGAIN wherever it would wait.
    // -KOS_ECANCELED where the writer is cancelled.
    int kconsole_write_user(char const* buf, size_t n, bool wait);

    void kputs(char const* s);
    void kprintf(char const* fmt, ...) __attribute__((format(printf, 1, 2)));

    // KOS_SYS_TERMINAL_OUTCOME's word: 0 unset, else the outcome plus one in the low half-word
    // and its complement in the high one. It outlives the thread that set it, so a dying system
    // reads it only when the halves agree, and halts otherwise.
    extern InstanceLocal<Atomic<uint32_t, Order::ACQUIRE | Order::RELEASE>> g_terminal_outcome;

    // KOS_SYS_TERMINAL_OUTCOME for `caller`: the last one set stands.
    int terminal_outcome_set(Thread* caller, uint32_t outcome);
    // Whether `caller` may end the system by `outcome`, now or at a panic: 0, -KOS_EPERM (no
    // AUTH_SYSTEM), -KOS_EINVAL (an unknown outcome), or -KOS_EPERM (the bootloader without
    // AUTH_BOOTLOADER, a reset on a node that does not own it).
    int outcome_admit(Thread* caller, uint32_t outcome);
    // False on an AMP node other than the partition's KICKOS_AMP_RESET_OWNER: a reset there
    // would end every node.
    bool reset_owned_here(void);

    // A thread-fault record: the kprintf_record lines a thread prints before its krecord_close.
    // kprintf_record offers the line again while the kernel's own console has no room for it,
    // until it goes or kconsole_record_wait gives it up; thread context, no lock held.
    // kprintf_fault offers it once: 0 once the console took it, else the room its refusal
    // waits for.
    void kprintf_record(char const* fmt, ...) __attribute__((format(printf, 1, 2)));
    uint32_t kprintf_fault(char const* fmt, ...) __attribute__((format(printf, 1, 2)));
    // Waits, interrupts open, until a refused record line of `need` ring bytes may be offered
    // again: for ring room or another context to end its line. False
    // where the line is to be dropped: the caller was cancelled, its own task holds the
    // console's registers or the line, or a stall window passed with nothing leaving the ring.
    // Thread context, no lock held.
    bool kconsole_record_wait(uint32_t need);
    // The record's last line is printed: the console line is free for other writers. What a
    // published console holds of the record waits for krecord_end, a slay between the two included.
    void krecord_close(void);
    // The exit's, once the thread is dying and before it ends `ending`, its task, or null where it ends
    // none: hands the held record to the console's driver, or keeps it for the reclaim, or for the
    // system's end, where this death ends that driver too.
    void krecord_end(Task const* ending = nullptr);
    // From an interrupt: one record line, held for a published console's driver and handed to it
    // at once, or queued in a kernel-owned ring. 0 where it was refused: no held record could take it
    // whole, or the console is reclaimed or panicked, its ring unarmed or full. It never waits on the
    // device: at most its first byte goes to a free TX slot, to start the drain, and with no TX
    // interrupt the bytes that find a slot free, the rest ahead of the next line written. `again`
    // offers a refused line once more, which RTT has already.
    int kconsole_isr_record(char const* buf, size_t n, bool again = false);
    // A thread ended inside its record or its kernel console write never reaches their ends: its
    // open record is dropped, its line and its chip-writer bracket left.
    void kconsole_slain(void);

    // Whether a live thread holds the console's registers. Caller holds IrqLock.
    bool console_window_held(void);
    // The hand-over that was `t`'s alone, the running thread's, its publish returning or its create
    // made again, is its task's from here on. Nothing where it has none.
    void console_publish_settle(Thread const* t);
    // Whether the hand-over is `t`'s: that of a publish which returned, until a create builds the
    // driver's task, then that task's until it starts. Null-safe: false. Caller holds IrqLock.
    bool console_handed_over_by(Task const* t);
    // `from`'s hand-over, if it has one, is `to`'s from here on: `to`'s end undoes it. Caller holds
    // IrqLock.
    void console_handover_pass(Task const* from, Task const* to);
    // `from`'s hand-over, if it has one, is thread `to`'s alone, as inside its publish, until
    // console_publish_settle or its end. Caller holds IrqLock.
    void console_handover_keep(Task const* from, Thread* to);
    // Undoes the hand-over console_handed_over_by names `t` for, or the publish `publisher` is
    // still inside, either one null for none: the console and the standard output are what they
    // were before it, the ring aside, which stays disarmed. False where there is none. Caller
    // holds IrqLock.
    bool console_handover_undo(Thread const* publisher, Task const* t);
    // Whether [base, base+size) overlaps the console's registers while the console is a task's
    // other than `t`, or handed over for one. Caller holds IrqLock.
    bool console_window_withheld(uintptr_t base, size_t size, Task const* t);
    // Whether [base, base+size) overlaps the console's registers while `t` serves the console:
    // only its end gives them back. Caller holds IrqLock.
    bool console_window_served(uintptr_t base, size_t size, Task const* t);

    // Unrecoverable error: report and halt the system.
    void kpanic(char const* msg) __attribute__((noreturn));

    // Leaves the thread INACTIVE: the caller publishes it with sched::add, under the same lock
    // that allocated it. A publish deferred past that lock leaves a child only a slay discards.
    void thread_create(Thread* t, void (*entry)(void*), void* arg,
                       void* stack_base, size_t stack_size, ThreadAttr const& attr);

    // Whether no task holds a device window overlapping [base, base+size), which does not wrap.
    // Caller holds IrqLock.
    bool dev_window_free(uintptr_t base, size_t size);
    // Whether task `t` holds a device window over [base, base + size). Null-safe: false. Caller
    // holds IrqLock.
    bool dev_window_held_by(uintptr_t base, size_t size, Task const* t);

    // Whether no held task domain, no task but `except` and no live thread's stack holds a data
    // region over [base, base+size) whose memory type differs from `attr`'s: one block cacheable
    // in one map and not in another is incoherent. Caller holds IrqLock.
    bool memory_type_free(uintptr_t base, size_t size, uint32_t attr, Task const* except);

    // The window's address as a number, the physical one of a create's list.
    inline uintptr_t window_base(kos_window const& w)
    {
        return reinterpret_cast<uintptr_t>(w.address);
    }

    // Records the admitted window `w` at `place` of `t`, which its create has not started yet.
    // Caller holds IrqLock.
    void task_window_seat(Task* t, kos_window const& w, uint8_t place);

#if not KICKOS_HAVE_ASPACE
    // Seat a self-grant of `c` in its task's region set, live for each of its threads before the
    // return: 0, or a refusal that changed nothing. Caller holds IrqLock.
    int task_self_grant(Thread* c, uintptr_t base, size_t size, uint32_t attr, Held held);
#endif

#if KICKOS_REGION_UNIT
    // `t`'s own descriptor, its stack's: none where its task's regions cover the stack.
    void thread_stack_seat(Thread* t);
#endif

#if KICKOS_ARCH_HAS_PORTS
    // Whether ports [base, base+count) lie inside one chip-stated aperture, and whether no
    // task holds any of them, as dev_window_free asks.
    bool port_aperture_ok(uintptr_t base, size_t count);
    bool port_window_free(uintptr_t base, size_t count);
#endif

    uint32_t window_memory_attr(uint8_t flags);

    // Break `t` out of whatever it is parked on and hand it `result`, without granting it what
    // it waited for. Every WaitKind is covered. `t` must be BLOCKED.
    void thread_abort_park(Thread* t, intptr_t result, Held held);
    // The same without the pass, as sched::wake_no_resched: true where `t` was readied, which
    // then owes the caller's one sched::resched_after_wake, or sched::place_ready.
    [[nodiscard]] bool thread_abort_park_no_resched(Thread* t, intptr_t result, Held held);

    // Raise `t`'s cancellation to `kind` and nothing else: no park is broken, so the caller
    // owes a reason `t` cannot be parked. Answers whether the record moved. Keeps
    // thread_abort_park's wait-kind unwind off the switch path's callgraph, where every
    // reachable assert is a panic taken inside the fault record being written.
    bool thread_cancel_escalate(Thread* t, uint8_t kind);

    // Raise `t`'s cancellation to `kind` and break its park. CANCEL_ASK leaves the thread its
    // cleanup window and ends it at its next syscall entry; CANCEL_SLAY claims its next resume
    // in switch_to. MONOTONIC in the enum's VALUES: a kind at or below the recorded one is
    // discarded, so a later ask can never demote a slay. A no-op on a dead or dying thread.
    void thread_cancel_kind(Thread* t, uint8_t kind, Held held);
}

// Enter the panic / fault dead-end. Call FIRST, before any dump is printed. In order: mask
// IRQs on this core (never restored), force the console onto the synchronous polled writer,
// drain the ring so the dump prints in order, then print KDIAG_FATAL. Idempotent.
extern "C" void kpanic_enter(void);

// For a core that may be inside the kernel lock's acquisition or holding it bare: no lock taken.
extern "C" void kpanic_refuse_unlocked(char const* line) __attribute__((noreturn));
extern "C" void kpanic_refuse_unlocked_hex(char const* head, unsigned value)
    __attribute__((noreturn));
extern "C" void kpanic_enter_unlocked(void); // prints KDIAG_FATAL, as kpanic_enter does
extern "C" void kpanic_write_unlocked(char const* buf, size_t n);

// Terminal for the panic / fault dead-end, shared by kpanic and the arch fault handlers. The
// fallback blinks the diag LED forever; host and QEMU override it across TUs to exit with a
// fault status. An ARM MPU/hard fault terminates HERE, never through kickos_terminate.
extern "C" void kfault_terminate(void) __attribute__((noreturn));

// The chokepoint every ORDERED halt goes through: KOS_SYS_SHUTDOWN's halt, KOS_SYS_EXIT by
// ROOT and last-thread-out. Drains the console, then ends the
// system via arch_shutdown: it halts, whatever terminal outcome is set.
extern "C" void kickos_terminate(int status) __attribute__((noreturn));

// Hands the chip to the terminal outcome KOS_SYS_TERMINAL_OUTCOME set: returns where none is
// set, it is halt, its word does not check, or the chip has no entry for it. Every
// kfault_terminate calls it once the console is drained; it takes no lock and prints nothing.
extern "C" void kickos_terminal_outcome_apply(void);

#define KICKOS_ASSERT(cond)                     \
    do                                          \
    {                                           \
        if (not(cond))                          \
        {                                       \
            ::kickos::kpanic("assert: " #cond); \
        }                                       \
    } while (0)

// A state the code believes cannot occur, where kpanic marks one it refuses to continue from;
// the two spellings stay apart so the first kind is greppable. Takes a diag.h catalogue entry,
// which carries its own "unreachable: " prose.
#define KICKOS_UNREACHABLE(msg) ::kickos::kpanic(msg)

#endif
