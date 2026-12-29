// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The system's one FrameAllocator, over the carve the chip linker script reserves for it
// (__kickos_frame_pool_start/_end).
//
// Every frame_pool_* entry point takes the pool's IrqLock (nesting-safe), except frame_pool_init,
// frame_pool_phys_bounds and frame_pool_alias, which read state written once at boot.

#ifndef KICKOS_FRAME_POOL_H
#define KICKOS_FRAME_POOL_H

#include <kickos/arch/arch.h>
#include <kickos/list.h>

#include <kickos/sys/abi.h> // kos_task_t

#include <stddef.h>

namespace kickos
{
    struct Task;

    // A capability's unit over this pool: a run, the pool holding thousands of frames against
    // a spawned thread's single-digit capability table. No capability carries `base`: the
    // address a map answers is the run's frames plus the user offset, as kos_ram_alloc's is.
    struct FrameRun
    {
        arch_phys_addr_t base = 0;
        uint32_t pages = 0;
        // The task record that pays for the run, its index plus one, 0 for none: the minter's,
        // for the run's whole life, wherever it is mapped and whoever holds it. A declaration's
        // record outlives its incarnations, so a run that outlives its minter still charges
        // the declaration. On that record's list of runs while `payer` names it.
        uint8_t payer = 0;
        ListNode payer_node;
        // A mapping of another type than cacheable has been installed since the last sync of
        // these frames, so a cacheable one owes them one (aspace_cap_map).
        bool sync_owed = false;
    };

    // What frame_run_create_empty answers when it could not make one, and what a caller holding
    // no run stores. A handle, so compare against it and never test the sign (slotpool.h).
    constexpr int FRAME_RUN_NONE = -1;

    // Seat a run naming no frame yet, paid for by `minter`'s record from its FRAME_RUNS budget,
    // with the creator's reference. No capability resolves it until frame_run_fill.
    // FRAME_RUN_NONE when the pool is full or the budget refuses. Not in cap.h: frame_run_fill
    // takes an arch_phys_addr_t and that header must not learn an address width.
    [[nodiscard]] int frame_run_create_empty(Task const* minter);
    // Hand an empty run its frames. False, changing nothing, unless the run is live and empty.
    bool frame_run_fill(int obj_handle, arch_phys_addr_t base, uint32_t pages);

    // One reference on a frame run for a holder that is not a capability. A mapping is one:
    // without it the last capability's drop frees frames a live leaf still points at. False at
    // the ceiling or on a handle that does not resolve; true means frame_run_slot_of resolves
    // it for as long as the caller's IrqLock is held.
    [[nodiscard]] bool frame_run_ref(int obj_handle);
    void frame_run_release(int obj_handle);
    // The frame run slot a handle names, or -1; a VirtualRange stores it plus one.
    int frame_run_slot_of(int obj_handle);

    // FrameRun::sync_owed of the run a handle names; false when it does not resolve.
    bool frame_run_sync_owed(int obj_handle);
    void frame_run_set_sync_owed(int obj_handle, bool owed);

    // A teardown's release, named by the run's slot as the range recorded it. A slot out of
    // range, or one holding no reference, is a no-op rather than a drop of whatever sits there.
    // The slot is pinned by the very reference this drops.
    void frame_run_release_by_slot(int slot);

    // Describes the carve at the granule the arch reports. False on a carve too small for the
    // allocator's record plus one usable frame. A second call strands every frame handed out
    // since the first.
    bool frame_pool_init();

    size_t frame_pool_free();

    // The frames kickos_frame_alloc took from the pool that kickos_frame_free has not given back:
    // every translation table, and every frame of a table reserve.
    size_t frame_pool_tables();

    // The pointer the kernel reaches a frame's bytes through, or null when `frame` is not one
    // this pool handed out.
    void* frame_pool_ptr(arch_phys_addr_t frame);
    // The same pointer for any frame of the image's own memory, allocated or not.
    void* frame_pool_alias(arch_phys_addr_t frame);

    // `pages` consecutive frames with every byte zero, or 0 when no run that long is free.
    arch_phys_addr_t frame_pool_alloc_user_run(size_t pages);

    // The same off the end of a pool nothing else has taken from, where every run that is no longer
    // than what is left fits (FrameAllocator::alloc_last).
    arch_phys_addr_t frame_pool_alloc_last(size_t pages);

    // Panics unless every frame of the run is allocated.
    void frame_pool_free_run(arch_phys_addr_t run, size_t pages);

    // The physical frames the pool describes, [*lo, *hi), the allocator's record included.
    void frame_pool_phys_bounds(arch_phys_addr_t* lo, arch_phys_addr_t* hi);
}

#endif
