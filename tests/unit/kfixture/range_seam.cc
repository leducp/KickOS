// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The reset of a task's range for a posture that links no kernel/mem/ramown.cc: the record is left
// charged for no block. Weak, so a posture linking the real one takes it.

#include <kickos/ramown.h>
#include <kickos/task.h>

#if not KICKOS_HAVE_ASPACE
namespace kickos
{
    __attribute__((weak)) void ram_range_reset(Task const* owner)
    {
        *task_ram_head(owner) = 0;
    }
}
#endif
