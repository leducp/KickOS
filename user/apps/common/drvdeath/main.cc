// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Console reclaim when the DRIVER DIES. USER_OWNED drops every kernel write, so a driver
// that exits without the reclaim hook leaves the system permanently mute: no panic
// banner, no fault dump, no kprintf. The hook is console_on_driver_death, run by
// exit_current AFTER cap_teardown. The reclaimed console takes user writes too, and with nobody left
// to start another driver standard output goes back there.
//
// The composition names testcon (user/apps/common/testcon) as stdout, with no restart, and main watches it.
// Sequenced by the wire and the init's death report, not by sleeps. The driver writes one line, then ends:
//
//   0. a raw kernel console write, refused because the console is published. Its ABSENCE is
//      the anti-vacuity witness: a line on the wire here means the console was never
//      published and every assertion below is meaningless.
//   1. kos::print() -> the published route, served by the driver, reaches the wire.
//   2. the driver exits, which ends its task: that end notes the console death, and the
//      reclaim runs once no thread of it holds the device.
//   3. the init reports the death on /self/events, and a send finds no endpoint, -KOS_EBADF.
//      That is what PROVES the driver is gone for good rather than merely slow, with no timing
//      assumption.
//   4. a printf of dfault, a task of no authority, a stdout write and a raw write reach the wire, each once.
//   5. dfault then faults: the kernel's record of it is on the wire too.
//
// With DRVDEATH_HELD the driver closes its endpoint after the line and lives on, its entry thread, at the
// lowest priority, holding the register window. A send parks there, and a thread faulting then leaves its record
// held for that driver. The release then ends the task while the window is still held: a writer parked
// across that end waits for the reclaim, which writes the record, then writes its line to the kernel
// console.

#include <kickos/apps/given.h>
#include <kickos/apps/peer_run.h>
#include <kickos/config/priorities.h> // KICKOS_PRIO_MIN
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/atomic.h>
#include <kickos/sys/cap_index.h>
#include <kickos/sys/emit.h>
#include <kickos/sys/errno.h>

#include <stdlib.h>

namespace
{
    size_t length(char const* s)
    {
        size_t n = 0;
        while (s[n] != '\0')
        {
            n++;
        }
        return n;
    }

    // One raw kernel console write: refused once the console is published.
    int32_t kconsole_raw(char const* s)
    {
        return kos_kconsole_write(s, length(s), 0u);
    }

    char const BLOCKED_LINE[] = "[drvdeath] blocked line, written once the console is back\n";

    // Blocks until the init reports the driver's death: bit 0, the console being the one task main
    // watches.
    bool wait_driver_death(struct kos_event const& events)
    {
        uint32_t bits = 0;
        return kos_event_wait(events, KOS_NEVER, &bits) == 0 and (bits & 1u) != 0;
    }
}

#if DRVDEATH_HELD

namespace
{
    using kickos::Atomic;
    using kickos::Order;

    // Above the window thread and main, at main's ceiling or below.
    constexpr uint8_t WRITER_PRIO = 9;
    // How long a parked writer is watched before it counts as parked, and how long its line may
    // take once the reclaim lands.
    constexpr std::chrono::milliseconds WRITER_PARKED{20};
    constexpr std::chrono::seconds WRITER_DONE{2};

    kickos::WriteResult g_blocked = {0u, 0};

    void blocked_writer(void*)
    {
        g_blocked = kickos::stdout_write(BLOCKED_LINE, length(BLOCKED_LINE));
    }

    // The kill gate is the TASK: main cancels the grandchild its child made, and the refusal
    // takes a thread of another task, the init's.
    kos_sem_t g_nest_done = KOS_SEM_INIT(0); // the child's gate back to main
    kos_sem_t g_nest_park = KOS_SEM_INIT(0); // what the grandchild and child wait on

    Atomic<kos_thread_t, Order::RELAXED> g_grandchild{KOS_THREAD_NONE};
    Atomic<uint32_t, Order::RELAXED> g_spin_release{0u};
    // The cancel of a target making no system call, its join, and its second cancel.
    int g_spin_rc[3] = {1, 1, 0};

    void spinner(void*)
    {
        while (g_spin_release == 0u)
        {
        }
        kos_yield(); // its first entry since the kill: its death point
        kos_exit(0);
    }
    Atomic<int, Order::RELAXED> g_root_kill_rc{1};  // 1 == the child never got that far

    // Root, which runs the init, takes the FIRST slot the thread pool ever allocates, so it is
    // index 0 at generation 0 on every board and posture, and handle_for(0) is the bare 0.
    // Change that encoding and this case silently names some other thread instead.
    constexpr kos_thread_t ROOT_THREAD = 0;

    void nest_grandchild(void*)
    {
        kos_sem_wait(&g_nest_park, KOS_NEVER); // never posted: alive until main cancels it
        kos_exit(0);
    }

    void nest_child(void*)
    {
        g_grandchild = kos::thread::create(nest_grandchild, nullptr, "nestgc", 9).id();
        g_root_kill_rc = kos_thread_cancel(ROOT_THREAD, KOS_CANCEL_KILL);
        kos_sem_post(&g_nest_done);
        kos_sem_wait(&g_nest_park, KOS_NEVER); // never posted: alive until main cancels it
        kos_exit(0);
    }

    // Runs while the console is still USER_OWNED, so nothing may be printed here: the
    // results are carried out as main's exit status.
    void kill_gate_matrix(int* bad_handle_rc, int* big_handle_rc, int* grandchild_kill_rc,
                          int* child_kill_rc, int* child_twice_rc)
    {
        // Both carry the reserved all-ones index (0x7fffffff at an aged generation), so
        // neither is mintable and both must fail to resolve.
        *bad_handle_rc = kos_thread_cancel(KOS_THREAD_NONE, KOS_CANCEL_KILL);
        *big_handle_rc = kos_thread_cancel(0x7fffffffu, KOS_CANCEL_KILL);
        // None is a legal answer, so an unrun matrix fails.
        *grandchild_kill_rc = 1;
        *child_kill_rc = 1;
        *child_twice_rc = 0;
        auto const child = kos::thread::create(nest_child, nullptr, "nestch", 9);
        if (not child.valid())
        {
            return;
        }
        kos_sem_wait(&g_nest_done, KOS_NEVER); // the grandchild exists
        kos_thread_t const gc = g_grandchild;
        if (gc != KOS_THREAD_NONE)
        {
            *grandchild_kill_rc = kos_thread_cancel(gc, KOS_CANCEL_KILL);
        }
        // Cancellation, not destruction: the child wakes out of its park and exits itself. It
        // runs above main, so it has exited by the time this returns. Killing it TWICE must not
        // resolve: the slot is EXITED and the generation only bumps at reclaim, so the
        // resolver has to reject on state, not on generation.
        *child_kill_rc = kos_thread_cancel(child.id(), KOS_CANCEL_KILL);
        *child_twice_rc = kos_thread_cancel(child.id(), KOS_CANCEL_KILL);
        // A kill answers once raised and parks nothing: this target makes no system call until
        // released.
        kos::thread::Handle const spin =
            kos::thread::create(spinner, nullptr, "nestsp", KICKOS_PRIO_MIN);
        if (spin.valid())
        {
            g_spin_rc[0] = spin.cancel(KOS_CANCEL_KILL);
            g_spin_release = 1u;
            g_spin_rc[1] = spin.join_for(WRITER_DONE);
            g_spin_rc[2] = spin.cancel(KOS_CANCEL_KILL);
        }
    }
}
#endif

namespace
{
    // The faulter's run, printing first where `prints` holds: 0 once its task is dead.
    int run_faulter(bool prints)
    {
        char const* const argv[] = {"dfault", "print", nullptr};
        kos_task_params fp = {};
        if (prints)
        {
            fp.argv = argv;
        }
        kos_task_t task = KOS_TASK_NONE;
        int rc = kickos::apps::create_peer("drvdeath_fault", fp, &task);
        if (rc == 0)
        {
            int status = 0;
            rc = kickos::apps::wait_dead(task, &status, std::chrono::seconds{2});
        }
        return rc;
    }
}

int main(int, char**)
{
    struct kos_event const events = kickos::apps::event("/self/events");
    int32_t const before_rc =
        kconsole_raw("[drvdeath] kernel console BEFORE death (must NOT reach the wire)\n");

#if DRVDEATH_HELD
    int bad_handle_rc = 0;
    int big_handle_rc = 0;
    int grandchild_kill_rc = 0;
    int child_kill_rc = 0;
    int child_twice_rc = 0;
    kill_gate_matrix(&bad_handle_rc, &big_handle_rc, &grandchild_kill_rc, &child_kill_rc,
                     &child_twice_rc);
#endif

    // Served by the driver, which then ends. kos_send is a
    // rendezvous, so this returns only once the driver has taken the message.
    kos::print("[drvdeath] published route live\n");

#if DRVDEATH_HELD
    // The receiver runs above main and has exited by now, and its task lives on: a send would
    // park, so a polling send and a non-blocking write take nothing, at once.
    int32_t const nowait_rc = kos_send(KOS_CAP_STDOUT, "x", 1, KOS_POLL);
    kickos::stdout_nonblock() = 1u;
    kickos::WriteResult const tried = kickos::stdout_write("x", 1);
    kickos::stdout_nonblock() = 0u;
    // A blocking writer parks: it outranks main, so it is in its send when this returns.
    kos::thread::Handle const writer =
        kos::thread::create(blocked_writer, nullptr, "dwriter", WRITER_PRIO);
    int const parked_rc = writer.join_for(WRITER_PARKED);
    // A fault ends its thread's task, so the faulter is a program of its own.
    int const faulted_rc = run_faulter(false);
    // The receiver is gone but its task is not, so the console is still published.
    int32_t const held_rc = kconsole_raw("[drvdeath] kernel console AFTER death, window HELD "
                                         "(must NOT reach the wire)\n");
    // Its second thread ends the driver's task while the entry thread still holds the
    // registers: the reclaim lands at that thread's exit.
    *kickos::apps::memory<uint32_t volatile>("/shm/release") = 1u;
#endif

    if (not wait_driver_death(events))
    {
        exit(2);
    }
    if (kos_send(KOS_CAP_STDOUT, "x", 1, KOS_NEVER) != -KOS_EBADF)
    {
        exit(1);
    }

    char const AFTER_PRINT[] = "[drvdeath] stdout AFTER death\n";
    kickos::WriteResult const after_print = kickos::stdout_write(AFTER_PRINT, length(AFTER_PRINT));
    char const AFTER_RAW[] = "[drvdeath] kernel console AFTER death\n";
    int32_t const after_rc = kconsole_raw(AFTER_RAW);
    if (before_rc != -KOS_EBUSY)
    {
        exit(15);
    }
    if (after_print.error != 0 or after_print.sent != length(AFTER_PRINT))
    {
        exit(16);
    }
    if (after_rc != static_cast<int32_t>(length(AFTER_RAW)))
    {
        exit(17);
    }

#if DRVDEATH_HELD
    if (nowait_rc != -KOS_EAGAIN or tried.sent != 0u or tried.error != -KOS_EAGAIN)
    {
        exit(10);
    }
    if (parked_rc != -KOS_ETIMEDOUT)
    {
        exit(11);
    }
    if (writer.join_for(WRITER_DONE) != 0)
    {
        exit(12);
    }
    if (g_blocked.error != 0 or g_blocked.sent != length(BLOCKED_LINE))
    {
        exit(18);
    }
    if (faulted_rc != 0)
    {
        exit(13);
    }
    if (held_rc != -KOS_EBUSY)
    {
        exit(19);
    }
    if (child_kill_rc != 0)
    {
        exit(3);
    }
    if (g_spin_rc[0] != 0 or g_spin_rc[1] != 0 or g_spin_rc[2] != -KOS_EBADF)
    {
        exit(14);
    }
    if (child_twice_rc != -KOS_EBADF)
    {
        exit(4);
    }
    if (bad_handle_rc != -KOS_EBADF or big_handle_rc != -KOS_EBADF)
    {
        exit(5);
    }
    if (grandchild_kill_rc != 0)
    {
        exit(6);
    }
    if (g_root_kill_rc != -KOS_EPERM)
    {
        exit(8);
    }
#else
    // An ordinary task prints on the console the kernel took back, then faults.
    if (run_faulter(true) != 0)
    {
        exit(13);
    }
#endif
    exit(0);
}
