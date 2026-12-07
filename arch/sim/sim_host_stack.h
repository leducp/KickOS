// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The host stack the sim substitutes for an MCU-sized one, apart from malloc so a host test can
// run it.

#ifndef KICKOS_ARCH_SIM_SIM_HOST_STACK_H
#define KICKOS_ARCH_SIM_SIM_HOST_STACK_H

#include <stddef.h>

namespace kickos
{
    namespace sim
    {
        // Heads the block it describes; the stack is the rest of the block.
        struct HostStack
        {
            HostStack* next;
            void const* owner;
        };

        // The `bytes` of stack `owner` was given before, else a new block from `alloc` linked at
        // *head; null, linking nothing, where `alloc` answers null. A context slot is reused only
        // once its last thread no longer runs, so its block is free whenever this is asked.
        template<class Alloc>
        void* host_stack_for(HostStack** head, void const* owner, size_t bytes, Alloc alloc)
        {
            for (HostStack* h = *head; h != nullptr; h = h->next)
            {
                if (h->owner == owner)
                {
                    return h + 1;
                }
            }
            HostStack* const h = static_cast<HostStack*>(alloc(sizeof(HostStack) + bytes));
            if (h == nullptr)
            {
                return nullptr;
            }
            h->owner = owner;
            h->next = *head;
            *head = h;
            return h + 1;
        }
    }
}

#endif
