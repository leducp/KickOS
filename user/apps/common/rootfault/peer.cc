// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// rootfault's child, a program of its own: it writes region A, the window of its create, reports to
// main over the endpoint it was passed, then parks with the window still held.

#include <kickos/kos.h>
#include <kickos/sys.h>

int main(int, char**)
{
    kos_window w = {};
    if (kos_window_get(0, &w) != 0)
    {
        kos::print("[rootfault] ERROR: the child's window is unreadable\n");
        return 1;
    }
    volatile int* const own = reinterpret_cast<volatile int*>(w.base); // region A
    *own = 0x1111;                                                     // granted -> must succeed
    // The marker below is the gate's CONTROL, so it must witness the write's EFFECT
    // and not merely its position in program order: read the cell back first.
    if (*own != 0x1111)
    {
        kos::print("[rootfault] ERROR: the child's own write did not stick\n");
        return 1;
    }
    kos::print("[rootfault] child: wrote my own granted region\n");
    uint8_t const mark = 1;
    (void)kos_send(kos::child_cap(0), &mark, sizeof(mark), KOS_NEVER);
    kos_sem_t hold = KOS_SEM_INIT(0);
    kos_sem_wait(&hold, KOS_NEVER);
    kos::print("[rootfault] ERROR: child unparked\n");
    return 1;
}
