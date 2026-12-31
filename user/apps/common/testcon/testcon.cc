// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// testcon <path> <lines> [hold]: the sim's console over host fd 1, which ends once it wrote <lines> lines,
// or before its first receive for 0. Its bytes never go through the kernel console, so a line on the wire
// says which of the two carried it. With `hold` it gives its endpoint up after the last line and lives on
// until /shm/release is set. A second thread then ends the task, whose entry thread, below every other
// thread, still holds the console's registers.

#include <kickos/apps/given.h>
#include <kickos/config/priorities.h> // KICKOS_PRIO_MIN
#include <kickos/kos.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include "testcon.h"

#include <stdint.h>
#include <stdlib.h>

namespace
{
    using testcon::say;

    constexpr std::chrono::milliseconds STEP{1};
    constexpr uint8_t ABOVE_ENTRY = 12;

    kos_sem_t g_released = KOS_SEM_INIT(0);
    kos_sem_t g_never = KOS_SEM_INIT(0);

    void end_task(void*)
    {
        kos_sem_wait(&g_released, KOS_NEVER);
        say("[testcon] released, ending its task\n");
        exit(0);
    }

    int hold(kos_cap_t endpoint)
    {
        auto const t = kos::thread::create(end_task, nullptr, "end", ABOVE_ENTRY);
        if (not t.valid())
        {
            return -t.error();
        }
        kos_handle_close(endpoint);
        say("[testcon] the entry thread holds the console registers\n");
        (void)kos_thread_set_priority(kos_thread_self(), KICKOS_PRIO_MIN);
        auto const release = kickos::apps::memory<uint32_t volatile>("/shm/release");
        while (*release == 0u)
        {
            kos::sleep_for(STEP);
        }
        kos_sem_post(&g_released);
        kos_sem_wait(&g_never, KOS_NEVER);
        say("[testcon] the entry thread ran past the end of its task\n");
        return 0;
    }
}

int main(int argc, char** argv)
{
    if (argc < 3)
    {
        return KOS_EINVAL;
    }
    kos::print("[testcon] a print of the console's own task (must NOT reach the wire)\n");
    char const raw[] = "[testcon] a raw kernel write past the publish (must NOT reach the wire)\n";
    (void)KICKOS_KCONSOLE_MEASURED(ANSWER, raw, sizeof(raw) - 1u);
    uint32_t const lines = static_cast<uint32_t>(strtoul(argv[2], nullptr, 10));
    if (lines == 0u)
    {
        say("[testcon] ending before its first receive\n");
        return 1;
    }
    say("[testcon] up\n");
    kos_cap_t const endpoint = kickos::apps::served(argv[1]);
    if (testcon::serve(endpoint, lines) < 0)
    {
        return 2;
    }
    say("[testcon] served its last line\n");
    if (argc > 3)
    {
        return hold(endpoint);
    }
    return 0;
}
