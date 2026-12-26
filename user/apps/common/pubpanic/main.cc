// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Panic/fault reporting on a PUBLISHED console. One source, three images selected by
// KICKOS_PUBPANIC_CASE, since a run observes only one terminal event:
//   1  kos_panic -> kickos::kpanic: the "KERNEL PANIC" banner must reach the wire
//   2  an illegal instruction -> the arch fault reporter: the dump must reach the wire
//   3  main shuts the system down as soon as a task below it ends by a fault, flushing nothing:
//      that task's fault record must reach the wire
//
// Cases 1 and 2 enter kpanic_enter with the console USER_OWNED and the buffered TX ring
// already disarmed by console_tx_deinit, so the banner can only come out over the
// RECLAIMED polled route (kernel/init/console.cc).
//
// Anti-vacuity: the kernel console refuses the raw write below once the console is published, so
// its absence proves the handover happened and the banner did not come out of a kernel-owned
// console.

#include <kickos/kos.h>
#include <kickos/sys.h>

#ifndef KICKOS_PUBPANIC_CASE
#error "KICKOS_PUBPANIC_CASE must be 1, 2 or 3"
#endif

#if KICKOS_PUBPANIC_CASE == 3
namespace
{
    // 0 once the faulter's task has ended, else the step that was refused.
    int faulter_ended()
    {
        kos_cap_t note = KOS_CAP_NONE;
        if (kos_notify_create(&note) != 0 or kos_notify_bind(note) != 0)
        {
            return 1;
        }
        kos_cap_t copy = KOS_CAP_NONE;
        kos_task_params params = {};
        kos_task_t task = KOS_TASK_NONE;
        if (kos_notify_badge(note, 0u, &copy) != 0
            or kos_task_create("pubpanic_fault", &params, &task) != 0)
        {
            return 2;
        }
        if (kos_watch(KOS_WATCH_TASK, KOS_TASK_ENDED, task, copy, nullptr) != 0)
        {
            return 3;
        }
        uint32_t bits = 0;
        if (kos_notify_wait(1u, KOS_NEVER, &bits) != 0)
        {
            return 4;
        }
        return 0;
    }
}
#endif

int main(int, char**)
{
    char const witness[] = "[pubpanic] kernel-console witness (must NOT reach the wire)\n";
    (void)KICKOS_KCONSOLE_MEASURED(ANSWER, witness, sizeof(witness) - 1u);
    // kos_send blocks on the console rendezvous, so the driver thread has run and
    // drained before the terminal event below.
    kos::print("[pubpanic] published route live\n");
#if KICKOS_PUBPANIC_CASE == 1
    kos_panic("[pubpanic] banner after handover");
#elif KICKOS_PUBPANIC_CASE == 3
    (void)kos_shutdown(40 + faulter_ended(), KOS_SHUTDOWN_HALT);
#else
    __builtin_trap(); // x86 ud2 -> SIGILL -> the sim fault reporter
#endif
    kos::print("[pubpanic] ERROR: the terminal path returned\n");
    return 1;
}
