// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The entry thread of a task kos_task_create started, its argument struct kos_task_args.

#ifndef KICKOS_SYS_TASK_ENTER_H
#define KICKOS_SYS_TASK_ENTER_H

#include <kickos/sys/abi.h> // kos_task_args
#include <kickos/sys/table.h>

// Records the declaration index `decl` as the one kos_self answers for this image.
extern "C" void kickos_self_enter(uintptr_t decl) __attribute__((visibility("hidden")));

// The image's start for the declaration of `args`, its argv seated, and that declaration's table record.
extern "C" kos_table_task const* kickos_task_enter(kos_task_args* args)
    __attribute__((visibility("hidden")));

// The entry thread of a program's task, the decl_start of its image: runs its start as
// kickos_task_enter, then kickos_program_run.
extern "C" [[noreturn]] void kickos_program_entry(void* args) __attribute__((visibility("hidden")));

// Runs the program's main, `t`'s entry, with the argv of `args`, an empty one included, and passes
// its return to exit().
extern "C" [[noreturn]] void kickos_program_run(kos_table_task const* t, kos_task_args* args)
    __attribute__((visibility("hidden")));

#endif
