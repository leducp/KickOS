// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The software controller's mask, latch and doorbell carry, apart from the APIC and the ISR so a
// host test can run it. A mask bit set masks its line; a latch bit is a raise taken while its
// line was masked, one deep, redelivered at unmask; a carry bit is a raise the doorbell carries.

#ifndef KICKOS_ARCH_X86_X86_64_SOFT_IRQ_H
#define KICKOS_ARCH_X86_X86_64_SOFT_IRQ_H

#include <stdint.h>

namespace kickos::x86_64
{
    // Latches a raise of `bit` if it finds it masked. True where it is to be delivered now: the
    // line was unmasked, or an unmask ran past the latch before it was set.
    inline bool soft_irq_latch(uint32_t* masked, uint32_t* latched, uint32_t bit)
    {
        if ((__atomic_load_n(masked, __ATOMIC_SEQ_CST) & bit) == 0)
        {
            return true;
        }
        __atomic_fetch_or(latched, bit, __ATOMIC_SEQ_CST);
        return (__atomic_load_n(masked, __ATOMIC_SEQ_CST) & bit) == 0
               and (__atomic_fetch_and(latched, ~bit, __ATOMIC_SEQ_CST) & bit) != 0;
    }

    // One pass over `carry`, delivering each line it takes. The ring read the mask before a mask
    // this core may since have set, so each raise is latched again rather than delivered masked.
    template <typename Deliver>
    inline void soft_irq_drain(uint32_t* carry, uint32_t* masked, uint32_t* latched, int lines,
                               Deliver deliver)
    {
        for (int line = 0; line < lines; line++)
        {
            uint32_t const bit = 1u << line;
            if ((__atomic_fetch_and(carry, ~bit, __ATOMIC_ACQ_REL) & bit) == 0)
            {
                continue;
            }
            if (soft_irq_latch(masked, latched, bit))
            {
                deliver(line);
            }
        }
    }

    // Discards every raise of `bit` the latch and this core's carry hold.
    inline void soft_irq_clear(uint32_t* latched, uint32_t* carry, uint32_t bit)
    {
        __atomic_fetch_and(latched, ~bit, __ATOMIC_SEQ_CST);
        __atomic_fetch_and(carry, ~bit, __ATOMIC_SEQ_CST);
    }
}

#endif
