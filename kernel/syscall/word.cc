// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Whether a thread may name a word of user memory, and what it names.

#include <kickos/ampshare.h>
#include <kickos/arch/arch.h>
#include <kickos/aspace.h>
#include <kickos/domain.h>
#include <kickos/mpuset.h>
#include <kickos/thread.h>
#include <kickos/vrange.h>
#include <kickos/word.h>

#include <kickos/sys/errno.h>

#include <stddef.h>
#include <stdint.h>

#include "syscall_internal.h"

namespace kickos
{
    namespace
    {
#if KICKOS_HAVE_ASPACE
        // The walk that names the frame also reaches it: *word is the held alias, null with
        // nothing held where the page cannot be reached.
        int word_key(Thread const* c, uintptr_t va, arch_phys_addr_t* key, UserOwner* owner,
                     uint32_t** word)
        {
            Domain const* const d = thread_domain(c);
            struct arch_aspace* const space = domain_space(d);
            VirtualRanges const* const ranges = domain_ranges(d);
            if (space == nullptr or ranges == nullptr)
            {
                return -KOS_EFAULT;
            }
            size_t const g = arch_aspace_granule();
            VirtualRange const* const e = ranges->find(va, sizeof(uint32_t));
            // Ahead of the write check, which a device range never answers.
            if (e != nullptr and e->memtype == static_cast<uint8_t>(ARCH_MAP_DEVICE))
            {
                return -KOS_EINVAL;
            }
            bool writable = thread_writable_found(c, va, sizeof(uint32_t), e);
            // Stacks are mapped task-wide and never granted; the range's first granule is the
            // guard.
            if (not writable and e != nullptr and (e->flags & VR_USTACK) != 0
                and va - e->base >= g)
            {
                writable = true;
            }
            if (not writable or e == nullptr)
            {
                return -KOS_EFAULT;
            }
            bool uncached = false;
            arch_phys_addr_t frame = 0;
            void* const p = arch_aspace_acquire(space, va, ARCH_ASPACE_WRITE, &uncached, &frame);
            *word = static_cast<uint32_t*>(p);
            // A cacheable alias of an uncached word cannot be compared and swapped atomically.
            if (p != nullptr and uncached)
            {
                arch_aspace_release(space, va);
                *word = nullptr;
            }
            arch_phys_addr_t const at = frame + (va & static_cast<uintptr_t>(g - 1u));
            int rc = 0;
            if (frame == 0)
            {
                rc = -KOS_EFAULT;
            }
            else if (e->memtype != static_cast<uint8_t>(ARCH_MAP_NORMAL))
            {
                rc = -KOS_EINVAL;
            }
#if KICKOS_AMP_SHARE
            else if (amp_share_meets(at, at + sizeof(uint32_t)))
            {
                rc = -KOS_EINVAL;
            }
#endif
            if (rc != 0 and *word != nullptr)
            {
                arch_aspace_release(space, va);
                *word = nullptr;
            }
            *key = at;
            *owner = space;
            return rc;
        }
#else
#if KICKOS_ARCH_SIM
        // The host's own heap and the host blocks standing in for small stacks lie outside the
        // arena and outside the image, where every thread writes.
        bool word_on_host(uintptr_t va)
        {
            uintptr_t const arena = arch_ram_base();
            return va < arena or va - arena >= arch_ram_size();
        }
#endif

#if KICKOS_MEMORY_ENFORCED
        bool word_writable(Thread const* t, uintptr_t va)
        {
#if KICKOS_ARCH_SIM
            if (word_on_host(va))
            {
                return true;
            }
#endif
            return thread_writable_ok(t, va, sizeof(uint32_t));
        }
#endif

        int word_key(Thread const* c, uintptr_t va, arch_phys_addr_t* key, UserOwner* owner,
                     uint32_t** word)
        {
            WordReach const reach = thread_word_reach(c, va);
            // Ahead of the write check, which a device region never answers.
            if (reach.device)
            {
                return -KOS_EINVAL;
            }
            bool writable = reach.writable;
#if KICKOS_ARCH_SIM
            writable = writable or word_on_host(va);
#endif
            if (not writable)
            {
                return -KOS_EFAULT;
            }
            if (reach.uncached)
            {
                return -KOS_EINVAL;
            }
#if KICKOS_AMP_SHARE
            if (amp_share_meets(va, va + sizeof(uint32_t)))
            {
                return -KOS_EINVAL;
            }
#endif
            *key = va;
            *owner = user_space_of(c);
            *word = reinterpret_cast<uint32_t*>(va);
            return 0;
        }
#endif

        [[gnu::hot]]
        int word_name(Thread const* c, uintptr_t va, WordRef* out, uint32_t** word)
        {
            *word = nullptr;
            if ((va & (sizeof(uint32_t) - 1u)) != 0)
            {
                return -KOS_EINVAL;
            }
            if (c == nullptr)
            {
                return -KOS_EFAULT;
            }
            arch_phys_addr_t key = 0;
            UserOwner owner = nullptr;
            int const rc = word_key(c, va, &key, &owner, word);
            if (rc != 0)
            {
                return rc;
            }
            out->key = key;
            out->space = owner;
            out->va = va;
            return 0;
        }
    }

    int word_ref(Thread const* c, uintptr_t va, WordRef* out)
    {
        uint32_t* word = nullptr;
        int const rc = word_name(c, va, out, &word);
#if KICKOS_HAVE_ASPACE
        if (word != nullptr)
        {
            kaccess_word_put(*out);
        }
#endif
        return rc;
    }

    [[gnu::hot]]
    int word_open(Thread const* c, uintptr_t va, WordRef* out, uint32_t** word)
    {
        int const rc = word_name(c, va, out, word);
        if (rc == 0 and *word == nullptr)
        {
            return -KOS_EFAULT;
        }
        return rc;
    }

    WordRef word_ref_parked(Thread const* w, arch_phys_addr_t key)
    {
        WordRef r;
        r.key = key;
        r.space = user_space_of(w);
        r.va = w->wait_va;
        return r;
    }

    bool word_could_hold(Thread const* t, WordRef const& w)
    {
        if (t == nullptr)
        {
            return false;
        }
#if KICKOS_HAVE_ASPACE
        Domain const* const d = thread_domain(t);
        struct arch_aspace* const space = domain_space(d);
        if (space == nullptr)
        {
            return false;
        }
        if (space == w.space)
        {
            return true;
        }
        return aspace_maps_writable(space, domain_ranges(d), w.key);
#elif KICKOS_MEMORY_ENFORCED
        // Never narrower than the hardware: a set is applied only when every overlap decides as
        // read_only_overlaps does (mpu_overlap_expressible, at spawn, boot and self-grant).
        return word_writable(t, w.va);
#else
        (void)w;
        return true;
#endif
    }
}
