// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// QEMU `virt` as an own-image AMP partition: the PMP entries that hold each node, and the release of
// the harts startup.S parks. Both harts start together here and share one PLIC and one finisher.

#include <kickos/arch/arch.h>

#if KICKOS_AMP_OWN_IMAGE

#include <kickos/arch/rv64_doorbell.h>

#include <stddef.h>
#include <stdint.h>

#include "amp_slices.h"
#include "boot_layout.ld.h"
#include "chip_tables.h"
#include "rv64_pmp.h"

namespace
{
    namespace pmp = kickos::rv64::pmp;
    namespace slices = kickos::amp_slices;

    struct Slices
    {
        pmp::Range of[KICKOS_AMP_NODES];
    };

    constexpr Slices slices_of(void)
    {
        Slices made = {};
        for (uint32_t node = 0; node < KICKOS_AMP_NODES; node++)
        {
            made.of[node] = {slices::base(node), slices::SIZE[node]};
        }
        return made;
    }

    // Node 0 where the partition gives no node a console, so that the others are held off the UART.
    constexpr uint32_t console_node(void)
    {
        constexpr int UARTS[KICKOS_AMP_NODES] = KICKOS_AMP_CONSOLE_UART_LIST;
        for (uint32_t node = 0; node < KICKOS_AMP_NODES; node++)
        {
            if (UARTS[node] >= 0)
            {
                return node;
            }
        }
        return 0u;
    }

    constexpr size_t KERNEL_DEVICES = sizeof(kickos::chip::reserved_blocks_rows) / sizeof(arch_reserved_block);
    constexpr size_t TASK_DEVICES = sizeof(kickos::chip::window_apertures_rows) / sizeof(arch_reserved_block);

    struct Devices
    {
        pmp::Device of[KERNEL_DEVICES + TASK_DEVICES];
    };

    // The chip file's devices. The PLIC and the CLINT hold every hart's registers side by side, and
    // the finisher is whichever node's stops last, so no node can be held off another's part of them.
    // Of the devices a task may hold, the console alone is one node's by the partition's own data: a
    // composition's grants are not known here, so every node reaches the others.
    constexpr Devices devices(void)
    {
        Devices made = {};
        size_t n = 0;
        for (arch_reserved_block const& block : kickos::chip::reserved_blocks_rows)
        {
            made.of[n] = {{block.base, block.size}, pmp::EVERY_NODE};
            n++;
        }
        for (arch_reserved_block const& block : kickos::chip::window_apertures_rows)
        {
            uint32_t node = pmp::EVERY_NODE;
            if (block.base == KICKOS_LAYOUT_UART0_BASE)
            {
                node = console_node();
            }
            made.of[n] = {{block.base, block.size}, node};
            n++;
        }
        return made;
    }

    constexpr pmp::Rows ROWS = pmp::rows_of(KICKOS_AMP_NODE_ID, slices_of().of,
                                            {KICKOS_AMP_SHARED_BASE, KICKOS_AMP_SHARED_SIZE}, devices().of);
    static_assert(ROWS.fits,
                  "the partition needs more PMP entries than a node has: size each slice as a power of two on "
                  "its own alignment, the region every node writes counted in, for one entry instead of two");
}

extern "C"
{
    // Read untranslated, by the code that seats them (rv64_start.inc).
    extern pmp::Rows const kickos_rv64_pmp_rows;
    constinit pmp::Rows const kickos_rv64_pmp_rows = ROWS;

#if KICKOS_AMP_NODE_ID == 0
    // startup.S's, one word per hart. volatile, not Atomic: Atomic refuses a type wider than 4 bytes.
    extern volatile uint64_t kickos_rv64_amp_entry[KICKOS_DOORBELL_CORES];
#endif

void arch_amp_release_peers(void)
{
#if KICKOS_AMP_NODE_ID == 0
    // Everything this node wrote for a peer publishes before the word that frees it.
    __asm volatile("fence rw, w" ::: "memory");
    uint32_t peers = 0;
    for (uint32_t node = 1; node < KICKOS_AMP_NODES; node++)
    {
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
