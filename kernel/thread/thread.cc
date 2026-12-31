// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include <kickos/kernel.h>
#include <kickos/ampshare.h>
#include <kickos/aspace.h>
#include <kickos/instance_local.h>
#include <kickos/sched.h>
#include <kickos/debug.h> // KICKOS_DEBUG_ASSERT
#include <kickos/domain.h>
#include <kickos/grant.h>
#include <kickos/image.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kruntime.h>
#include <kickos/ramown.h>
#include <kickos/task.h>
#include <kickos/reent.h>
#include <kickos/sync.h>
#include <kickos/tls.h>

namespace kickos
{
    namespace
    {
        // The first call returns 0, which idle takes. The wrap goes back to 1, never to 0,
        // and skips KICKOS_TID_NONE, so neither sentinel is ever reissued.
        uint16_t assign_thread_id()
        {
            IrqLock lock;
            Kernel& k = kernel();
            uint16_t id = k.next_tid;
            uint32_t n = static_cast<uint32_t>(k.next_tid) + 1u;
            if (n >= KICKOS_TID_NONE)
            {
                n = 1u;
            }
            k.next_tid = static_cast<uint16_t>(n);
            return id;
        }

#if KICKOS_KERNEL_STACKS
        // Word 0 is the slot's low end, the last word an overflow reaches. 'K','C','A','N'.
        constexpr uint32_t KSTACK_CANARY = 0x4B43414Eu;
        // Every word above the canary, laid once at init. 'K','S','F','L'.
        constexpr uint32_t KSTACK_FILL = 0x4B53464Cu;

        static_assert(KICKOS_KERNEL_STACK_SIZE % sizeof(uint32_t) == 0,
                      "KICKOS_KERNEL_STACK_SIZE must be a whole number of 32-bit words, or "
                      "the canary and the high-water scan would run off the block");
        constexpr size_t KSTACK_WORDS = KICKOS_KERNEL_STACK_SIZE / sizeof(uint32_t);
        static_assert(KSTACK_WORDS >= 2, "KICKOS_KERNEL_STACK_SIZE holds only the canary");

        // The pools' storage, kernel .bss below __kickos_ram_start, so Rule 7 keeps every RAM
        // grant clear of it and the arch's stack alignment is all these need. Per instance.
        unsigned char* kstack_block(int index)
        {
            return pool_local(kickos_kernel_pools.kstacks) + static_cast<size_t>(index) * KICKOS_KERNEL_STACK_SIZE;
        }

        uint32_t* kstack_words(int index)
        {
            KICKOS_ASSERT(index >= 0 and index < kickos_kernel_pools.thread_slots);
            return reinterpret_cast<uint32_t*>(kstack_block(index));
        }
#endif
    }

#if KICKOS_KERNEL_STACKS
    [[gnu::hot]]
    void kstack_arm(int index)
    {
        uint32_t* const w = kstack_words(index);
        // The fill has no reader in the image: the depth a slot reached is read off a memory
        // dump, where the boundary between fill and written words is the measurement.
        w[0] = KSTACK_CANARY;
        for (size_t i = 1; i < KSTACK_WORDS; i++)
        {
            w[i] = KSTACK_FILL;
        }
    }

    bool kstack_canary_intact(int index)
    {
        return kstack_words(index)[0] == KSTACK_CANARY;
    }

#if defined(KICKOS_WITNESS_KSTACK) && KICKOS_WITNESS_KSTACK
    // A run of written words that happen to equal KSTACK_FILL at the boundary reads shallow, so
    // this under-reports and never over-reports.
    size_t kstack_high_water(int index)
    {
        // Never through kstack_words: that asserts, an assert reaches kpanic, and kpanic
        // reads this. An out-of-range slot answers 0 rather than recursing.
        if (index < 0 or index >= kickos_kernel_pools.thread_slots)
        {
            return 0;
        }
        uint32_t const* const w = reinterpret_cast<uint32_t const*>(kstack_block(index));
        size_t i = 1;
        while (i < KSTACK_WORDS and w[i] == KSTACK_FILL)
        {
            i++;
        }
        return (KSTACK_WORDS - i) * sizeof(uint32_t);
    }
#endif
#endif

    namespace
    {
        // Whether `t` holds a device window over [base, base + size), matched on RANGES and not on
        // region slots, so equal, containing and straddling requests all refuse while an adjacent
        // window stays admissible. A task holds its windows from its create until its last thread
        // lets go of them, before its death is reported. Check and commit both sit inside the
        // create's one IrqLock hold.
        bool holds_dev_window(Task const& t, uintptr_t base, size_t size)
        {
            uintptr_t const last = base + size - 1u;
            for (arch_mpu_region const& r : t.set)
            {
                if ((r.attr & ARCH_MPU_DEV) != 0
                    and grant_ranges_overlap(base, last, r.base, r.base + r.size - 1u))
                {
                    return true;
                }
            }
            return false;
        }
    }

    bool dev_window_held_by(uintptr_t base, size_t size, Task const* t)
    {
        return t != nullptr and holds_dev_window(*t, base, size);
    }

    bool dev_window_free(uintptr_t base, size_t size)
    {
        for (Task const& t : kernel().tasks())
        {
            if (holds_dev_window(t, base, size))
            {
                return false;
            }
        }
        return true;
    }

    namespace
    {
        // The bytes a stack's own region covers, 0 for none.
        size_t stack_extent(size_t stack_size)
        {
            if (stack_size == 0)
            {
                return 0;
            }
            return arch_ram_region_size(stack_size);
        }
    }

    bool memory_type_free(uintptr_t base, size_t size, uint32_t attr, Task const* except)
    {
        uintptr_t const last = base + size - 1u;
#if KICKOS_AMP_SHARE
        if (amp_share_meets(base, static_cast<uint64_t>(last) + 1u)
            and ((attr & ARCH_MPU_NOCACHE) != 0) != AMP_SHARE_UNCACHED)
        {
            return false;
        }
#endif
        Kernel& k = kernel();
        // A task holds its data region with no member yet, so the held domains are asked too.
        // The kernel's own spans the arena and maps nothing for a task.
        for (Domain const& dom : k.domains())
        {
            if (dom.privileged or (dom.refcount == 0 and not dom.immortal))
            {
                continue;
            }
            for (size_t i = 0; i < domain_region_count(&dom); i++)
            {
                arch_mpu_region const* const r = domain_region_at(&dom, i);
                if (((r->attr ^ attr) & ARCH_MPU_NOCACHE) != 0
                    and grant_ranges_overlap(base, last, r->base, r->base + r->size - 1u))
                {
                    return false;
                }
            }
        }
        for (Task const& t : k.tasks())
        {
            if (&t == except or t.domain == domain_kernel())
            {
                continue;
            }
            for (arch_mpu_region const& r : t.set)
            {
                if ((r.attr & (ARCH_MPU_DEV | ARCH_MPU_X)) == 0
                    and ((r.attr ^ attr) & ARCH_MPU_NOCACHE) != 0
                    and grant_ranges_overlap(base, last, r.base, r.base + r.size - 1u))
                {
                    return false;
                }
            }
        }
        // Every stack is cacheable, those of `except` too.
        for (int i = 0; (attr & ARCH_MPU_NOCACHE) != 0 and i < k.threads.next; i++)
        {
            Thread const& t = k.threads.slots()[i];
            if (t.state == ThreadState::EXITED or t.stack_size == 0)
            {
                continue;
            }
            uintptr_t const stack = reinterpret_cast<uintptr_t>(t.stack_base);
            if (grant_ranges_overlap(base, last, stack,
                                     stack + stack_extent(t.stack_size) - 1u))
            {
                return false;
            }
        }
        return true;
    }

#if KICKOS_ARCH_HAS_PORTS
    static_assert(KICKOS_MAX_THREAD_WINDOWS <= KICKOS_ARCH_PORT_RANGES,
                  "a task's full window list would not fit its port set");
    static_assert(KICKOS_MAX_THREAD_WINDOWS <= 4 and KICKOS_ARCH_PORT_RANGES <= 4,
                  "arch_port_set::places holds each range's place in two bits");

    bool port_aperture_ok(uintptr_t base, size_t count)
    {
        for (struct arch_reserved_block const& a : arch_port_apertures())
        {
            if (base >= a.base and base + count <= a.base + a.size)
            {
                return true;
            }
        }
        return false;
    }

    bool port_window_free(uintptr_t base, size_t count)
    {
        uintptr_t const last = base + count - 1u;
        for (Task const& t : kernel().tasks())
        {
            for (uint8_t r = 0; r < t.ports.count; r++)
            {
                if (grant_ranges_overlap(base, last, t.ports.range[r].base, t.ports.range[r].last))
                {
                    return false;
                }
            }
        }
        return true;
    }
#endif

    uint32_t window_memory_attr(uint8_t flags)
    {
        uint32_t attr = ARCH_MPU_R | ARCH_MPU_W;
        if ((flags & KOS_WINDOW_RO) != 0)
        {
            attr = ARCH_MPU_R;
        }
        if ((flags & KOS_WINDOW_UNCACHED) != 0)
        {
            attr = attr | ARCH_MPU_NOCACHE;
        }
        return attr;
    }

    // Code (unless the unit holds it apart), static data and the task's shared block come first.
#if not KICKOS_HAVE_ASPACE
#ifdef ARCH_MPU_CODE_WINDOW_FIXED
    static_assert(KICKOS_MAX_THREAD_WINDOWS + 2 <= KICKOS_TASK_REGIONS,
#else
    static_assert(KICKOS_MAX_THREAD_WINDOWS + 3 <= KICKOS_TASK_REGIONS,
#endif
                  "a task's full window list would not fit its region set");
#endif

    void task_window_seat(Task* t, kos_window const& w, uint8_t place)
    {
        if (w.kind == KOS_WINDOW_PORTS)
        {
#if KICKOS_ARCH_HAS_PORTS
            struct arch_port_set& p = t->ports;
            p.range[p.count].base = static_cast<uint16_t>(w.base);
            p.range[p.count].last = static_cast<uint16_t>(w.base + w.size - 1u);
            p.places = static_cast<uint8_t>(p.places | ((place & 3u) << (2u * p.count)));
            p.count++;
#endif
            return;
        }
        // A device window is exact, NEVER rounded: rounding would over-grant the neighbouring
        // registers. A memory window takes the extent kos_ram_alloc reserved.
        size_t size = w.size;
        uint32_t rights = ARCH_MPU_R | ARCH_MPU_W | ARCH_MPU_DEV;
        if (w.kind == KOS_WINDOW_MEMORY)
        {
#if KICKOS_HAVE_ASPACE
            return; // its record is its mapping in the range list
#else
            size = ram_grant_extent(w.size);
            rights = window_memory_attr(w.flags);
            grant_sync(nullptr, w.base, size, rights);
#endif
        }
        bool const seated = t->set.add_window(w.base, size, rights, place, w.flags);
        KICKOS_ASSERT(seated);
    }

#if not KICKOS_HAVE_ASPACE
    int ram_region_admit(Thread const* granter, uintptr_t base, size_t size, uint32_t attr,
                         RamAdmit how)
    {
        if (not grant_nocache_admissible(attr))
        {
            return -KOS_ENOTSUP;
        }
        // Admitted at the extent the grant commits: rounded up after admission, it could cover
        // a neighbour the request did not. PMSAv7's MPU_RBAR masks the base down to the region
        // size, so an unaligned base would start the window below what was named.
        size_t const rsz = ram_grant_extent(size);
        if (not ram_grant_shaped(base, rsz))
        {
            return -KOS_EINVAL;
        }
        // Rule 7 bounds the arena, not who inside it reserved what: a sibling task's block is
        // in-arena too.
        if (not grant_region_admissible(base, rsz, attr)
            or not ram_owner_nameable(granter->task, base, size))
        {
            return -KOS_EPERM;
        }
        Task const* except = nullptr;
        if (how == RAM_ADMIT_SELF)
        {
            except = granter->task;
        }
        if (not memory_type_free(base, rsz, attr, except))
        {
            return -KOS_EBUSY;
        }
        return 0;
    }

    int ram_stack_admit(Thread const* granter, uintptr_t base, size_t size)
    {
#if KICKOS_AMP_SHARE
        if (amp_share_meets(base, static_cast<uint64_t>(base) + ram_grant_extent(size)))
        {
            return -KOS_EPERM;
        }
#endif
        return ram_region_admit(granter, base, size, ARCH_MPU_R | ARCH_MPU_W, RAM_ADMIT_GRANT);
    }

    int task_self_grant(Thread* c, uintptr_t base, size_t size, uint32_t attr, Held held)
    {
        int const arc = ram_region_admit(c, base, size, attr, RAM_ADMIT_SELF);
        if (arc != 0)
        {
            return arc;
        }
        MpuSet& set = c->task->set;
        size_t const rsz = ram_grant_extent(size);
#if KICKOS_MEMORY_ENFORCED and KICKOS_REGION_UNIT
        if (not set.retyping_expressible(base, rsz, attr))
        {
            return -KOS_EINVAL;
        }
        arch_mpu_region const r = {base, rsz, attr};
        for (ListNode* n = c->task->members.head; n != nullptr; n = n->next)
        {
            Thread const* const m = KICKOS_CONTAINER_OF(n, Thread, member);
            if (not set.admits_stack_beside(reinterpret_cast<uintptr_t>(m->stack_base),
                                            stack_extent(m->stack_size), r))
            {
                return -KOS_EINVAL;
            }
        }
#endif
        if (not set.has_room(base, rsz))
        {
            return -KOS_ENOMEM;
        }
        // Nothing refuses from here on.
        grant_sync(&set, base, rsz, attr);
        // Retyped in place: two overlapping descriptors of one block would conflict.
        bool const seated = set.add_enforced_retyping(base, rsz, attr);
        KICKOS_ASSERT(seated);
#if KICKOS_REGION_UNIT
        for (ListNode* n = c->task->members.head; n != nullptr; n = n->next)
        {
            thread_stack_seat(KICKOS_CONTAINER_OF(n, Thread, member));
        }
        // Must be effective BEFORE the return: the caller's next instruction may
        // dereference the region, and on a deferred-switch arch apply() only STASHES.
        // apply_now and NOT apply plus commit: a switch to another thread may already be
        // pended, and the pair would leave its epilogue the caller's image to program.
        set.apply_now(&c->stack_slot);
#endif
        // Last: it can switch.
        if ((attr & ARCH_MPU_NOCACHE) != 0)
        {
            word_reach_lost(c->task, base, rsz, held);
        }
        return 0;
    }
#endif

#if KICKOS_REGION_UNIT
    void thread_stack_seat(Thread* t)
    {
        t->task->set.encode_stack(reinterpret_cast<uintptr_t>(t->stack_base),
                                  stack_extent(t->stack_size), &t->stack_slot);
    }
#endif

    // idle/root only, and neither can fail here: no grant is requested and both are among the
    // first task-pool slots, so derr is never set.
    static Task* thread_task_resolve(ThreadAttr const& attr)
    {
        int derr = 0;
        uint32_t caller = 0;
        if (attr.privileged)
        {
            caller |= DOM_CALLER_PRIVILEGED;
        }
        return task_for(caller, &derr);
    }

    void thread_create(Thread* t, void (*entry)(void*), void* arg,
                       void* stack_base, size_t stack_size, ThreadAttr const& attr)
    {
#if KICKOS_KERNEL_CORES > 1
        uint8_t const reseat_owed = t->reseat_owed;
#endif
        kos_reply_t const call_id = t->call_id;
        kmemset(t, 0, sizeof(*t));
#if KICKOS_KERNEL_CORES > 1
        t->reseat_owed = reseat_owed;
#endif
#if KICKOS_HAVE_ASPACE
        presync_fresh(t);
#endif
        t->spawner_tag = attr.spawner_tag;
        t->id = assign_thread_id();
        int const pslot = kernel().threads.index_of(t);
        if (pslot >= 0)
        {
            t->lock_id = kernel().threads.lock_id_for(pslot);
            t->call_id = call_id | static_cast<uint32_t>(pslot + 1);
            kernel().threads.child_link(attr.spawner_tag, pslot);
        }
        // attr.name does not outlive this call: copy, never alias.
        size_t ni = 0;
        if (attr.name != nullptr)
        {
            for (; ni + 1 < sizeof(t->name) and attr.name[ni] != '\0'; ++ni)
            {
                t->name[ni] = attr.name[ni];
            }
        }
        t->name[ni] = '\0';
        t->prio = attr.prio;
        t->base_prio = attr.prio;
        t->policy = attr.policy;
        t->quantum_ns = attr.quantum_ns;
        t->privileged = attr.privileged;
        t->state.to<ThreadState::INACTIVE>();
        t->stack_base = stack_base;
        t->stack_size = stack_size;
        t->kstack_owned = attr.kstack_owned;
        t->task_role = attr.task_role;

        // A reference on the task is held for the thread's lifetime and released at exit
        // (sched::exit_current).
        Task* tk = attr.task;
        if (tk == nullptr)
        {
            tk = thread_task_resolve(attr);
        }
        task_member_join(tk, t, pslot);
        task_ref(t->task);
#if KICKOS_KERNEL_CORES > 1
        // AFTER the task is resolved, which is what the default set is read from. idle and
        // root pass 0 and take it.
#if KICKOS_DEBUG
        // The store below is verbatim and nothing downstream re-checks it, so the precondition
        // the spawn boundary satisfies is asserted here rather than left to that one caller.
        uint32_t admitted = 0;
        KICKOS_DEBUG_ASSERT(attr.core_mask == 0
                            or (sched_admit_mask(attr.core_mask, task_core_set(t->task),
                                                 MaskBound::SUBSET, &admitted)
                                    == 0
                                and admitted == attr.core_mask));
#endif
        if (attr.core_mask == 0)
        {
            t->affinity = task_default_cores(t->task);
        }
        else
        {
            t->affinity = attr.core_mask;
        }
#endif

#if KICKOS_MEMORY_ENFORCED and KICKOS_REGION_UNIT
        // idle's and root's: no spawn judged them.
        if (not t->task->set.admits_stack(reinterpret_cast<uintptr_t>(stack_base),
                                          stack_extent(stack_size)))
        {
            kpanic(diag::kBootRegionsOverlap);
        }
#endif
#if KICKOS_REGION_UNIT
        thread_stack_seat(t);
#endif
#if KICKOS_ARCH_HAS_PORTS
        t->ctx.ports = &t->task->ports;
#endif
        if (not attr.privileged and stack_size != 0)
        {
            uintptr_t const stack = reinterpret_cast<uintptr_t>(stack_base);
            size_t const extent = arch_ram_region_size(stack_size);
            grant_sync(nullptr, stack, extent, ARCH_MPU_R | ARCH_MPU_W);
#if KICKOS_MEMORY_ENFORCED
            // Rule 7 backstop: no region may overlap a kernel-reserved block.
            KICKOS_ASSERT(not grant_hits_reserved(stack, extent));
#endif
        }

        // The carve comes off the low end of the thread's own stack, inside its region, and raising
        // stack_lo past it keeps the thread's SP out of its own libc state and thread_local storage.
        void* const carve_home = tls_carve(t, stack_base, stack_size);
        void* ustack = stack_base;
        size_t usize = stack_size;
        if (carve_home != nullptr)
        {
            size_t const carve = tls_carve_size(t);
            ustack = static_cast<unsigned char*>(stack_base) + carve;
            usize = stack_size - carve;
        }
#if KICKOS_KERNEL_STACKS
        // Seated before arch_context_init, which reads it: a backend may build the thread's
        // privileged return state on this block. The unconditional zero must precede the
        // seating, the TCB slab handing kernel_sp whatever it last held and no
        // arch_context_init touching the field, so a stale value would have a trusted entry
        // load a wild stack pointer.
        int const kslot = kernel().threads.index_of(t);
        t->ctx.kernel_sp = 0;
        if (kslot >= 0)
        {
            uintptr_t const top = reinterpret_cast<uintptr_t>(kstack_words(kslot))
                + KICKOS_KERNEL_STACK_SIZE;
            KICKOS_ASSERT((top & (KICKOS_STACK_ALIGN - 1u)) == 0);
            // A narrower field truncates a high-half block silently, and the entry then loads
            // an address in the low half.
            static_assert(sizeof(arch_context::kernel_sp) >= sizeof(uintptr_t),
                          "ctx.kernel_sp is loaded as an address by a trusted entry, so it must "
                          "be pointer-width on every arch that seats a block");
            t->ctx.kernel_sp = top;
        }
        // A backend may put an unprivileged thread's SPSR and ELR on this block; with no
        // block that state falls back to the thread's own stack, where a task sibling reaches
        // it.
        KICKOS_ASSERT(attr.privileged or t->ctx.kernel_sp != 0);
#endif
        void (*first)(void*) = entry;
#if KICKOS_HAVE_ASPACE
        // Every unprivileged thread, root's included, enters through its image's startup,
        // which runs once per space.
        if (not attr.privileged)
        {
            first = aspace_task_start(task_image(t->task));
        }
#endif
        // An unprivileged thread returns from its entry into its own image's exit path.
        image_thread_return_select(task_image(t->task));
        arch_context_init(&t->ctx, first, arg, ustack, usize - attr.arg_bytes, attr.privileged);
#if KICKOS_TLS and KICKOS_TLS_REGISTER
        // The TLS block sits directly below the stack, its pointer biased by the image's offset.
        {
            size_t const image = task_image(t->task);
            uintptr_t const block = reinterpret_cast<uintptr_t>(ustack) - tls_block_size(image);
            arch_context_tls(&t->ctx, tls_thread_pointer(image, block));
        }
#endif
#if KICKOS_HAVE_ASPACE
        if (not attr.privileged)
        {
            arch_context_second_arg(&t->ctx, reinterpret_cast<uintptr_t>(entry));
        }
#endif
        // Idle runs on the shared state, which is what every prime copies from.
        t->reent = reent_shared_state();
        if (carve_home != nullptr and kernel().threads.index_of(t) >= 0)
        {
            size_t const image = task_image(t->task);
            t->reent = stack_base;
            reent_cell_seat(carve_home, stack_base, t->lock_id, tls_libc_carve(image));
            reent_prime(carve_home, image);
        }
#if defined(KICKOS_TELEMETRY) && KICKOS_TELEMETRY
        arch_trace_stamp_id(&t->ctx, t->id);
#endif
    }

}

// The arch trampoline routes here when a thread's entry function returns.
extern "C" void kickos_thread_return(void)
{
    ::kickos::sched::exit_current(0, ::kickos::sched::EXIT_RETURN);
    KICKOS_UNREACHABLE(::kickos::diag::kPastExitCurrent);
}
