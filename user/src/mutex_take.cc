// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The take behind std::mutex (gthr.cc) and kos::Mutex.

#include <kickos/sys.h>

extern "C" int kickos_mutex_take(kos_mutex_t* m, int64_t ns, uint32_t kind)
{
    int rc = 0;
    if (kind == KOS_LIMIT_REALTIME)
    {
        kos_realtime_t const until = {ns};
        rc = kos_mutex_lock_realtime(m, until);
    }
    else
    {
        kos_monotonic_t const until = {ns};
        rc = kos_mutex_lock(m, until);
    }
    while (rc == -KOS_ECANCELED)
    {
        rc = kickos_mutex_lock_entry(m, kos_limit_word(ns), kind);
    }
    if (rc == -KOS_EOWNERDEAD)
    {
        (void)kickos_mutex_unlock_dead(m);
    }
    return rc;
}
