// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The header of every image a host gate's threads run: no libc state and no thread_local, so a
// pool thread's carve is the kernel's cell alone.

#include <kickos/config/system.h> // KICKOS_STACK_ALIGN
#include <kickos/image.h>
#include <kickos/sys/init.h>

#include <stddef.h>
#include <stdint.h>

namespace kickos
{
    kos_image_header const& image_record(size_t)
    {
        static kos_image_header const h = []
        {
            constexpr size_t CELL = KICKOS_REENT_CELL_WORDS * sizeof(void*);
            kos_image_header r{};
            r.reent_carve = (CELL + KICKOS_STACK_ALIGN - 1u) / KICKOS_STACK_ALIGN * KICKOS_STACK_ALIGN;
#if KICKOS_HAVE_ASPACE
            // aspace_task_start reads it for every unprivileged thread.
            r.task_start = reinterpret_cast<uintptr_t>(kickos_task_start);
#endif
            return r;
        }();
        return h;
    }
}
