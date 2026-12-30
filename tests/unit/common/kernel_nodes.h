// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Several kernels in one test program, as the nodes of an AMP image that shares one copy of it: each
// is the kernel of a core, and the test says which core its thread runs on. One TU of a test program
// includes it.

#ifndef KICKOS_TESTS_UNIT_COMMON_KERNEL_NODES_H
#define KICKOS_TESTS_UNIT_COMMON_KERNEL_NODES_H

#include <kickos/arch/arch.h>

#include <stdint.h>

namespace kickos
{
    namespace detail
    {
        inline thread_local unsigned g_running_core = 0;
    }

    // Goes on as core `i`, and hands back the one it was.
    inline unsigned instance_select(unsigned i)
    {
        unsigned const prev = detail::g_running_core;
        detail::g_running_core = i;
        return prev;
    }
}

extern "C" uint32_t arch_cpu_id(void)
{
    return kickos::detail::g_running_core;
}

#endif
