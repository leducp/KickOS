// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// ownout_writer <0 or 1>: a program that prints, as any does, whatever its standard output is.

#include <kickos/apps/given.h>
#include <kickos/kos.h>
#include <kickos/sys.h>

#include "ownout.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <chrono>
#include <iostream>

int main(int, char** argv)
{
    auto const shared = kickos::apps::memory<ownout::Shared>("/shm/ownout");
    ownout::Record& mine = shared->writer[argv[1][0] - '0'];

    printf("writer-%s: printf\n", argv[1]);
    fflush(stdout);
    std::cout << "writer-" << argv[1] << ": cout" << std::endl;
    kos_print("writer-x: kos_print\n");
    mine.flushed = kos_console_flush(kos::after(std::chrono::seconds{5}));
    __atomic_store_n(&mine.wrote, 1u, __ATOMIC_RELEASE);

    while (__atomic_load_n(&shared->go, __ATOMIC_ACQUIRE) == 0u)
    {
        kos::sleep_for(std::chrono::milliseconds{2});
    }
    char const LATE[] = "writer-x: late\n";
    errno = 0;
    mine.late = static_cast<int32_t>(write(1, LATE, strlen(LATE)));
    mine.error = errno;
    __atomic_store_n(&mine.ended, 1u, __ATOMIC_RELEASE);
    return 0;
}
