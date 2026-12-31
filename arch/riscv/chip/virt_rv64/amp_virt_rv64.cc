// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// QEMU `virt` as an own-image AMP partition: the release of the harts startup.S parks. Both harts start
// together here and share one PLIC and one finisher.

#include <kickos/arch/arch.h>

#if KICKOS_AMP_OWN_IMAGE

#include <kickos/arch/rv64_doorbell.h>

#include <stdint.h>

#include "amp_slices.h"

namespace
{
    namespace slices = kickos::amp_slices;
}

extern "C"
{
#if KICKOS_AMP_NODE_ID == 0
    // startup.S's, one word per hart. volatile, not Atomic: Atomic refuses a type wider than 4 bytes.
    extern volatile uint64_t kickos_rv64_amp_entry[KICKOS_DOORBELL_CORES];
    extern uint32_t const volatile kickos_rv64_amp_loaded; // startup.S's, node n's bit: its slice holds an image
#endif

void arch_amp_release_peers(void)
{
#if KICKOS_AMP_NODE_ID == 0
    uint32_t const loaded = kickos_rv64_amp_loaded;
    for (uint32_t node = 1; node < KICKOS_AMP_NODES; node++)
    {
        if ((loaded & (1u << node)) == 0u)
        {
            kickos_amp_node_absent(node);
        }
    }
    // Everything this node wrote for a peer publishes before the word that frees it.
    __asm volatile("fence rw, w" ::: "memory");
    uint32_t peers = 0;
    for (uint32_t node = 1; node < KICKOS_AMP_NODES; node++)
    {
        if ((loaded & (1u << node)) == 0u)
        {
            continue;
        }
        uint32_t const core = kickos_amp_node_core(node);
        kickos_rv64_amp_entry[core] = slices::base(node);
        peers |= 1u << core;
    }
    // A hart asleep in WFI sees no store.
    kickos_rv64_doorbell_send(peers);
#endif
}

}

#endif
