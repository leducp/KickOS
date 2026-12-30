// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The x86-64 FS base, where a C library keeps its thread's own state. No call into the PC's C
// library here, whose errno is there. Apart from sim.cc so that a host test runs both ways.

#ifndef KICKOS_ARCH_SIM_SIM_FS_BASE_H
#define KICKOS_ARCH_SIM_SIM_FS_BASE_H

#include <asm/hwcap2.h>
#include <asm/prctl.h>
#include <sys/auxv.h>
#include <sys/syscall.h>

#include <stdint.h>

namespace kickos
{
    namespace sim
    {
        // Whether the CPU and Linux let a process read and write its FS base itself.
        inline bool fs_base_instructions()
        {
            return (getauxval(AT_HWCAP2) & HWCAP2_FSGSBASE) != 0;
        }

        inline uintptr_t fs_base_get(bool instructions)
        {
            uintptr_t base = 0;
            if (instructions)
            {
                __asm__ volatile("rdfsbase %0" : "=r"(base));
                return base;
            }
            long rc = SYS_arch_prctl;
            __asm__ volatile("syscall"
                             : "+a"(rc)
                             : "D"(static_cast<long>(ARCH_GET_FS)), "S"(&base)
                             : "rcx", "r11", "memory");
            return base;
        }

        // "memory": what the compiler reads at the FS base after it is another thread's.
        inline void fs_base_set(bool instructions, uintptr_t base)
        {
            if (instructions)
            {
                __asm__ volatile("wrfsbase %0" : : "r"(base) : "memory");
                return;
            }
            long rc = SYS_arch_prctl;
            __asm__ volatile("syscall"
                             : "+a"(rc)
                             : "D"(static_cast<long>(ARCH_SET_FS)), "S"(base)
                             : "rcx", "r11", "memory");
        }
    }
}

#endif
