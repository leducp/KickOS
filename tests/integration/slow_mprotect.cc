// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Preloaded into a simulator: each mprotect() takes as long as on a slow virtual machine.

#include <stddef.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

namespace
{
    constexpr long SLOW_NS = 20000; // the slice of libcrace's threads

    long now_ns()
    {
        struct timespec t = {};
        clock_gettime(CLOCK_MONOTONIC, &t);
        return t.tv_sec * 1000000000L + t.tv_nsec;
    }
}

extern "C" [[gnu::visibility("default")]] int mprotect(void* address, size_t size, int prot) noexcept
{
    long const end = now_ns() + SLOW_NS;
    while (now_ns() < end)
    {
    }
    return static_cast<int>(syscall(SYS_mprotect, address, size, prot));
}
