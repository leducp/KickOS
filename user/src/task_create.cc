// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A task by its program's name: the table gives the number the kernel starts, and argv goes to it
// as bytes.

#include <kickos/arch/arch.h>
#include <kickos/board_config.h> // KICKOS_ARGV_MAX, KICKOS_MAX_ARGC
#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/table.h>

#include <string.h>

namespace
{
    // strcmp's word-at-a-time loop costs an image ten times this one.
    bool same(char const* a, char const* b)
    {
        while (*a == *b)
        {
            if (*a == '\0')
            {
                return true;
            }
            a++;
            b++;
        }
        return false;
    }

    // The first declared task from `from` on that runs `program`, and is named `instance` where one
    // is, or -KOS_ENOENT. A driver hosted in another task has a record and no declaration.
    int find_from(int from, char const* program, char const* instance)
    {
        kos_table_task const* const tasks = reinterpret_cast<kos_table_task const*>(kickos_table + 1);
        char const* const strings = kos_table_strings(kickos_table);
        for (int i = from; i < kickos_table->task_count; i++)
        {
            if ((tasks[i].flags & KOS_TABLE_TASK_HOSTED) == 0u
                and same(strings + tasks[i].program, program)
                and (instance == nullptr or same(strings + tasks[i].name, instance)))
            {
                return i;
            }
        }
        return -KOS_ENOENT;
    }

    bool usable(void const* p, size_t alignment)
    {
        return p != nullptr and reinterpret_cast<uintptr_t>(p) % alignment == 0u;
    }

    // An argv measured: its strings, and the bytes KOS_SYS_TASK_CREATE takes for them.
    struct Args
    {
        char const* const* argv;
        uint32_t argc;
        uint32_t size;
    };

    // `words` holds a.size bytes. A string another thread lengthened since it was measured ends the
    // copy there.
    __attribute__((noinline)) int create_with(uintptr_t* words, int decl, Args const& a,
                                              kos_task_params const* params, kos_task_t* out)
    {
        char* const bytes = reinterpret_cast<char*>(words);
        size_t at = (a.argc + 1u) * sizeof(uintptr_t);
        for (uint32_t i = 0; i < a.argc; i++)
        {
            char const* s = a.argv[i];
            words[i] = at;
            char c = '\0';
            do
            {
                if (at == a.size)
                {
                    return -KOS_EINVAL;
                }
                c = *s;
                bytes[at] = c;
                s++;
                at++;
            } while (c != '\0');
        }
        words[a.argc] = 0;
        return static_cast<int>(arch_syscall(
            KOS_SYS_TASK_CREATE, static_cast<uintptr_t>(decl), reinterpret_cast<uintptr_t>(params),
            reinterpret_cast<uintptr_t>(out), reinterpret_cast<uintptr_t>(words),
            kos_task_args_pack(a.argc, static_cast<uint32_t>(at))));
    }

    // Two buffers, each on a frame of its own: a creator that passes no argv, the init among them,
    // pays for its instance's name and not for the longest argv.
    constexpr size_t SHORT_ARGS = 64;
    constexpr size_t LONGEST_ARGS = (KICKOS_MAX_ARGC + 1u) * sizeof(uintptr_t) + KICKOS_ARGV_MAX;

    template <size_t BYTES>
    __attribute__((noinline)) int create_from(int decl, Args const& a, kos_task_params const* params,
                                              kos_task_t* out)
    {
        uintptr_t words[(BYTES + sizeof(uintptr_t) - 1u) / sizeof(uintptr_t)];
        return create_with(words, decl, a, params, out);
    }

    int create(int decl, char const* const* argv, kos_task_params const* params, kos_task_t* out)
    {
        Args a = {argv, 0, sizeof(uintptr_t)};
        size_t bytes = 0;
        while (argv[a.argc] != nullptr)
        {
            bytes = bytes + strlen(argv[a.argc]) + 1u;
            a.argc++;
            if (a.argc > KICKOS_MAX_ARGC or bytes > KICKOS_ARGV_MAX)
            {
                return -KOS_EINVAL;
            }
        }
        a.size = static_cast<uint32_t>((a.argc + 1u) * sizeof(uintptr_t) + bytes);
        if (a.size <= SHORT_ARGS)
        {
            return create_from<SHORT_ARGS>(decl, a, params, out);
        }
        return create_from<LONGEST_ARGS>(decl, a, params, out);
    }

    // The declared argv of `decl`, which the table holds as the kernel takes it.
    int create_declared(int decl, uint32_t at, kos_task_params const* params, kos_task_t* out)
    {
        kos_table_args const* const a =
            reinterpret_cast<kos_table_args const*>(reinterpret_cast<uintptr_t>(kickos_table) + at);
        return static_cast<int>(arch_syscall(
            KOS_SYS_TASK_CREATE, static_cast<uintptr_t>(decl), reinterpret_cast<uintptr_t>(params),
            reinterpret_cast<uintptr_t>(out), reinterpret_cast<uintptr_t>(a->argv), a->lens));
    }

    // Whether instance `decl` is what refused: live, dying, started for good or not this caller's.
    // The same codes also answer the parameters, a budget and a pool. The watch for an instance to
    // come free tells them apart ahead of missing its notification.
    bool taken(int decl)
    {
        kos_cap_t watch = KOS_CAP_NONE;
        return kos_watch(KOS_WATCH_INSTANCE, KOS_INSTANCE_STARTABLE, static_cast<uintptr_t>(decl),
                         KOS_CAP_NONE, &watch) != -KOS_EALREADY;
    }

    int create_named(char const* program, kos_task_params const* params, kos_task_t* out)
    {
        if (program == nullptr or not usable(params, alignof(kos_task_params)))
        {
            return -KOS_EINVAL;
        }
        kos_table_task const* const tasks = reinterpret_cast<kos_table_task const*>(kickos_table + 1);
        char const* const strings = kos_table_strings(kickos_table);
        int refused = -KOS_ENOENT;
        int i = find_from(0, program, params->instance);
        while (i >= 0)
        {
            int rc = 0;
            if (params->argv != nullptr)
            {
                rc = create(i, params->argv, params, out);
            }
            else if (tasks[i].args != 0u)
            {
                rc = create_declared(i, tasks[i].args, params, out);
            }
            else
            {
                char const* const own[] = {strings + tasks[i].name, nullptr};
                rc = create(i, own, params, out);
            }
            if (rc == 0 or params->instance != nullptr
                or (rc != -KOS_EAGAIN and rc != -KOS_EBUSY and rc != -KOS_EPERM) or not taken(i))
            {
                return rc;
            }
            // A retry first, then why one that is not live was refused, then that all are live.
            if (refused == -KOS_ENOENT or refused == -KOS_EBUSY or rc == -KOS_EAGAIN)
            {
                refused = rc;
            }
            i = find_from(i + 1, program, nullptr);
        }
        return refused;
    }
}

int kos_instance_find(char const* program, char const* instance)
{
    return find_from(0, program, instance);
}

int kos_task_create(char const* program, struct kos_task_params const* params, kos_task_t* out_task)
{
    if (usable(out_task, alignof(kos_task_t)))
    {
        *out_task = KOS_TASK_NONE;
    }
    int const rc = create_named(program, params, out_task);
    if (rc != 0)
    {
        // A creator left with standard output on an endpoint it holds waits on its own next line.
        // Refused and harmless where this thread handed no console over.
        (void)kos_console_publish(KOS_CAP_NONE);
    }
    return rc;
}
