// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The one call that ties an event source to a notification (kos_watch, <kickos/sys.h>). Each kind
// keeps its storage, lifetime and authority in its source's own file: the TASK watch in Task
// (task.cc), the IRQ watch in its IrqBinding (irq.cc), the INSTANCE watch in a capability of the
// caller's task (start_watch.cc), its authority a create's (syscall_thread.cc); the NODE watch in the notification
// it raises (notify.cc).

#ifndef KICKOS_WATCH_H
#define KICKOS_WATCH_H

#include <stddef.h>
#include <stdint.h>

namespace kickos
{
    struct Thread; // kickos/thread.h

    // kos_watch for `c`: 0, or the first refusal in the order <kickos/sys.h> lists. An INSTANCE
    // watch's handle goes to *out_cap, which no other kind touches.
    int watch_call(Thread* c, uint32_t spec, uintptr_t source, uint32_t notify_cap,
                   uint32_t* out_cap);

    // Whether `c` may watch declaration `decl`, admitted exactly as a create of it is: 0, or
    // -KOS_EPERM (no KOS_AUTH_TASKS), -KOS_ENOENT (no such declaration), -KOS_EPERM (the
    // declaration's admission, or one that starts once and has started). Caller holds IrqLock.
    int instance_watch_admit(Thread* c, uint32_t decl);
}

#endif
