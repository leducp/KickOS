// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Emit the architecture IDs for comparison with kicktrace.py.

#include <kickos/trace/record.h>

#include <cstdio>

using namespace kickos::trace;

int main()
{
    ArchId const archs[] = {
        ARCH_SIM, ARCH_ARMV7M, ARCH_ARMV6M, ARCH_XTENSA, ARCH_RX, ARCH_RISCV,
    };
    for (ArchId a : archs)
    {
        printf("arch %d\n", static_cast<int>(a));
    }
    return 0;
}
