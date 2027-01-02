// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The ARMv7-M critical section, both halves carried inline by IrqLock.

#ifndef KICKOS_ARCH_IRQ_INLINE_H
#define KICKOS_ARCH_IRQ_INLINE_H

// A host unit fixture can carry this arch's include directory (tests/unit/mapfence) while
// answering the seam with a definition of its own, so the bodies appear only for a real
// compile of this ISA; anywhere else the seam stays the out-of-line declaration and the
// fixture's definition is the one that links. The markers precede the arch.h include
// because arch.h declares the halves they do not claim, and a declaration ahead of these
// static bodies does not compile.
#if defined(__arm__)
#define KICKOS_ARCH_IRQ_SAVE_INLINE 1
#define KICKOS_ARCH_IRQ_RESTORE_INLINE 1
#endif

#include <kickos/arch/arch.h> // arch_irq_state_t

#if defined(__arm__)

// BASEPRI_MAX writes only a stronger mask, so a nested lock leaves it alone. Every later
// instruction sees a raised mask with no barrier (DDI0403E.e B5.2.3, DDI0553B.y RXHHC).
static inline __attribute__((always_inline)) arch_irq_state_t arch_irq_save(void)
{
    arch_irq_state_t prev;
    __asm volatile("mrs %0, basepri" : "=r"(prev));
    __asm volatile("msr basepri_max, %0" ::"r"(0x20u) : "memory"); // PRIO_LOCK_BASEPRI (regs.h)
    return prev;
}

static inline __attribute__((always_inline)) void arch_irq_restore(arch_irq_state_t state)
{
    __asm volatile("msr basepri, %0" ::"r"(state) : "memory");
}

#endif

#endif
