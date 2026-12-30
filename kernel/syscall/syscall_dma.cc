// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// KOS_SYS_DMA_GET: the caller's task reaches the DMA memory of a device whose window it holds.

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
        bool dma_clearing(int row)
        {
            uint32_t const mark = dma_block(row).clearing;
            if (mark == 0)
            {
                return false;
            }
            Thread const* const by = kernel().threads.resolve(mark - 1u);
            return by != nullptr and not by->dying;
        }

        // Marks row `row`'s block as being cleared by the caller, or answers -KOS_EAGAIN where a
        // sibling clears it. Caller holds IrqLock.
        int dma_clear_begin(int row)
        {
            if (dma_clearing(row))
            {
                return -KOS_EAGAIN;
            }
            ThreadPool& threads = kernel().threads;
            dma_block(row).clearing = threads.handle_for(threads.index_of(sched::current())) + 1u;
            return 0;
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

        // The caller's space's range over run `slot`, whole or part way, or null.
        VirtualRange const* dma_range_of(VirtualRanges const* ranges, int slot)
        {
            for (size_t i = 0; ranges != nullptr and i < VirtualRanges::capacity(); i++)
            {
                VirtualRange const* const e = ranges->at(i);
                if (e != nullptr and (e->flags & VR_FRAMECAP) != 0
                    and e->run == static_cast<uint32_t>(slot) + 1u)
                {
                    return e;
                }
            }
            return nullptr;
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
            VirtualRange const* const e
                = dma_range_of(domain_ranges(thread_domain(sched::current())), slot);
            if (e != nullptr)
            {
                // A sibling maps it, or died part way and has not unmapped it yet.
                if (e->state != VirtualState::Granted)
                {
                    return -KOS_EAGAIN;
                }
                return dma_answer(*row, e->base, kernel().frame_runs.resolve(run)->base, out);
            }
            int const crc = dma_clear_begin(*row);
            if (crc != 0)
            {
                return crc;
            }
            // The boot's own reference is the only one of a block no space maps.
            if (kernel().frame_runs.refs()[slot] != 1)
            {
                dma_block(*row).clearing = 0;
                return -KOS_EBUSY;
            }
            return DMA_MORE;
        }

        // Every page cleared, then its lines written back and dropped, in that order: the zeroes go
        // in through the kernel's cacheable view. No lock: the window has one holder, this task, and
        // the mark keeps its other threads out.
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

        // The call's answer where `rc` is 0, else `rc`, the block no longer marked.
        __attribute__((noinline)) int dma_end(int rc, int row, uintptr_t at, uint64_t device,
                                              uintptr_t out)
        {
            IrqLock lock;
            dma_block(row).clearing = 0;
            if (rc != 0)
            {
                return rc;
            }
            return dma_answer(row, at, device, out);
        }
    }

    bool dma_window_lent(uintptr_t base, size_t size)
    {
        int const row = dma_row_of(base, size);
        return row >= 0
               and (dma_clearing(row)
                    or dma_range_of(domain_ranges(thread_domain(sched::current())),
                                    frame_run_slot_of(dma_block(row).run))
                           != nullptr);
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
        presync_map_settle();
        return dma_end(rc, row, va, f->base, out);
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

    bool dma_window_lent(uintptr_t base, size_t size)
    {
        int const row = dma_row_of(base, size);
        return row >= 0
               and (dma_clearing(row)
                    or dma_block(row).last == dma_task_key(sched::current()->task));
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
            if (fresh)
            {
                int const crc = dma_clear_begin(row);
                if (crc != 0)
                {
                    return crc;
                }
            }
        }
        uintptr_t const at = dma_block(row).at;
        size_t const bytes = kickos_dma_table.rows[row].bytes;
        if (fresh)
        {
            // Interrupts open. The window has one holder, this task, and the mark keeps its other
            // threads out; a caller that dies here leaves the block to be cleared again.
            ram_block_clear(reinterpret_cast<void*>(at), bytes);
        }
        IrqLock lock;
        Thread* const c = sched::current();
        if (fresh)
        {
            dma_block(row).clearing = 0;
        }
        MpuSet& set = c->task->set;
        // Written cacheably by the clear alone, which wrote its lines back and dropped them.
        if (not set.add_enforced_retyping(at, bytes, ARCH_MPU_R | ARCH_MPU_W | ARCH_MPU_NOCACHE))
        {
            return -KOS_ENOMEM;
        }
#if KICKOS_REGION_UNIT
        set.apply_now(&c->stack_slot);
#endif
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

    bool dma_window_lent(uintptr_t, size_t)
    {
        return false;
    }
}

#endif
