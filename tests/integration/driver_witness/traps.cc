// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// traps <path>: a driver that serves five requests per instance, then has a second thread of its own
// trap, which ends its task.

#include <kickos/kos.h>
#include <kickos/sys/trap.h>

#include "serve.h"

namespace
{
    constexpr uint8_t WORKER_PRIO = 10;

    kos_sem_t g_served = KOS_SEM_INIT(0);
    kos_sem_t g_never = KOS_SEM_INIT(0);

    void worker(void*)
    {
        kos_sem_wait(&g_served, KOS_NEVER);
        KOS_TRAP_ILLEGAL();
    }
}

int main(int, char** argv)
{
    auto const thread = kos::thread::create(worker, nullptr, "worker", WORKER_PRIO);
    if (not thread.valid())
    {
        return -thread.error();
    }
    int const rc = driver_witness::serve(kos_grant_endpoint(argv[1]));
    if (rc != 0)
    {
        return rc;
    }
    kos_sem_post(&g_served);
    kos_sem_wait(&g_never, KOS_NEVER);
    return 0;
}
