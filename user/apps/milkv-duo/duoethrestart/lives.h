// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What the lives of the driver leave each other and main, in /shm/lives.

#ifndef KICKOS_USER_APPS_MILKV_DUO_DUOETHRESTART_LIVES_H
#define KICKOS_USER_APPS_MILKV_DUO_DUOETHRESTART_LIVES_H

#include <stdint.h>

namespace kickos::apps
{
    constexpr uint32_t LIVES = 11u; // `restart` in system.yaml, and the first

    struct Lives
    {
        uint32_t whole;         // lives that moved their frames and crashed
        uint32_t busy;          // those whose frames the controller was still sending as the next life came
        int64_t crashed_ns;     // when the last one did
        int64_t back_ns[LIVES]; // from there to the first frame of the next
    };
}

#endif
