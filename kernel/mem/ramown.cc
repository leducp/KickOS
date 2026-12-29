// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include <kickos/ramown.h>

#if not KICKOS_HAVE_ASPACE

#include <kickos/ampshare.h>
#include <kickos/arch/arch.h>
#include <kickos/budget.h>
#include <kickos/dma.h>
#include <kickos/image.h>
#include <kickos/kruntime.h> // kmemset
#include <kickos/pools.h>
#include <kickos/task.h>

namespace kickos
{
    namespace
    {
        PoolSpan<RamBlock> blocks()
        {
            return pool_span(kickos_kernel_pools.ram_owners, kickos_kernel_pools.ram_owner_count);
        }

        // The first record never taken yet, and the head of the records given back, its index plus
        // one.
        constinit InstanceLocal<uint16_t> g_fresh = {0};
        constinit InstanceLocal<uint16_t> g_free = {0};

        // A free record, or nullptr when every one is taken. O(1).
        RamBlock* free_block()
        {
            PoolSpan<RamBlock> const all = blocks();
            if (g_free.get() != 0)
            {
                return &all[g_free.get() - 1];
            }
            if (g_fresh.get() >= all.size())
            {
                return nullptr;
            }
            return &all[g_fresh.get()];
        }

        // Whether `owner` may take one more block of `rsz` bytes.
        bool admit(Task const* owner, size_t rsz)
        {
            return task_admit(owner, BudgetKind::RAM_BLOCKS, 1)
                   and task_admit(owner, BudgetKind::RAM_BYTES, static_cast<uint32_t>(rsz));
        }

        // `b`, the record free_block answered, goes to the chain at `link`.
        void record(uint16_t* link, RamBlock* b, uintptr_t base, uint32_t size)
        {
            if (g_free.get() != 0)
            {
                g_free.get() = b->next;
            }
            else
            {
                g_fresh.get()++;
            }
            *b = RamBlock{base, size};
            b->next = *link;
            *link = static_cast<uint16_t>(b - blocks().begin() + 1);
        }

        // The highest place for `rsz` bytes on `ralign` in [base, base + size) between the blocks
        // chained at `*link`, and in `*link` where it goes on the chain; 0 where none fits. From the
        // top down, so what is left of a range in power-of-two mode is a run of ever larger blocks
        // towards its aligned base, which holds any block no larger than their sum. O(the blocks).
        // A task with no range has base 0.
        uintptr_t place(uintptr_t base, size_t size, size_t rsz, size_t ralign, uint16_t** link)
        {
            if (base == 0)
            {
                return 0;
            }
            RamBlock* const all = blocks().begin();
            uintptr_t top = base + size;
            while (true)
            {
                uint16_t const below = **link;
                uintptr_t floor = base;
                if (below != 0)
                {
                    floor = all[below - 1].base + all[below - 1].size;
                }
                if (top - floor >= rsz)
                {
                    uintptr_t const at = (top - rsz) & ~static_cast<uintptr_t>(ralign - 1u);
                    if (at >= floor)
                    {
                        return at;
                    }
                }
                if (below == 0)
                {
                    return 0;
                }
                top = all[below - 1].base;
                *link = &all[below - 1].next;
            }
        }

        // The bytes of `t`'s range.
        size_t range_size(Task const* t)
        {
            return arch_ram_range_size(task_budget(t, BudgetKind::RAM_BYTES));
        }
    }

    bool ram_ranges_carve()
    {
        for (size_t align = ~(~static_cast<size_t>(0) >> 1); align != 0; align = align >> 1)
        {
            for (size_t d = 0; d < image_decl_count(); d++)
            {
                Task const* const t = task_decl_record(d);
                size_t const size = range_size(t);
                if (size == 0 or arch_ram_range_align(size) != align)
                {
                    continue;
                }
                void* const at = arch_ram_carve(size, align);
                if (at == nullptr)
                {
                    return false;
                }
                *task_ram_base(t) = reinterpret_cast<uintptr_t>(at);
            }
#if KICKOS_HAVE_DMA
            if (not dma_blocks_carve(align))
            {
                return false;
            }
#endif
        }
        return true;
    }

    void ram_range_reset(Task const* owner)
    {
        uint16_t* const head = task_ram_head(owner);
        if (*head == 0)
        {
            return;
        }
        RamBlock* const all = blocks().begin();
        RamBlock* b = &all[*head - 1];
        b->size = 0;
        while (b->next != 0)
        {
            b = &all[b->next - 1];
            b->size = 0;
        }
        b->next = g_free.get();
        g_free.get() = *head;
        *head = 0;
    }

    void* ram_owner_alloc(Task const* owner, size_t size)
    {
        uint16_t* link = task_ram_head(owner);
        if (link == nullptr or size == 0)
        {
            return nullptr;
        }
        size_t const rsz = arch_ram_region_size(size);
        if (rsz != static_cast<size_t>(static_cast<uint32_t>(rsz)))
        {
            return nullptr; // an extent RamBlock::size cannot hold, never a truncated one
        }
        // The budget and the slot before the arena is spent: it never takes a block of root's
        // back, so recording after allocating would drain it one lost block per call once the
        // table filled.
        if (not admit(owner, rsz))
        {
            return nullptr;
        }
        RamBlock* const slot = free_block();
        if (slot == nullptr)
        {
            return nullptr;
        }
        uintptr_t at = 0;
        if (task_decl_of(owner) < 0)
        {
            at = reinterpret_cast<uintptr_t>(arch_ram_alloc(size));
        }
        else
        {
            at = place(*task_ram_base(owner), range_size(owner), rsz, arch_ram_region_align(size),
                       &link);
        }
        if (at == 0)
        {
            return nullptr;
        }
        // The size the allocator reserved, the request rounded to a describable region:
        // recording the request would refuse a self-grant of the block at the extent the
        // descriptor covers.
        record(link, slot, at, static_cast<uint32_t>(rsz));
        return reinterpret_cast<void*>(at);
    }

    void ram_owner_open(Task const* owner, void* base)
    {
        RamBlock* const all = blocks().begin();
        for (uint16_t at = *task_ram_head(owner); at != 0; at = all[at - 1].next)
        {
            if (all[at - 1].base == reinterpret_cast<uintptr_t>(base))
            {
                all[at - 1].open = true;
                return;
            }
        }
    }

    bool ram_owner_nameable(Task const* owner, uintptr_t base, size_t size)
    {
        uint16_t const* const head = task_ram_head(owner);
        if (head == nullptr or size == 0)
        {
            return false;
        }
        size_t const rsz = ram_grant_extent(size);
        if (rsz == 0)
        {
            return false;
        }
        uintptr_t const last = base + rsz - 1u;
        if (last < base)
        {
            return false; // the committed window wraps
        }
        // O(the record's blocks).
        RamBlock const* const all = blocks().begin();
        for (uint16_t at = *head; at != 0; at = all[at - 1].next)
        {
            RamBlock const& b = all[at - 1];
            if (b.open and base >= b.base and last <= b.base + b.size - 1u)
            {
                return true;
            }
        }
        return false;
    }

#if KICKOS_ARCH_ARENA_DCACHE
    bool ram_owner_sync_owed(uintptr_t base, size_t size)
    {
        for (RamBlock const& b : blocks())
        {
            if (b.size != 0 and b.sync_owed and base < b.base + b.size and b.base < base + size)
            {
                return true;
            }
        }
        return false;
    }

    void ram_owner_set_sync_owed(uintptr_t base, size_t size, bool owed)
    {
        for (RamBlock& b : blocks())
        {
            if (b.size != 0 and base < b.base + b.size and b.base < base + size)
            {
                b.sync_owed = owed;
            }
        }
    }
#endif

#if KICKOS_AMP_SHARE
    bool ram_owner_seat(Task const* owner, uintptr_t base, size_t size)
    {
        uint16_t* const head = task_ram_head(owner);
        if (head == nullptr or size == 0 or arch_ram_region_size(size) != size
            or size != static_cast<size_t>(static_cast<uint32_t>(size))
            or not arch_ram_region_admissible(base, size))
        {
            return false;
        }
        if (not admit(owner, size))
        {
            return false;
        }
        RamBlock* const b = free_block();
        if (b == nullptr)
        {
            return false;
        }
        record(head, b, base, static_cast<uint32_t>(size));
        b->open = true;
        return true;
    }
#endif

    void ram_block_clear(void* block, size_t extent)
    {
        kmemset(block, 0, extent);
#if KICKOS_ARCH_ARENA_DCACHE
        arch_dcache_invalidate(block, extent);
#endif
    }
}

#endif
