// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

// Drives the deepest syscall descent userspace can reach on its own kernel block, then panics
// so the block's high-water is read out.
//
// The block's fill records a MAXIMUM over everything that ran on the slot, so the deep spawn
// and the panic need not be one chain to both count. What that maximum cannot contain is the
// two stacked: the panic tail on top of the spawn's frame.

#ifndef KICKOS_SD_MODE
#error "KICKOS_SD_MODE must be set by this app's CMakeLists"
#endif

#include <kickos/kos.h>
#include <kickos/libc/fmt.h>
#include <kickos/sys.h>

namespace
{
    constexpr size_t SD_GRANT = 1024;

#if KICKOS_SD_MODE != 0
    // tests/integration/check_stackdepth.sh greps both of these. Change one there too.
    char const SD_RAN[] = "[stackdepth] spawn arm ran\n";
    char const SD_NOT_RUN[] = "[stackdepth] SPAWN ARM DID NOT RUN\n";
#endif
}

int main(int, char**)
{
#if KICKOS_SD_MODE == 0
    // The panic arm alone: the spawn arm's contribution is the difference between the two
    // images.
    kos::print("[stackdepth] panic arm only\n");
    kos_panic("[stackdepth] read the block out");
#else
    kos::print("[stackdepth] driving the window-carrying spawn\n");

    // The window is what reaches ram_region_admit -> grant_region_admissible ->
    // grant_hits_reserved. A create without one stops short of that subtree.
    void* const block = kos_ram_alloc(SD_GRANT);
    if (block == nullptr)
    {
        kos::print("[stackdepth] no RAM for the grant\n");
        kos::print(SD_NOT_RUN);
        return 1;
    }

    kos_task_params p = {};
    kos_window w = {};
    w.base = reinterpret_cast<uintptr_t>(block);
    w.size = SD_GRANT;
    w.kind = KOS_WINDOW_MEMORY;
    p.windows = &w;
    p.window_count = 1;

    kos_task_t t = KOS_TASK_NONE;
    int const created = kos_task_create("stackdepth_peer", &p, &t);
    char b[64];
    ksnprintf(b, sizeof(b), "[stackdepth] spawn rc=%d\n", created);
    kos::print(b);
    int granted = 0;
    if (created == 0)
    {
        granted = kos_mem_self_grant(block, SD_GRANT, 0);
        ksnprintf(b, sizeof(b), "[stackdepth] self-grant rc=%d\n", granted);
        kos::print(b);
    }
    if (created != 0 or granted != 0)
    {
        // The kernel prints its high-water line whatever this arm reached, so an arm that
        // never entered the subtree has to say so itself.
        kos::print(SD_NOT_RUN);
        return 1;
    }
    kos::print(SD_RAN);

    kos_panic("[stackdepth] read the block out");
#endif
}
