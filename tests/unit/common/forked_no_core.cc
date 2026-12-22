// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A child forked without an exec, a death test's among them, dumps no core: a piped core
// handler spends about a second on each. The test process itself still dumps.

#include <pthread.h>
#include <sys/prctl.h>

namespace
{
    void no_core_in_child()
    {
        prctl(PR_SET_DUMPABLE, 0);
    }

    __attribute__((constructor)) void register_no_core_in_child()
    {
        pthread_atfork(nullptr, nullptr, no_core_in_child);
    }
}
