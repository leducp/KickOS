// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Kernel access to user memory. Validate permissions before dereferencing,
// and identify the owning space for each user range.

#include <kickos/arch/arch.h>
#include <kickos/aspace.h>
#include <kickos/cap.h>
#include <kickos/debug.h>
#include <kickos/domain.h>
#include <kickos/frame_pool.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/kruntime.h>
#include <kickos/ramown.h>
#include <kickos/sched.h>
#include <kickos/task.h>
#include <kickos/thread.h>
#include <kickos/word.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/atomic.h>

#include <stdint.h>

#include "syscall_internal.h"

#if defined(ARCH_MPU_CODE_WINDOW_FIXED) and KICKOS_HAVE_MPU
extern "C" bool arch_mpu_code_window_holds(uintptr_t ptr, size_t len);
#endif

namespace kickos
{
#if KICKOS_HAVE_ASPACE
    namespace
    {
        // ARCH_MPU_* and ARCH_MAP_* are two vocabularies that happen to agree on their low
        // three bits. Spelled out so a later bit added to either does not silently make one
        // stand in for the other.
        uint32_t map_rights_of(uint32_t need)
        {
            uint32_t rights = 0;
            if ((need & ARCH_MPU_R) != 0)
            {
                rights |= ARCH_MAP_R;
            }
            if ((need & ARCH_MPU_W) != 0)
            {
                rights |= ARCH_MAP_W;
            }
            if ((need & ARCH_MPU_X) != 0)
            {
                rights |= ARCH_MAP_X;
            }
            return rights;
        }
    }
#endif

    namespace
    {
        // A device region answers no kernel copy: the copy is a privileged access, which would
        // read or write registers past what the holder itself may.
#if not KICKOS_HAVE_ASPACE
        bool region_answers_pointers(arch_mpu_region const& r)
        {
            return (r.attr & ARCH_MPU_DEV) == 0;
        }

        __attribute__((always_inline)) inline bool region_denies_write(arch_mpu_region const& r,
                                                                       uintptr_t ptr,
                                                                       uintptr_t end)
        {
            return (r.attr & ARCH_MPU_W) == 0 and ptr < r.base + r.size and end > r.base;
        }

        // Whether a region of c's task without W overlaps [ptr, end), so nothing answers a
        // write there, its own stack included: a region backend obeys one of the overlapping
        // regions, PMSAv7 the last, the PMP the first and PMSAv8 none, so a read-only window over
        // a writable block is never a way to have the kernel write it.
        bool read_only_overlaps(Thread const* c, uintptr_t ptr, uintptr_t end)
        {
            for (arch_mpu_region const& r : thread_regions(c))
            {
                if (region_denies_write(r, ptr, end))
                {
                    return true;
                }
            }
            return false;
        }

        // Whether r alone answers `need` across all of [ptr, end).
        __attribute__((always_inline)) inline bool region_holds(arch_mpu_region const& r,
                                                                uintptr_t ptr, uintptr_t end,
                                                                uint32_t need)
        {
            if ((r.attr & need) != need or not region_answers_pointers(r))
            {
                return false;
            }
            uintptr_t const rend = r.base + r.size;
            return rend >= r.base and ptr >= r.base and end <= rend;
        }

        // Whether one region of c's task answers `need` across all of [ptr, end).
        __attribute__((always_inline)) inline bool regions_hold(Thread const* c, uintptr_t ptr,
                                                                uintptr_t end, uint32_t need)
        {
            for (arch_mpu_region const& r : thread_regions(c))
            {
                if (region_holds(r, ptr, end, need))
                {
                    return true;
                }
            }
            return false;
        }
#endif

        // Whether [ptr, end) lies in c's own stack, which it reads and writes.
        __attribute__((always_inline)) inline bool stack_holds(Thread const* c, uintptr_t ptr,
                                                               uintptr_t end)
        {
            uintptr_t const lo = reinterpret_cast<uintptr_t>(c->stack_base);
            return ptr >= lo and end <= lo + c->stack_size;
        }

        // On a translating backend a non-null `found` holds what c's range list answers for
        // [ptr, ptr + len), asked in its stead.
        [[gnu::hot]]
        bool thread_range_ok(Thread const* c, uintptr_t ptr, size_t len, uint32_t need,
                             VirtualRange const* const* found = nullptr)
        {
            if (c == nullptr)
            {
                return false;
            }
            if (len == 0)
            {
                return true;
            }
            uintptr_t const end = ptr + len;
            if (end < ptr)
            {
                return false; // address-space wrap
            }
#if not KICKOS_HAVE_ASPACE
            if ((need & ARCH_MPU_W) != 0 and read_only_overlaps(c, ptr, end))
            {
                return false;
            }
#endif
            if ((need & ~(ARCH_MPU_R | ARCH_MPU_W)) == 0 and stack_holds(c, ptr, end))
            {
                return true;
            }
#if not KICKOS_HAVE_ASPACE
            if (regions_hold(c, ptr, end, need))
            {
                return true;
            }
#endif
#if defined(ARCH_MPU_CODE_WINDOW_FIXED) and KICKOS_HAVE_MPU
            if ((need & ~(ARCH_MPU_R | ARCH_MPU_X)) == 0 and arch_mpu_code_window_holds(ptr, len))
            {
                return true;
            }
#endif
#if KICKOS_HAVE_ASPACE
            VirtualRange const* e = nullptr;
            if (found != nullptr)
            {
                e = *found;
            }
            else
            {
                VirtualRanges const* const ranges = domain_ranges(thread_domain(c));
                if (ranges != nullptr)
                {
                    e = ranges->find(ptr, len);
                }
            }
            if (vr_grants(e, map_rights_of(need)))
            {
                return true;
            }
#else
            (void)found;
#endif
            return false;
        }
    }

    [[gnu::hot]]
    bool user_range_ok(uintptr_t ptr, size_t len, uint32_t need)
    {
        return thread_range_ok(sched::current(), ptr, len, need);
    }

#if not KICKOS_HAVE_ASPACE
    bool task_range_typed_ok(uintptr_t ptr, size_t len, uint32_t need)
    {
        Thread* c = sched::current();
        if (c == nullptr or len == 0)
        {
            return false;
        }
        uintptr_t const end = ptr + len;
        if (end < ptr)
        {
            return false; // address-space wrap
        }
        for (arch_mpu_region const& r : thread_regions(c))
        {
            // Exact, not a superset: a region carrying a memory type the caller did not ask
            // for is a different mapping of the block.
            if (r.attr != need)
            {
                continue;
            }
            uintptr_t const rend = r.base + r.size;
            if (rend >= r.base and ptr >= r.base and end <= rend)
            {
                return true;
            }
        }
        return false;
    }

    bool task_block_retypes(uintptr_t base, size_t extent, uint32_t attr)
    {
        for (arch_mpu_region const& r : sched::current()->task->set)
        {
            if (r.base == base and r.size == extent
                and ((r.attr ^ attr) & ARCH_MPU_NOCACHE) != 0)
            {
                return true;
            }
        }
        return false;
    }

    bool task_range_writable_ok(uintptr_t ptr, size_t len)
    {
        Thread const* const c = sched::current();
        uintptr_t const end = ptr + len;
        return c != nullptr and end >= ptr and not read_only_overlaps(c, ptr, end)
               and regions_hold(c, ptr, end, ARCH_MPU_R | ARCH_MPU_W);
    }
#endif

    namespace
    {
#if KICKOS_HAVE_ASPACE
        // The range of `t`'s window at `place`, part way mapped or unmapped too, or null.
        VirtualRange const* window_range_at(Task const* t, uint32_t place)
        {
            VirtualRanges const* const ranges = domain_ranges(task_domain(t));
            for (size_t i = 0; ranges != nullptr and i < VirtualRanges::capacity(); i++)
            {
                VirtualRange const* const e = ranges->at(i);
                if (e != nullptr and (e->flags & VR_WINDOW) != 0 and e->place == place)
                {
                    return e;
                }
            }
            return nullptr;
        }
#endif

#if KICKOS_ARCH_HAS_PORTS
        // The range of the port window at `place`, or ports.count.
        uint8_t port_window_at(struct arch_port_set const& ports, uint32_t place)
        {
            uint8_t r = 0;
            while (r < ports.count and ((ports.places >> (2u * r)) & 3u) != place)
            {
                r++;
            }
            return r;
        }
#endif
    }

    arch_mpu_region const* caller_device_window(uint32_t place)
    {
        Thread const* const c = sched::current();
        if (c == nullptr or place >= KICKOS_MAX_THREAD_WINDOWS)
        {
            return nullptr;
        }
#if KICKOS_HAVE_ASPACE
        if (window_pending_at(c->task, place) != 0)
        {
            return nullptr;
        }
#endif
        uint8_t flags = 0;
        arch_mpu_region const* const r = thread_regions(c).window(place, &flags);
        if (r == nullptr or (r->attr & ARCH_MPU_DEV) == 0)
        {
            return nullptr;
        }
        return r;
    }

    // The window at `index` of c's task, by the place recorded with it at the create:
    // in the port set where the arch has ports, in the VR_WINDOW range where a space
    // translates, else in the region set. False past the list. Caller holds IrqLock.
    bool thread_window_at(Thread const* c, uint32_t index, kos_window* w)
    {
#if KICKOS_ARCH_HAS_PORTS
        struct arch_port_set const& ports = c->task->ports;
        uint8_t const r = port_window_at(ports, index);
        if (r < ports.count)
        {
            w->address = reinterpret_cast<void*>(static_cast<uintptr_t>(ports.range[r].base));
            w->size = static_cast<uint32_t>(ports.range[r].last - ports.range[r].base) + 1u;
            w->kind = KOS_WINDOW_PORTS;
            return true;
        }
#endif
#if KICKOS_HAVE_ASPACE
        VirtualRange const* const e = window_range_at(c->task, index);
        if (e == nullptr or vr_pending(e))
        {
            return false;
        }
        w->address = reinterpret_cast<void*>(e->base);
        w->size = static_cast<uint32_t>(e->pages * arch_aspace_granule());
        w->kind = KOS_WINDOW_DEVICE;
        if (e->memtype != static_cast<uint8_t>(ARCH_MAP_DEVICE))
        {
            w->kind = KOS_WINDOW_MEMORY;
            if ((e->rights & ARCH_MAP_W) == 0)
            {
                w->flags = static_cast<uint8_t>(w->flags | KOS_WINDOW_RO);
            }
            if (e->memtype == static_cast<uint8_t>(ARCH_MAP_NOCACHE))
            {
                w->flags = static_cast<uint8_t>(w->flags | KOS_WINDOW_UNCACHED);
            }
        }
        return true;
#else
        uint8_t flags = 0;
        arch_mpu_region const* const r = thread_regions(c).window(index, &flags);
        if (r == nullptr)
        {
            return false;
        }
        w->address = reinterpret_cast<void*>(r->base);
        w->size = static_cast<uint32_t>(r->size);
        w->kind = KOS_WINDOW_DEVICE;
        if ((r->attr & ARCH_MPU_DEV) == 0)
        {
            w->kind = KOS_WINDOW_MEMORY;
            w->flags = flags;
        }
        return true;
#endif
    }

    int window_get_call(uint32_t index, uintptr_t out)
    {
        IrqLock lock;
        Thread* const c = sched::current();
        if (out == 0 or (out & (alignof(kos_window) - 1u)) != 0
            or not user_writable_ok(out, sizeof(kos_window)))
        {
            return -KOS_EFAULT;
        }
        // Zeroed whole, padding included, which the copy below hands to the caller.
        kos_window w;
        kmemset(&w, 0, sizeof(w));
        if (c == nullptr or not thread_window_at(c, index, &w))
        {
            return -KOS_EBADF;
        }
        w.place = static_cast<uint16_t>(index);
        if (not kaccess_to_user(user_space_of(c), out, &w, sizeof(w)))
        {
            return -KOS_EFAULT;
        }
        return 0;
    }

#if KICKOS_HAVE_ASPACE
    uintptr_t window_pending_at(Task const* t, uint32_t place)
    {
        VirtualRange const* const e = window_range_at(t, place);
        if (not vr_pending(e))
        {
            return 0;
        }
        return e->base;
    }
#endif

    uint32_t window_place_free(Task const* t)
    {
        uint32_t place = 0;
        while (place < KICKOS_MAX_THREAD_WINDOWS)
        {
            bool taken = false;
#if KICKOS_ARCH_HAS_PORTS
            taken = port_window_at(t->ports, place) < t->ports.count;
#endif
#if KICKOS_HAVE_ASPACE
            taken = taken or window_range_at(t, place) != nullptr;
#else
            uint8_t flags = 0;
            taken = taken or t->set.window(place, &flags) != nullptr;
#endif
            if (not taken)
            {
                return place;
            }
            place++;
        }
        return place;
    }

#if KICKOS_ARCH_HAS_PORTS
    void port_window_drop(Task* t, uint32_t place)
    {
        struct arch_port_set& ports = t->ports;
        uint8_t const at = port_window_at(ports, place);
        ports.count--;
        for (uint8_t r = at; r < ports.count; r++)
        {
            ports.range[r] = ports.range[r + 1u];
        }
        uint8_t const below = static_cast<uint8_t>((1u << (2u * at)) - 1u);
        ports.places =
            static_cast<uint8_t>((ports.places & below) | ((ports.places >> 2u) & ~below));
        arch_ports_reload();
    }
#endif

    int port_reg_write_call(uint32_t place, uint32_t offset, uint32_t value)
    {
#if KICKOS_ARCH_HAS_PORTS
        if (value > 0xffu)
        {
            return -KOS_EINVAL;
        }
        IrqLock lock;
        struct arch_port_set const& ports = sched::current()->task->ports;
        uint8_t const r = port_window_at(ports, place);
        if (r == ports.count)
        {
            return -KOS_EBADF;
        }
        uintptr_t const first = ports.range[r].base;
        if (offset > static_cast<uintptr_t>(ports.range[r].last) - first)
        {
            return -KOS_EINVAL;
        }
        return arch_port_reg_write(static_cast<uint16_t>(first + offset),
                                   static_cast<uint8_t>(value));
#else
        (void)place;
        (void)offset;
        (void)value;
        return -KOS_ENOSYS;
#endif
    }

    [[gnu::hot]]
    bool user_readable_ok(uintptr_t ptr, size_t len)
    {
        if (user_range_ok(ptr, len, ARCH_MPU_R))
        {
            return true;
        }
        return arch_user_text_readable(ptr, len);
    }

    namespace
    {
        [[gnu::hot]]
        bool thread_writable(Thread const* c, uintptr_t ptr, size_t len,
                             VirtualRange const* const* found)
        {
            if (thread_range_ok(c, ptr, len, ARCH_MPU_W, found))
            {
                return true;
            }
            return arch_user_data_writable(ptr, len);
        }
    }

    [[gnu::hot]]
    bool thread_writable_ok(Thread const* c, uintptr_t ptr, size_t len)
    {
        return thread_writable(c, ptr, len, nullptr);
    }

#if not KICKOS_HAVE_ASPACE
    // region_denies_write and region_holds are thread_writable_ok's own predicates, so the two
    // answers cannot drift apart.
    [[gnu::hot]]
    WordReach thread_word_reach(Thread const* c, uintptr_t va)
    {
        WordReach out;
        uintptr_t const end = va + sizeof(uint32_t);
        bool denied = end < va;
        bool held = end >= va and stack_holds(c, va, end);
        for (arch_mpu_region const& r : thread_regions(c))
        {
            // No two memory types share a byte, so any region meeting the word decides its type.
            bool const meets = r.size != 0 and va <= r.base + (r.size - 1u)
                               and r.base <= va + (sizeof(uint32_t) - 1u);
            if (meets and (r.attr & ARCH_MPU_DEV) != 0)
            {
                out.device = true;
                return out;
            }
            if (meets and (r.attr & ARCH_MPU_NOCACHE) != 0)
            {
                out.uncached = true;
            }
            if (region_denies_write(r, va, end))
            {
                denied = true;
            }
            if (region_holds(r, va, end, ARCH_MPU_W))
            {
                held = true;
            }
        }
        out.writable = (held and not denied) or arch_user_data_writable(va, sizeof(uint32_t));
        return out;
    }
#endif

#if KICKOS_HAVE_ASPACE
    [[gnu::hot]]
    bool thread_writable_found(Thread const* c, uintptr_t ptr, size_t len,
                               VirtualRange const* found)
    {
        return thread_writable(c, ptr, len, &found);
    }
#endif

    [[gnu::hot]]
    bool user_writable_ok(uintptr_t ptr, size_t len)
    {
        return thread_writable_ok(sched::current(), ptr, len);
    }

#if not KICKOS_HAVE_ASPACE
    namespace
    {
        // Whether c's stack or one region of its task answers both a read and a write across
        // [ptr, ptr + len), no region denying the write. True answers the same for any shorter length.
        [[gnu::hot]]
        bool one_region_reads_and_writes(Thread const* c, uintptr_t ptr, size_t len)
        {
            uintptr_t const end = ptr + len;
            if (c == nullptr or end < ptr)
            {
                return false;
            }
            bool held = stack_holds(c, ptr, end);
            for (arch_mpu_region const& r : thread_regions(c))
            {
                if (region_denies_write(r, ptr, end))
                {
                    return false;
                }
                if (region_holds(r, ptr, end, ARCH_MPU_R | ARCH_MPU_W))
                {
                    held = true;
                }
            }
            return held;
        }
    }
#endif

    [[gnu::hot]]
    bool user_readable_and_writable_ok(uintptr_t ptr, size_t read_len, size_t write_len)
    {
#if not KICKOS_HAVE_ASPACE
        size_t longer = read_len;
        if (write_len > longer)
        {
            longer = write_len;
        }
        // The common buffer in one walk of the set. A no decides nothing: the two halves may
        // come from different regions, or from the image's static extents.
        if (one_region_reads_and_writes(sched::current(), ptr, longer))
        {
            return true;
        }
#endif
        return user_readable_ok(ptr, read_len) and user_writable_ok(ptr, write_len);
    }

    namespace
    {
#if KICKOS_HAVE_ASPACE
        size_t granule_chunk(uintptr_t va, size_t left)
        {
            size_t const g = arch_aspace_granule();
            size_t const room = g - static_cast<size_t>(va & static_cast<uintptr_t>(g - 1u));
            if (room < left)
            {
                return room;
            }
            return left;
        }

        // A core that never installed `space` is outside its edits' rendezvous: only the kernel
        // lock keeps the frame of its alias from being freed.
        void alias_admitted(UserOwner space)
        {
#if KICKOS_KERNEL_CORES > 1 and KICKOS_DEBUG
            KICKOS_DEBUG_ASSERT(space == nullptr or arch_kernel_lock_held() != 0
                                or space == user_space_of(sched::current()));
#else
            (void)space;
#endif
        }
#elif KICKOS_ARCH_ARENA_DCACHE
        // Whether [a, a + n) meets a non-cacheable region of the owner's task, which the kernel
        // reaches through the cacheable background map whenever that set is not the one loaded.
        bool region_uncached(UserOwner owner, uintptr_t a, size_t n)
        {
            if (owner == nullptr)
            {
                return false;
            }
            uintptr_t const last = a + n - 1u;
            for (arch_mpu_region const& r : thread_regions(owner))
            {
                if ((r.attr & (ARCH_MPU_NOCACHE | ARCH_MPU_DEV)) == ARCH_MPU_NOCACHE
                    and r.size != 0 and a <= r.base + (r.size - 1u) and r.base <= last)
                {
                    return true;
                }
            }
            return false;
        }
#endif

#if not KICKOS_ALIAS_DCACHE
        // The kernel reaches user memory with the type the user maps it, so nothing is owed.
        void alias_sync(void const*, size_t) {}
#endif

#if KICKOS_HAVE_ASPACE or KICKOS_ALIAS_DCACHE
        // The dropping ahead of the write is owed too: a partial-line write merges into a stale
        // line, and the clean after it writes the stale bytes back.
        void chunk_copy(void* d, bool d_uncached, void const* s, bool s_uncached, size_t n)
        {
            if (s_uncached)
            {
                alias_sync(s, n);
            }
            if (d_uncached)
            {
                alias_sync(d, n);
            }
            kmemcpy(d, s, n);
            if (d_uncached)
            {
                alias_sync(d, n);
            }
        }
#endif

        // Acquire each granule separately and hold both ends during the copy.
        // Failure leaves the already-copied prefix in place.
        [[gnu::hot]]
        bool access_copy(UserOwner dspace, uintptr_t dst, UserOwner sspace, uintptr_t src,
                         size_t n)
        {
#if KICKOS_HAVE_ASPACE
            alias_admitted(dspace);
            alias_admitted(sspace);
            while (n != 0)
            {
                size_t chunk = n;
                void* d = reinterpret_cast<void*>(dst);
                bool d_uncached = false;
                if (dspace != nullptr)
                {
                    d = arch_aspace_acquire(dspace, dst, ARCH_ASPACE_WRITE, &d_uncached, nullptr);
                    if (d == nullptr)
                    {
                        return false;
                    }
                    chunk = granule_chunk(dst, chunk);
                }
                void const* s = reinterpret_cast<void const*>(src);
                bool s_uncached = false;
                if (sspace != nullptr)
                {
                    s = arch_aspace_acquire(sspace, src, ARCH_ASPACE_READ, &s_uncached, nullptr);
                    if (s == nullptr)
                    {
                        if (dspace != nullptr)
                        {
                            arch_aspace_release(dspace, dst);
                        }
                        return false;
                    }
                    chunk = granule_chunk(src, chunk);
                }
                chunk_copy(d, d_uncached, s, s_uncached, chunk);
                if (sspace != nullptr)
                {
                    arch_aspace_release(sspace, src);
                }
                if (dspace != nullptr)
                {
                    arch_aspace_release(dspace, dst);
                }
                dst += chunk;
                src += chunk;
                n -= chunk;
            }
            return true;
#elif KICKOS_ARCH_ARENA_DCACHE
            if (n != 0)
            {
                chunk_copy(reinterpret_cast<void*>(dst), region_uncached(dspace, dst, n),
                           reinterpret_cast<void const*>(src), region_uncached(sspace, src, n),
                           n);
            }
            return true;
#else
            (void)dspace;
            (void)sspace;
            kmemcpy(reinterpret_cast<void*>(dst), reinterpret_cast<void const*>(src), n);
            return true;
#endif
        }
    }

#if KICKOS_ALIAS_DCACHE
    void alias_sync(void const* p, size_t n)
    {
        arch_dcache_invalidate(const_cast<void*>(p), n);
    }
#endif

#if KICKOS_ARCH_ARENA_DCACHE and not KICKOS_HAVE_ASPACE
    void grant_sync(MpuSet const* held, uintptr_t base, size_t size, uint32_t attr)
    {
        if ((attr & ARCH_MPU_DEV) != 0)
        {
            return;
        }
        bool const nocache = (attr & ARCH_MPU_NOCACHE) != 0;
        bool owed = nocache or ram_owner_sync_owed(base, size);
        if (not owed and held != nullptr)
        {
            for (arch_mpu_region const& r : *held)
            {
                if (r.base == base and r.size == size
                    and (r.attr & (ARCH_MPU_NOCACHE | ARCH_MPU_DEV)) == ARCH_MPU_NOCACHE)
                {
                    owed = true;
                }
            }
        }
        if (owed)
        {
            alias_sync(reinterpret_cast<void const*>(base), size);
        }
        ram_owner_set_sync_owed(base, size, nocache);
    }
#endif

#if KICKOS_HAVE_ASPACE
    [[gnu::hot]]
    UserOwner user_space_of(Thread const* t)
    {
        return domain_space(thread_domain(t));
    }
#elif KICKOS_ARCH_ARENA_DCACHE
    UserOwner user_space_of(Thread const* t)
    {
        return t;
    }
#endif

#if KICKOS_HAVE_ASPACE or KICKOS_ARCH_ARENA_DCACHE
    [[gnu::hot]]
    UserOwner ipc_buf_space(Thread const* t)
    {
        if (t == nullptr)
        {
            return nullptr;
        }
        if (t->call_frame_parked != 0)
        {
            return nullptr; // the fastpath's park: ipc.buf is the caller's saved trap frame
        }
        return user_space_of(t);
    }
#endif

    // kdst is kernel storage and usrc is user memory, so the two ends are disjoint by
    // construction.
    [[gnu::hot]]
    bool kaccess_from_user(void* kdst, UserOwner sspace, uintptr_t usrc, size_t n)
    {
        return access_copy(nullptr, reinterpret_cast<uintptr_t>(kdst), sspace, usrc, n);
    }

    // ksrc is kernel storage, udst is user memory: disjoint for the same reason.
    [[gnu::hot]]
    bool kaccess_to_user(UserOwner dspace, uintptr_t udst, void const* ksrc, size_t n)
    {
        if (not kstore_admitted(udst, n))
        {
            return false;
        }
        return access_copy(dspace, udst, nullptr, reinterpret_cast<uintptr_t>(ksrc), n);
    }

    // Copy one aligned pointer-sized word with one acquire. It cannot cross
    // a granule boundary. Use memcpy to preserve effective-type rules (reent.h).
    bool kaccess_word_to_user(UserOwner dspace, uintptr_t udst, void const* kword)
    {
#if KICKOS_HAVE_ASPACE
        alias_admitted(dspace);
#endif
        if ((udst & static_cast<uintptr_t>(sizeof(void*) - 1u)) != 0
            or not kstore_admitted(udst, sizeof(void*)))
        {
            return false;
        }
        void* d = reinterpret_cast<void*>(udst);
        bool uncached = false;
#if KICKOS_HAVE_ASPACE
        if (dspace != nullptr)
        {
            d = arch_aspace_acquire(dspace, udst, ARCH_ASPACE_WRITE, &uncached, nullptr);
            if (d == nullptr)
            {
                return false;
            }
        }
#elif KICKOS_ARCH_ARENA_DCACHE
        uncached = region_uncached(dspace, udst, sizeof(void*));
#else
        (void)dspace;
#endif
        if (uncached)
        {
            alias_sync(d, sizeof(void*));
        }
        __builtin_memcpy(__builtin_assume_aligned(d, sizeof(void*)),
                         __builtin_assume_aligned(kword, sizeof(void*)), sizeof(void*));
        if (uncached)
        {
            alias_sync(d, sizeof(void*));
        }
#if KICKOS_HAVE_ASPACE
        if (dspace != nullptr)
        {
            arch_aspace_release(dspace, udst);
        }
#endif
        return true;
    }

#if KICKOS_HAVE_ASPACE
    uint32_t* kaccess_word_get(WordRef const& w)
    {
        alias_admitted(w.space);
        if ((w.va & (sizeof(uint32_t) - 1u)) != 0 or w.space == nullptr)
        {
            return nullptr;
        }
        bool uncached = false;
        void* const p = arch_aspace_acquire(w.space, w.va, ARCH_ASPACE_WRITE, &uncached, nullptr);
        // A cacheable alias of an uncached word cannot be compared and swapped atomically.
        if (p != nullptr and uncached)
        {
            arch_aspace_release(w.space, w.va);
            return nullptr;
        }
        return static_cast<uint32_t*>(p);
    }

    [[gnu::hot]]
    void kaccess_word_put(WordRef const& w)
    {
        alias_admitted(w.space);
        arch_aspace_release(w.space, w.va);
    }
#endif

    // Compare overlap only within the same space, which is every pair where the backend does
    // not translate. Return failure rather than asserting: user code can request overlap, and
    // fault reporting uses this path.
    [[gnu::hot]]
    bool ep_copy(UserOwner dspace, uintptr_t dst, UserOwner sspace, uintptr_t src, size_t n)
    {
        bool one_space = true;
#if KICKOS_HAVE_ASPACE
        one_space = dspace == sspace;
#endif
        if ((one_space and dst + n > src and src + n > dst) or not kstore_admitted(dst, n))
        {
            return false;
        }
        return access_copy(dspace, dst, sspace, src, n);
    }

    // `out` == 0 is an info-less recv, which answers true. KOS_REPLY_NONE marks a plain send
    // and an address a call.
    [[gnu::hot]]
    bool write_recv_info(UserOwner ospace, uintptr_t out, uint32_t badge, kos_reply_t reply_to)
    {
        if (out == 0)
        {
            return true;
        }
        kos_recv_info info;
        info.reply_to = reply_to;
        info.badge = badge;
        info.rsv0 = 0u;
        return kaccess_to_user(ospace, out, &info, sizeof(info));
    }
#if KICKOS_HAVE_ASPACE
    namespace
    {
        // The empty run and the frames it takes once cleared, both the caller's record's until
        // frame_create_finish.
        int frame_create_stage(Thread* c, size_t bytes, Held)
        {
            Domain* const d = thread_domain(c);
            VirtualRanges const* const ranges = domain_ranges(d);
            size_t const g = arch_aspace_granule();
            if (domain_space(d) == nullptr or ranges == nullptr or bytes == 0
                or bytes > SIZE_MAX - (g - 1u) or (bytes + g - 1u) / g > VR_MAX_PAGES)
            {
                return -KOS_EINVAL;
            }
            uint32_t const pages = static_cast<uint32_t>((bytes + g - 1u) / g);
            if (not task_admit(c->task, BudgetKind::FRAME_RUNS, 1)
                or not task_admit(c->task, BudgetKind::PAGES, pages))
            {
                return -KOS_EAGAIN;
            }
            int const obj = frame_run_create_empty(c->task);
            if (obj == FRAME_RUN_NONE)
            {
                return -KOS_ENOMEM;
            }
            int rc = 0;
            if (cap_run_peek_free(c->task->caps.free_head) == KCAP_NO_SLOT)
            {
                rc = -KOS_EMFILE;
            }
            else if (aspace_reserve_stage(ranges, bytes, PresyncStage::CLEAR) == 0)
            {
                rc = -KOS_ENOMEM;
            }
            if (rc != 0)
            {
                frame_run_release(obj); // empty: frees the slot and no frame
                return rc;
            }
            presync_record()->minting = static_cast<uint32_t>(obj) + 1u;
            return 0;
        }

        // The capability last, on a whole run: a sibling reaches it as soon as the lock is released,
        // and may have taken the last slot meanwhile.
        int frame_create_finish(Thread* c, uint32_t* cap)
        {
            PresyncRecord* const r = presync_record();
            int const obj = static_cast<int>(r->minting - 1u);
            r->minting = 0;
            int rc = -KOS_ENOMEM; // not cleared
            if (r->staged_full)
            {
                rc = cap_install(c, obj, CapType::CAP_FRAME, CAP_TRANSFER, cap);
            }
            if (rc != 0)
            {
                frame_run_release(obj);
                return rc;
            }
            bool const filled = aspace_reserve_run(obj);
            KICKOS_ASSERT(filled);
            return 0;
        }
    }

    int frame_create_call(uintptr_t bytes, uint32_t* out_cap)
    {
        Thread* const c = sched::current();
        *out_cap = KCAP_INVALID;
        int rc = 0;
        {
            IrqLock lock;
            rc = frame_create_stage(c, static_cast<size_t>(bytes), lock);
        }
        if (rc == 0)
        {
            presync_run();
            IrqLock lock;
            rc = frame_create_finish(c, out_cap);
        }
        presync_release(rc == 0);
        return rc;
    }

    int aspace_self_call(uint32_t* out_cap)
    {
        IrqLock lock;
        Thread* const c = sched::current();
        return cap_install(c, domain_handle(thread_domain(c)), CapType::CAP_ASPACE, CAP_TRANSFER,
                           out_cap);
    }

    int mem_count_call(uint32_t which, uint32_t* out)
    {
        Thread* const c = sched::current();
        if (not cap_check_authority(c, AUTH_MEMORY))
        {
            return -KOS_EPERM;
        }
        size_t count = 0;
        {
            IrqLock lock;
            if (which == KOS_MEM_FRAMES_FREE)
            {
                count = frame_pool_free();
            }
            else if (which == KOS_MEM_SPACES_HELD)
            {
                count = domain_spaces_held();
            }
            else if (which == KOS_MEM_RANGES_FREE)
            {
                VirtualRanges const* const ranges = domain_ranges(thread_domain(c));
                if (ranges == nullptr)
                {
                    return -KOS_EINVAL;
                }
                count = VirtualRanges::capacity() - ranges->count();
            }
            else if (which == KOS_MEM_TABLES_HELD)
            {
                count = frame_pool_tables();
            }
            else
            {
                return -KOS_EINVAL;
            }
        }
        KICKOS_DEBUG_ASSERT(count <= UINT32_MAX);
        *out = static_cast<uint32_t>(count);
        return 0;
    }
#endif
}
