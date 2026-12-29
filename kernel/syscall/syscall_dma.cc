// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// KOS_SYS_DMA_GET: the caller reaches the DMA memory of a device whose window it holds.

#include <kickos/dma.h>

#include "syscall_internal.h"

#include <kickos/sys/errno.h>

#if KICKOS_HAVE_DMA

#include <kickos/aspace.h>
#include <kickos/domain.h>
#include <kickos/frame_pool.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/kruntime.h>
#include <kickos/presync.h>
#include <kickos/ramown.h>
#include <kickos/sched.h>
#include <kickos/task.h>
#include <kickos/thread.h>

#include <kickos/sys/abi.h>

namespace kickos
{
    namespace
    {
        // The row `window` names once `out`, the window, the row and `size` are admitted, in that
        // order, or the refusal. Caller holds IrqLock.
        int dma_admit(uint32_t window, size_t size, uintptr_t out)
        {
            if (out == 0 or (out & (alignof(kos_dma_block) - 1u)) != 0
                or not user_writable_ok(out, sizeof(kos_dma_block)))
            {
                return -KOS_EFAULT;
            }
            arch_mpu_region const* const w = caller_device_window(window);
            if (w == nullptr)
            {
                return -KOS_EBADF;
            }
            int const row = dma_row_of(w->base, w->size);
            if (row < 0)
            {
                return -KOS_ENOENT;
            }
            if (size == 0 or size > kickos_dma_table.rows[row].bytes)
            {
                return -KOS_EINVAL;
            }
            return row;
        }

        // Caller holds IrqLock.
        int dma_answer(int row, uintptr_t at, uint64_t device, uintptr_t out)
        {
            // Zeroed whole, padding included, which the copy hands to the caller.
            kos_dma_block block;
            kmemset(&block, 0, sizeof(block));
            block.at = reinterpret_cast<void*>(at);
            block.size = kickos_dma_table.rows[row].bytes;
            block.device = device;
            if (not kaccess_to_user(user_space_of(sched::current()), out, &block, sizeof(block)))
            {
                return -KOS_EFAULT;
            }
            return 0;
        }
    }

#if KICKOS_HAVE_ASPACE
    namespace
    {
        constexpr int DMA_MORE = 1;

        // The composition tool refuses a block on a chip whose data cache no mapping can pass by.
        constexpr enum arch_map_memtype dma_memtype()
        {
#if KICKOS_ARCH_ALIAS_DCACHE
            return ARCH_MAP_NOCACHE;
#else
            return ARCH_MAP_NORMAL;
#endif
        }

        // Where the caller's space already maps run `slot`, or 0.
        uintptr_t dma_mapped_at(VirtualRanges const* ranges, int slot)
        {
            for (size_t i = 0; ranges != nullptr and i < VirtualRanges::capacity(); i++)
            {
                VirtualRange const* const e = ranges->at(i);
                if (e != nullptr and (e->flags & VR_FRAMECAP) != 0
                    and e->run == static_cast<uint32_t>(slot) + 1u
                    and e->state == VirtualState::Granted)
                {
                    return e->base;
                }
            }
            return 0;
        }

        // The admission: DMA_MORE with the row in *row where the block is to be cleared and mapped,
        // else the call's answer. noinline: its frame is not on the interrupt windows'.
        __attribute__((noinline)) int dma_begin(uint32_t window, size_t size, uintptr_t out, int* row)
        {
            IrqLock lock;
            *row = dma_admit(window, size, out);
            if (*row < 0)
            {
                return *row;
            }
            int const run = dma_block(*row).run;
            int const slot = frame_run_slot_of(run);
            uintptr_t const at = dma_mapped_at(domain_ranges(thread_domain(sched::current())), slot);
            if (at != 0)
            {
                return dma_answer(*row, at, kernel().frame_runs.resolve(run)->base, out);
            }
            // The boot's own reference is the only one of a block no space maps.
            if (kernel().frame_runs.refs()[slot] != 1)
            {
                return -KOS_EBUSY;
            }
            return DMA_MORE;
        }

        // Every page cleared, then its lines written back and dropped, in that order: the zeroes go
        // in through the kernel's cacheable view. No lock: the window has one holder, this thread,
        // so no other call takes the block meanwhile.
        __attribute__((noinline)) void dma_clear(FrameRun const* run)
        {
            size_t const g = arch_aspace_granule();
            for (uint32_t j = 0; j < run->pages; j++)
            {
                void* const p = frame_pool_alias(run->base + static_cast<arch_phys_addr_t>(j) * g);
                arch_irq_state_t const s = arch_irq_save();
                kmemset(p, 0, g);
#if KICKOS_ARCH_ALIAS_DCACHE
                alias_sync(p, g);
#endif
                arch_irq_restore(s);
                arch_irq_window();
            }
#if KICKOS_ARCH_ALIAS_DCACHE
            IrqLock lock;
            presync_note(run->base, run->pages);
#endif
        }

        // One locked pass of the map at *va. noinline as dma_begin.
        __attribute__((noinline)) int dma_map_pass(int run, uintptr_t* va)
        {
            IrqLock lock;
            Thread* const c = sched::current();
            Domain* const d = thread_domain(c);
            FrameRun const* const f = kernel().frame_runs.resolve(run);
            PresyncRecord* const r = presync_record();
            uint16_t const holder = static_cast<uint16_t>(kernel().threads.index_of(c) + 1);
            MapPass pass;
            int const rc = aspace_cap_map(domain_payer(d), domain_space(d), domain_ranges_mut(d), va, run,
                                          f->base, f->pages, ARCH_MAP_R | ARCH_MAP_W, dma_memtype(),
                                          &pass, holder, r->map_into != nullptr);
            if (rc != 0)
            {
                return rc;
            }
            if (pass.done)
            {
                // Whole, so the task's from here on: its next call answers it again.
                presync_commit();
                r->map_into = nullptr;
                r->map_at = 0;
                return 0;
            }
            if (pass.mapped)
            {
                r->map_into = d;
                r->map_at = *va;
            }
            return DMA_MORE;
        }

        __attribute__((noinline)) bool dma_unwind_step()
        {
            IrqLock lock;
            return presync_map_unwind_pass(lock);
        }

        __attribute__((noinline)) int dma_deliver(int row, uintptr_t at, uint64_t device, uintptr_t out)
        {
            IrqLock lock;
            return dma_answer(row, at, device, out);
        }
    }

    int dma_get_call(uint32_t window, size_t size, uintptr_t out)
    {
        int row = 0;
        int rc = dma_begin(window, size, out, &row);
        if (rc != DMA_MORE)
        {
            return rc;
        }
        int const run = dma_block(row).run;
        // Never freed: the boot's reference stays.
        FrameRun const* const f = kernel().frame_runs.resolve(run);
        dma_clear(f);
        uintptr_t va = 0;
        while (rc == DMA_MORE)
        {
            rc = dma_map_pass(run, &va);
            if (rc == DMA_MORE)
            {
                presync_yield();
            }
        }
        // The page tables taken up front and not used, and on a refusal what was mapped.
        while (dma_unwind_step())
        {
            presync_yield();
        }
        if (rc != 0)
        {
            return rc;
        }
        return dma_deliver(row, va, f->base, out);
    }
#else
    namespace
    {
        // A task and its generation, never 0.
        uint32_t dma_task_key(Task const* t)
        {
            uint32_t const slot = static_cast<uint32_t>(t - kernel().tasks().begin());
            return (static_cast<uint32_t>(task_gen(t)) << 16) | (slot + 1u);
        }
    }

    int dma_get_call(uint32_t window, size_t size, uintptr_t out)
    {
        int row = 0;
        bool fresh = false;
        {
            IrqLock lock;
            row = dma_admit(window, size, out);
            if (row < 0)
            {
                return row;
            }
            fresh = dma_block(row).last != dma_task_key(sched::current()->task);
        }
        uintptr_t const at = dma_block(row).at;
        size_t const bytes = kickos_dma_table.rows[row].bytes;
        if (fresh)
        {
            // Interrupts open. The window has one holder, this thread, so no other call takes the
            // block meanwhile, and one that dies here leaves it to be cleared again.
            ram_block_clear(reinterpret_cast<void*>(at), bytes);
        }
        IrqLock lock;
        Thread* const c = sched::current();
        // Written cacheably by the clear alone, which wrote its lines back and dropped them.
        if (not c->mpu.add_enforced_retyping(at, bytes, ARCH_MPU_R | ARCH_MPU_W | ARCH_MPU_NOCACHE))
        {
            return -KOS_ENOMEM;
        }
        c->mpu.apply_now();
        dma_block(row).last = dma_task_key(c->task);
        return dma_answer(row, at, at, out);
    }
#endif
}

#else

namespace kickos
{
    int dma_get_call(uint32_t, size_t, uintptr_t)
    {
        return -KOS_ENOSYS;
    }
}

#endif
