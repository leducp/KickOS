// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What the next kickos_arch_mpu_commit of a backend with a pended switch programs
// (arch_mpu_stash.cc). Read in place by the commit: a call would cost rv32imac's msip switch path a
// frame its red zone does not reserve.

#ifndef KICKOS_ARCH_COMMON_MPU_STASH_H
#define KICKOS_ARCH_COMMON_MPU_STASH_H

#include <kickos/arch/arch.h>

#if KICKOS_HAVE_MPU
struct arch_mpu_stash
{
    struct arch_mpu_encoded const* image; // null until the first apply
    struct arch_mpu_slot const* stack;
};

extern "C" struct arch_mpu_stash g_mpu_stash;
#endif

#endif
