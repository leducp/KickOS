// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What the library gives KOS_SYS_TASK_CREATE, for the cases that call the kernel's half alone.

#ifndef KICKOS_TESTS_UNIT_SYSDISPATCH_CREATE_ARGS_H
#define KICKOS_TESTS_UNIT_SYSDISPATCH_CREATE_ARGS_H

#include <kickos/image.h>
#include <kickos/irqlock.h>
#include <kickos/task.h>
#include <kickos/thread.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>

#include <stdint.h>
#include <string.h>

namespace kickos
{
    namespace testfix
    {
        // The number of the declaration named `instance`, one past the last where none is.
        inline uint32_t decl_named(char const* instance)
        {
            uint32_t i = 0;
            while (i < image_decl_count() and strcmp(image_decl_name(image_decl(i)), instance) != 0)
            {
                i++;
            }
            return i;
        }

        // The declarations a create under way names, by bit: one made in its window takes another.
        inline uint32_t g_in_flight = 0;

        // The first declaration nothing is in the way of, else the first one still dying, else 0.
        inline uint32_t free_decl()
        {
            IrqLock lock;
            uint32_t retry = 0;
            for (uint32_t i = 0; i < image_decl_count(); i++)
            {
                int const state = task_decl_state(i);
                if (state == 0 and (g_in_flight & (1u << i)) == 0u)
                {
                    return i;
                }
                if (state == -KOS_EAGAIN)
                {
                    retry = i;
                }
            }
            return retry;
        }

        // `argv` into `words` as argument bytes: their count and size in one word.
        inline uint32_t pack_argv(char const* const* argv, uintptr_t* words)
        {
            uint32_t argc = 0;
            while (argv[argc] != nullptr)
            {
                argc++;
            }
            size_t at = (argc + 1u) * sizeof(uintptr_t);
            for (uint32_t i = 0; i < argc; i++)
            {
                strcpy(reinterpret_cast<char*>(words) + at, argv[i]);
                words[i] = at;
                at = at + strlen(argv[i]) + 1u;
            }
            words[argc] = 0;
            return kos_task_args_pack(argc, static_cast<uint32_t>(at));
        }
    }
}

#endif
