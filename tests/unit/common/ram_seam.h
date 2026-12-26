// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What kernel/mem/ramown.cc asks of a task, for a gate whose tasks are fakes of its own: each
// fake's chain of RAM owner records, per instance, and an admission that takes every block, the
// budget being the task module's and not the table's. No fake is a declaration's, so each takes its
// blocks from the arena as root does. Included by one translation unit of the gate.

#ifndef KICKOS_TESTS_UNIT_COMMON_RAM_SEAM_H
#define KICKOS_TESTS_UNIT_COMMON_RAM_SEAM_H

#include <kickos/budget.h>
#include <kickos/image.h>
#include <kickos/instance_local.h>
#include <kickos/ramown.h>
#include <kickos/task.h>

#include <stdint.h>

namespace kickos
{
    uint16_t* task_ram_head(Task const* t)
    {
        constexpr int FAKES = 8;
        static Task const* seen[FAKES] = {};
        static uint16_t heads[KICKOS_MAX_INSTANCES][FAKES] = {};
        for (int i = 0; t != nullptr and i < FAKES; i++)
        {
            if (seen[i] == nullptr)
            {
                seen[i] = t;
            }
            if (seen[i] == t)
            {
                return &heads[kickos_instance_index()][i];
            }
        }
        return nullptr;
    }

    bool task_admit(Task const*, BudgetKind, uint32_t)
    {
        return true;
    }

    uint32_t task_budget(Task const*, BudgetKind)
    {
        return 0;
    }

    int task_decl_of(Task const*)
    {
        return -1;
    }

    Task* task_decl_record(size_t)
    {
        return nullptr;
    }

    uintptr_t* task_ram_base(Task const*)
    {
        return nullptr;
    }

    size_t image_decl_count()
    {
        return 0;
    }

    // The block a system call hands out: allocated, cleared by its caller, then opened.
    inline void* ram_owner_take(Task const* owner, size_t size)
    {
        void* const p = ram_owner_alloc(owner, size);
        if (p != nullptr)
        {
            ram_owner_open(owner, p);
        }
        return p;
    }
}

extern "C" void* arch_ram_carve(size_t, size_t)
{
    return nullptr;
}

#endif
