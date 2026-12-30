// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Three threads of one priority that never wait, so only the timer takes the CPU from them, in two
// rounds. First each reads and writes its thread_locals alone, while main reads one of each thread's
// through a pointer. Then each uses the C++ and C libraries at once: the heap, a map, printf's
// formatter, errno, and a throw it catches.

#include <kickos/kos.h>
#include <kickos/sys.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <chrono>
#include <map>
#include <stdexcept>
#include <string>

namespace
{
    constexpr unsigned THREADS = 3;
    constexpr uint32_t STACK = 65536;
    constexpr std::chrono::microseconds QUANTUM{500};
    constexpr std::chrono::seconds ROUND{1};
    // Far below what a round of 500 us turns gives, and above what starting the threads does.
    constexpr unsigned LEAST_SWITCHES = 50;

    constexpr unsigned SEED = 0xA5A5A5A5u;
    thread_local volatile unsigned t_id = SEED;
    thread_local volatile unsigned long t_count = 0;
    thread_local std::string t_name = "fresh";

    struct Result
    {
        volatile unsigned* id;
        volatile unsigned long rounds;
        volatile unsigned bad;
    };
    Result g_result[THREADS];
    volatile bool g_stop = false;
    volatile unsigned g_last = THREADS;
    volatile unsigned g_switches = 0;

    void note(unsigned me)
    {
        if (g_last != me)
        {
            g_last = me;
            g_switches = g_switches + 1;
        }
    }

    void locals(void* arg)
    {
        unsigned const me = static_cast<unsigned>(reinterpret_cast<uintptr_t>(arg));
        Result& r = g_result[me];
        unsigned bad = 0;
        if (t_id != SEED or t_count != 0)
        {
            bad++;
        }
        t_id = 100 + me;
        r.id = &t_id;
        while (not g_stop)
        {
            note(me);
            t_count = t_count + 1;
            if (t_id != 100 + me or &t_id != r.id)
            {
                bad++;
            }
        }
        r.rounds = t_count;
        r.bad = bad;
    }

    __attribute__((noinline)) void refuse(int value)
    {
        throw std::runtime_error(std::to_string(value));
    }

    unsigned one_round(unsigned me, int value)
    {
        unsigned bad = 0;
        errno = static_cast<int>(1000 + me);
        std::map<int, std::string> m;
        char const fill = static_cast<char>('a' + me);
        for (int i = 0; i < 8; i++)
        {
            m[i] = std::string(static_cast<size_t>(20 + i * 7), fill);
        }
        for (auto const& [key, text] : m)
        {
            if (text != std::string(static_cast<size_t>(20 + key * 7), fill))
            {
                bad++;
            }
        }
        char line[64];
        snprintf(line, sizeof(line), "%u %.3f %s", me, me + 0.25, t_name.c_str());
        if (std::string(line) != std::to_string(me) + " " + std::to_string(me) + ".250 " + t_name)
        {
            bad++;
        }
        bool caught = false;
        try
        {
            refuse(value);
        }
        catch (std::exception const& e)
        {
            caught = atoi(e.what()) == value;
        }
        if (not caught or errno != static_cast<int>(1000 + me))
        {
            bad++;
        }
        return bad;
    }

    void libraries(void* arg)
    {
        unsigned const me = static_cast<unsigned>(reinterpret_cast<uintptr_t>(arg));
        Result& r = g_result[me];
        unsigned bad = 0;
        if (t_name != "fresh")
        {
            bad++;
        }
        t_name = "thread " + std::to_string(me);
        unsigned long rounds = 0;
        while (not g_stop)
        {
            note(me);
            bad += one_round(me, static_cast<int>(me * 1000 + rounds % 1000));
            rounds++;
        }
        r.rounds = rounds;
        r.bad = bad;
    }

    bool run(char const* name, void (*entry)(void*), void* const (&stacks)[THREADS])
    {
        g_stop = false;
        g_last = THREADS;
        g_switches = 0;
        kos::thread::Handle threads[THREADS];
        for (unsigned i = 0; i < THREADS; i++)
        {
            g_result[i] = {};
            threads[i] = kos::thread::create(entry,
                                             reinterpret_cast<void*>(static_cast<uintptr_t>(i)),
                                             "racer", 1,
                                             {.policy = KOS_POLICY_RR, .quantum = QUANTUM,
                                              .stack = stacks[i], .stack_size = STACK});
            if (not threads[i].valid())
            {
                printf("[preempt] %s: thread %u refused (%d)\n", name, i, threads[i].error());
                return false;
            }
        }
        kos::sleep_for(ROUND);
        bool good = true;
        for (unsigned i = 0; entry == locals and i < THREADS; i++)
        {
            if (g_result[i].id == nullptr)
            {
                printf("[preempt] %s: thread %u never ran\n", name, i);
                good = false;
            }
            else if (*g_result[i].id != 100 + i)
            {
                printf("[preempt] %s: main reads %u in thread %u's\n", name, *g_result[i].id, i);
                good = false;
            }
        }
        g_stop = true;
        for (unsigned i = 0; i < THREADS; i++)
        {
            if (threads[i].join() != 0)
            {
                printf("[preempt] %s: thread %u was not joined\n", name, i);
                good = false;
            }
            if (g_result[i].bad != 0 or g_result[i].rounds == 0)
            {
                printf("[preempt] %s: thread %u, %lu rounds, %u bad\n", name, i, g_result[i].rounds,
                       g_result[i].bad);
                good = false;
            }
        }
        if (g_switches < LEAST_SWITCHES)
        {
            printf("[preempt] %s: only %u switches\n", name, g_switches);
            good = false;
        }
        char const* verdict = "FAIL";
        if (good)
        {
            verdict = "ok";
        }
        printf("[preempt] %s: %s\n", name, verdict);
        return good;
    }
}

int main(int, char**)
{
    // Of main's own, granted to the threads: a thread's pool stack is closed to its siblings.
    void* stacks[THREADS];
    for (void*& stack : stacks)
    {
        stack = kos_ram_alloc(STACK);
        if (stack == nullptr or kos_mem_self_grant(stack, STACK, 0) != 0)
        {
            printf("[preempt] FAIL: no stack\n");
            return 1;
        }
    }
    bool const own = run("thread_local", locals, stacks);
    bool const shared = run("libraries", libraries, stacks);
    if (own and shared)
    {
        printf("[preempt] PASS\n");
        return 0;
    }
    printf("[preempt] FAIL\n");
    return 1;
}
