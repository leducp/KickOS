// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The PSCI call and the conduit it goes through (PSCI, DEN0022E 5.2; SMC Calling Convention,
// DEN0028F 2.5.3 and 2.7).

#ifndef KICKOS_ARCH_ARM64_COMMON_PSCI_H
#define KICKOS_ARCH_ARM64_COMMON_PSCI_H

#include <stdint.h>

#include <kickos/psci_conduit.h>

#include "a53.h"

namespace kickos::arm64
{
    // DEN0022E 5.2.2.
    constexpr long PSCI_NOT_SUPPORTED = -1;

    // None if the system has no PSCI, or the kernel was entered at EL3 (no firmware above it).
    // A kernel dropped from EL2 left nothing above it to take an HVC, so it calls EL3. Entered
    // at EL1, it uses the stated conduit.
    constexpr unsigned psci_conduit_of(unsigned stated, unsigned entry_el)
    {
        if (stated == KICKOS_PSCI_NONE or entry_el == 3)
        {
            return KICKOS_PSCI_NONE;
        }
        if (entry_el == 2)
        {
            return KICKOS_PSCI_SMC;
        }
        return stated;
    }
    static_assert(psci_conduit_of(KICKOS_PSCI_NONE, 1) == KICKOS_PSCI_NONE
                      and psci_conduit_of(KICKOS_PSCI_NONE, 2) == KICKOS_PSCI_NONE
                      and psci_conduit_of(KICKOS_PSCI_HVC, 1) == KICKOS_PSCI_HVC
                      and psci_conduit_of(KICKOS_PSCI_HVC, 2) == KICKOS_PSCI_SMC
                      and psci_conduit_of(KICKOS_PSCI_HVC, 3) == KICKOS_PSCI_NONE
                      and psci_conduit_of(KICKOS_PSCI_SMC, 1) == KICKOS_PSCI_SMC
                      and psci_conduit_of(KICKOS_PSCI_SMC, 2) == KICKOS_PSCI_SMC
                      and psci_conduit_of(KICKOS_PSCI_SMC, 3) == KICKOS_PSCI_NONE,
                  "none first, none at EL3, then SMC after an entry at EL2, then the stated conduit");

    // Function id in x0, arguments in x1..x3, result in x0, immediate 0 (DEN0022E 5.2.1).
    // x4..x17 are unpredictable on return from SMCCC v1.0 (DEN0028F 2.7).
    inline long psci_call(uint32_t fn, uint64_t a1, uint64_t a2, uint64_t a3)
    {
        unsigned const conduit = psci_conduit_of(kickos_psci_el1, kickos_arm64_entry_el);
        if (conduit == KICKOS_PSCI_NONE)
        {
            return PSCI_NOT_SUPPORTED;
        }
        register uint64_t x0 __asm("x0") = fn;
        register uint64_t x1 __asm("x1") = a1;
        register uint64_t x2 __asm("x2") = a2;
        register uint64_t x3 __asm("x3") = a3;
        if (conduit == KICKOS_PSCI_SMC)
        {
            __asm volatile("smc #0"
                           : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3)
                           :
                           : "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13",
                             "x14", "x15", "x16", "x17", "memory");
        }
        else
        {
            __asm volatile("hvc #0"
                           : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3)
                           :
                           : "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13",
                             "x14", "x15", "x16", "x17", "memory");
        }
        return static_cast<long>(x0);
    }
}

#endif
