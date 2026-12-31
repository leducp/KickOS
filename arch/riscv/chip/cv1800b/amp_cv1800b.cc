// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The CV1800B as an own-image AMP pair, one kernel per C906: the release of the second core and the ring
// of the doorbell. Node 0 is the main core, the one the loader enters.

#include <kickos/arch/arch.h>

#if KICKOS_AMP_NODE

#include <kickos/arch/rv64_doorbell.h>
#include <kickos/chip_mmap.h>

#include <stdint.h>

#include "amp_slices.h"
#include "mailbox.h"
#include "second_core.h"

#if !KICKOS_AMP_OWN_IMAGE || KICKOS_AMP_NODES != 2
#error "the CV1800B's two C906 make a partition of two nodes, each with an image of its own"
#endif
#if KICKOS_AMP_SELF_CORE != KICKOS_AMP_NODE_ID
#error "KICKOS_AMP_NODE_CORES must be 0,1 on the CV1800B: the loader enters node 0 on the main core"
#endif
#if KICKOS_AMP_RESET_OWNER != 0
#error "KICKOS_AMP_RESET_OWNER must be 0 on the CV1800B: a composition may close the watchdog that resets the chip to node 1"
#endif

namespace kickos
{
    void kprintf(char const* fmt, ...);
}

namespace
{
    namespace mailbox = kickos::cv1800b::mailbox;
    constexpr uintptr_t DEV_VA = KICKOS_RV64_VA_BASE;
    constexpr uintptr_t MAILBOX = DEV_VA + kickos::cv1800b::mmap::MAILBOX_BASE;
}

extern "C"
{
#if KICKOS_AMP_NODE_ID == 0
    extern uint32_t const volatile kickos_cv1800b_node1_loaded; // startup.S
#endif

void kickos_rv64_doorbell_send(uint32_t cores)
{
    // What the ring announces is ahead of it at the peer.
    __asm volatile("fence iorw, iorw" ::: "memory");
    r32(MAILBOX + mailbox::RING) = cores;
}

void arch_amp_release_peers(void)
{
#if KICKOS_AMP_NODE_ID == 0
    if (kickos_cv1800b_node1_loaded == 0u)
    {
        kickos_amp_node_absent(1u);
        return;
    }
    if (not kickos::cv1800b::second_core::start(DEV_VA, kickos::amp_slices::base(1)))
    {
        kickos::kprintf("KickOS: the loader started the second core, so node 1 does not run\n");
        kickos_amp_node_stopped(1u);
    }
#endif
}

}

#endif
