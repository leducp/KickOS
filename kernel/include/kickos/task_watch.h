// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The TASK watch (kos_watch, <kickos/sys.h>): a CAP_WATCH entry of the arming task's table, holding
// a counted reference on the notification it raises. From its arming to its close it is on the
// watched task's list (Task::watches), doubly linked through the entries' obj_gen words. The end of
// the watched record closes it too.

#ifndef KICKOS_TASK_WATCH_H
#define KICKOS_TASK_WATCH_H

#include <stdint.h>

#include <kickos/held.h>

namespace kickos
{
    struct CapEntry; // kickos/cap.h
    struct Task;     // kickos/task.h
    struct Thread;   // kickos/thread.h

    // Arms a watch of `t` raising bit `bit` of notification `notify_obj` at each of `events`
    // (KOS_TASK_READY, DEAD, ENDED), at once for one already reported, in the table of `c`'s task: 0
    // with the capability handle in *out_cap, or -KOS_EOVERFLOW (the notification's reference count)
    // or -KOS_EMFILE (the table). Caller holds IrqLock, and the watcher it wakes may run here.
    int task_watch_arm(Thread* c, Task* t, int notify_obj, uint32_t bit, uint32_t events,
                       uint32_t* out_cap, Held held);

    // `e`, a CAP_WATCH being closed or swept, leaves its task's list. O(1) but for the recompute of
    // that task's threads where it is ending. Caller holds IrqLock.
    void task_watch_close(CapEntry& e, Held held);

    // `t`'s record goes: every watch of it is closed, its slot emptied. O(the watches of `t`).
    // Caller holds IrqLock.
    void task_watch_close_all(Task* t, Held held);

    // Raises each watch of `t` that asks for any of `events`, just reported. No switch: the highest
    // thread readied, or null, for the caller to reschedule for. O(the watches of `t`). Caller holds
    // IrqLock.
    [[nodiscard]] Thread* task_watch_raise(Task const* t, uint32_t events, Held held);

    // Marks the notification of each watch of `t`'s death (notify_lend_mark): whether there was
    // one. O(the watches of `t`). Caller holds IrqLock.
    bool task_watch_mark(Task const* t);

    // The highest priority of a thread parked on a bit a watch of `t`'s death raises, 0 where none
    // is or that death is not to come. O(the watches of `t`). Caller holds IrqLock.
    uint8_t task_watch_lend(Task const* t);

    // Owes a recompute (task_watch_lend_owe) to every ending task a watch of whose death raises
    // into notification `notify_obj`: whether there was one. O(the task pool + the watches of the
    // ending ones). Caller holds IrqLock.
    bool task_watch_owe_into(int notify_obj);
}

#endif
