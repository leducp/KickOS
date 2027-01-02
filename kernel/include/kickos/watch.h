// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The one call that ties an event source to a notification (kos_watch, <kickos/sys.h>). Each kind
// keeps its storage and lifetime in its source's own file: the TASK watch in a capability of the
// caller's task (task_watch.cc), the IRQ watch in its IrqBinding (irq.cc), the NODE watch in the
// notification it raises (notify.cc).

#ifndef KICKOS_WATCH_H
#define KICKOS_WATCH_H

#include <stddef.h>
#include <stdint.h>

namespace kickos
{
    struct Thread; // kickos/thread.h

    // kos_watch for `c`: 0, or the first refusal in the order <kickos/sys.h> lists. A TASK watch's
    // handle goes to *out_cap, which no other kind touches.
    int watch_call(Thread* c, uint32_t spec, uintptr_t source, uint32_t notify_cap,
                   uint32_t* out_cap);
}

#endif
