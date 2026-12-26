// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include <kickos/sys/task_enter.h>

#include <kickos/sys.h>
#include <kickos/sys/init.h>
#include <kickos/sys/table.h>

extern "C" kos_table_task const* kickos_task_enter(kos_task_args* a)
{
#if not KICKOS_HAVE_ASPACE
    kickos_image_crt0();
#endif
    kickos_image_start_once();
    kickos_self_enter(a->decl);
    uintptr_t const base = reinterpret_cast<uintptr_t>(a->argv);
    for (uintptr_t i = 0; i < a->argc; i++)
    {
        a->argv[i] = reinterpret_cast<char*>(base + reinterpret_cast<uintptr_t>(a->argv[i]));
    }
    a->argv[a->argc] = nullptr;
    auto const tasks = reinterpret_cast<kos_table_task const*>(kickos_table + 1);
    if (tasks[a->decl].driver != KOS_TABLE_NONE)
    {
        kickos_driver_task(&tasks[a->decl], a->block);
    }
    kickos_driver_hosted(a);
    return &tasks[a->decl];
}

extern "C" void kickos_task_entry(void* args)
{
    auto const a = static_cast<kos_task_args*>(args);
    kickos_task_enter(a);
    kos_exit(1);
}
