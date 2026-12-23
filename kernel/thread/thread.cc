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
        // grant clear of it and the arch's stack alignment is all these need. Per instance:
        // the multi-instance sim hosts one kernel per emulated MCU.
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
        // Whether a live thread of task `task`, or with `by` false of any other, holds a device
        // window over [base, base + size), matched on RANGES and not on region slots, so equal,
        // containing and straddling requests all refuse while an adjacent window stays
        // admissible. A holder counts from its spawn, a deferred start included, until its exit
        // drops its device regions, before the teardown can wake a supervisor into a respawn. Check
        // and commit both sit inside thread_create_call's function-scope IrqLock. A null `task`
        // with `by` false asks about every holder: a thread whose task is gone has already dropped
        // its device regions.
        bool dev_window_held(uintptr_t base, size_t size, Task const* task, bool by)
        {
            uintptr_t const last = base + size - 1u;
            Kernel& k = kernel();
            for (int i = 0; i < k.threads.next; i++)
            {
                Thread const& t = k.threads.slots()[i];
                if (t.state == ThreadState::EXITED or (t.task == task) != by)
                {
                    continue;
                }
                for (arch_mpu_region const& r : t.mpu)
                {
                    if ((r.attr & ARCH_MPU_DEV) != 0
                        and grant_ranges_overlap(base, last, r.base, r.base + r.size - 1u))
                    {
                        return true;
                    }
                }
            }
            return false;
        }
    }

    bool dev_window_held_outside(uintptr_t base, size_t size, Task const* t)
    {
        return dev_window_held(base, size, t, false);
    }

    bool dev_window_held_by(uintptr_t base, size_t size, Task const* t)
    {
        return dev_window_held(base, size, t, true);
    }

    bool dev_window_free(uintptr_t base, size_t size)
    {
        return not dev_window_held_outside(base, size, nullptr);
    }

    bool memory_type_free(uintptr_t base, size_t size, uint32_t attr, Thread const* except)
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
        for (int i = 0; i < k.threads.next; i++)
        {
            Thread const& t = k.threads.slots()[i];
            if (&t == except or t.state == ThreadState::EXITED)
            {
                continue;
            }
            for (arch_mpu_region const& r : t.mpu)
            {
                if ((r.attr & (ARCH_MPU_DEV | ARCH_MPU_X)) == 0
                    and ((r.attr ^ attr) & ARCH_MPU_NOCACHE) != 0
                    and grant_ranges_overlap(base, last, r.base, r.base + r.size - 1u))
                {
                    return false;
                }
            }
        }
        return true;
    }

#if KICKOS_ARCH_HAS_PORTS
    static_assert(KICKOS_MAX_THREAD_WINDOWS <= KICKOS_ARCH_PORT_RANGES,
                  "a thread's full window list would not fit its port set");
    static_assert(KICKOS_MAX_THREAD_WINDOWS <= 4 and KICKOS_ARCH_PORT_RANGES <= 4,
                  "arch_context::port_places holds each range's place in two bits");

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
        Kernel& k = kernel();
        for (int i = 0; i < k.threads.next; i++)
        {
            Thread const& t = k.threads.slots()[i];
            if (t.state == ThreadState::EXITED)
            {
                continue;
            }
            for (uint8_t r = 0; r < t.ctx.port_count; r++)
            {
                if (grant_ranges_overlap(base, last, t.ctx.ports[r].base, t.ctx.ports[r].last))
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

    namespace
    {
#if KICKOS_ARCH_HAS_PORTS
        // A port window's record is the context's port set, which the switch loads.
        void seat_ports(Thread* t, ThreadAttr const& attr)
        {
            for (uint16_t i = 0; i < attr.window_count; i++)
            {
                kos_window const& w = attr.windows[i];
                if (w.kind == KOS_WINDOW_PORTS)
                {
                    uint8_t const r = t->ctx.port_count;
                    t->ctx.ports[r].base = static_cast<uint16_t>(w.base);
                    t->ctx.ports[r].last = static_cast<uint16_t>(w.base + w.size - 1u);
                    t->ctx.port_places =
                        static_cast<uint8_t>(t->ctx.port_places | ((i & 3u) << (2u * r)));
                    t->ctx.port_count++;
                }
            }
        }
#endif

        // Adds the spawn's windows to a region set. noinline: the loop's locals would
        // otherwise widen thread_create's frame, which sits on the armv7m SVC chain.
        __attribute__((noinline)) bool seat_windows(MpuSet& set, ThreadAttr const& attr)
        {
            bool fitted = true;
            for (uint16_t i = 0; i < attr.window_count; i++)
            {
                kos_window const& w = attr.windows[i];
#if KICKOS_ARCH_HAS_PORTS
                if (w.kind == KOS_WINDOW_PORTS)
                {
                    continue;
                }
#endif
#if KICKOS_HAVE_ASPACE
                // A memory window's record is its mapping in the range list alone, the region
                // set here being validation for addresses this thread reaches at their own base.
                if (w.kind == KOS_WINDOW_MEMORY)
                {
                    continue;
                }
#endif
                // A device window is exact, NEVER rounded: rounding would over-grant the
                // neighbouring registers. A memory window takes the extent kos_ram_alloc
                // reserved.
                size_t size = w.size;
                uint32_t rights = ARCH_MPU_R | ARCH_MPU_W | ARCH_MPU_DEV;
                if (w.kind == KOS_WINDOW_MEMORY)
                {
                    size = ram_grant_extent(w.size);
                    rights = window_memory_attr(w.flags);
                }
                fitted = set.add_window(w.base, size, rights, static_cast<uint8_t>(i), w.flags)
                         and fitted;
            }
            return fitted;
        }

    }

#if KICKOS_MEMORY_ENFORCED and not KICKOS_HAVE_ASPACE
    bool stack_type_free(uintptr_t base, size_t size, kos_window const* list, uint16_t n)
    {
        uintptr_t const last = base + size - 1u;
        for (uint16_t i = 0; i < n; i++)
        {
            kos_window const& w = list[i];
            if (w.kind == KOS_WINDOW_MEMORY
                and (window_memory_attr(w.flags) & ARCH_MPU_NOCACHE) != 0
                and grant_ranges_overlap(base, last, w.base,
                                         w.base + arch_ram_region_size(w.size) - 1u))
            {
                return false;
            }
        }
        return true;
    }
#endif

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
        if (not grant_region_admissible(base, rsz, attr, false)
            or not ram_owner_nameable(granter->task, base, size))
        {
            return -KOS_EPERM;
        }
        Thread const* except = nullptr;
        if (how == RAM_ADMIT_SELF)
        {
            except = granter;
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

    int thread_self_grant(Thread* c, uintptr_t base, size_t size, uint32_t attr)
    {
        int const arc = ram_region_admit(c, base, size, attr, RAM_ADMIT_SELF);
        if (arc != 0)
        {
            return arc;
        }
        size_t const rsz = ram_grant_extent(size);
#if KICKOS_MEMORY_ENFORCED and KICKOS_HAVE_MPU
        if (not c->mpu.retyping_expressible(base, rsz, attr))
        {
            return -KOS_EINVAL;
        }
#endif
        grant_sync(&c->mpu, base, rsz, attr);
        // Retyped in place: two overlapping descriptors of one block would conflict.
        if (not c->mpu.add_enforced_retyping(base, rsz, attr))
        {
            return -KOS_ENOMEM;
        }
        // Must be effective BEFORE the return: the caller's next instruction may
        // dereference the region, and on a deferred-switch arch apply() only STASHES.
        // apply_now and NOT apply plus commit: a switch to another thread may already be
        // pended, and the pair would leave its epilogue the caller's image to program.
        c->mpu.apply_now();
        return 0;
    }
#endif

#if KICKOS_ARCH_ARENA_DCACHE and not KICKOS_HAVE_ASPACE
    __attribute__((noinline)) void thread_region_sync(Thread const* t)
    {
        for (uint32_t place = 0; place < KICKOS_MAX_THREAD_WINDOWS; place++)
        {
            uint8_t flags = 0;
            arch_mpu_region const* const r = t->mpu.window(place, &flags);
            if (r != nullptr)
            {
                grant_sync(nullptr, r->base, r->size, r->attr);
            }
        }
        // A non-cacheable data region was synced when its task was created, and owes nothing
        // per member.
        Domain const* const d = thread_domain(t);
        if (d != nullptr and d != domain_kernel() and domain_region_count(d) != 0)
        {
            arch_mpu_region const* const r = domain_region_at(d, 0);
            if ((r->attr & ARCH_MPU_NOCACHE) == 0)
            {
                grant_sync(nullptr, r->base, r->size, r->attr);
            }
        }
        if (t->stack_base != nullptr and t->stack_size != 0)
        {
            grant_sync(nullptr, reinterpret_cast<uintptr_t>(t->stack_base),
                       arch_ram_region_size(t->stack_size), ARCH_MPU_R | ARCH_MPU_W);
        }
    }
#endif

    // Assembles into `set` the region set a thread spawned with `attr` on this stack carries, in
    // its task's domain `dom`, and answers whether all of it fitted. An unprivileged thread has no
    // background region, so its set is explicit: app code and static data, its task's domain
    // regions, its own windows and its own stack, sized to what this MPU can describe.
    //
    // Portable code may rely only on the floor, that a thread-scoped grant reaches its HOLDER; a
    // region backend also makes the stack private, and a translating backend maps it task-wide.
    static bool thread_regions_assemble(MpuSet& set, Domain const* dom, Task const* task,
                                        ThreadAttr const& attr, void* stack_base,
                                        size_t stack_size)
    {
        set.clear();
        if (not attr.privileged)
        {
            set.append_statics(task_image(task));
        }
        // The whole set MUST fit: a truncated set that drops the thread's own stack would fault
        // it on its own memory.
        bool fitted = true;
        if (dom != nullptr)
        {
            size_t const dn = domain_region_count(dom);
            for (size_t i = 0; i < dn; i++)
            {
                arch_mpu_region const* const dr = domain_region_at(dom, i);
                fitted = set.add(dr->base, dr->size, dr->attr) and fitted;
            }
        }
        if (not attr.privileged)
        {
            fitted = seat_windows(set, attr) and fitted;
        }
        if (not attr.privileged and stack_base != nullptr and stack_size != 0)
        {
            fitted = set.add(reinterpret_cast<uintptr_t>(stack_base),
                             arch_ram_region_size(stack_size), ARCH_MPU_R | ARCH_MPU_W)
                     and fitted;
        }
        return fitted;
    }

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

#if KICKOS_MEMORY_ENFORCED and KICKOS_HAVE_MPU and not KICKOS_HAVE_ASPACE
    MpuSet const* thread_regions_stage(Domain const* dom, ThreadAttr const& attr,
                                       void* stack_base, size_t stack_size)
    {
        MpuSet& set = kernel().spawn_regions;
        bool const fitted
            = thread_regions_assemble(set, dom, attr.task, attr, stack_base, stack_size);
        KICKOS_ASSERT(fitted);
        return &set;
    }

    void thread_regions_boot(ThreadAttr& attr, void* stack_base, size_t stack_size)
    {
        if (attr.task == nullptr)
        {
            attr.task = thread_task_resolve(attr);
        }
        MpuSet const* const set =
            thread_regions_stage(task_domain(attr.task), attr, stack_base, stack_size);
        if (not set->overlaps_expressible())
        {
            kpanic(diag::kBootRegionsOverlap);
        }
        attr.regions = set;
    }
#endif

    // Code (unless the unit holds it apart), static data, the task's data region and the stack
    // come first.
#ifdef ARCH_MPU_CODE_WINDOW_FIXED
    static_assert(KICKOS_MAX_THREAD_WINDOWS + 3 <= KICKOS_MPU_MAX_REGIONS,
#else
    static_assert(KICKOS_MAX_THREAD_WINDOWS + 4 <= KICKOS_MPU_MAX_REGIONS,
#endif
                  "a thread's full window list would not fit its region set");

    void thread_create(Thread* t, void (*entry)(void*), void* arg,
                       void* stack_base, size_t stack_size, ThreadAttr const& attr)
    {
#if KICKOS_KERNEL_CORES > 1
        uint8_t const reseat_owed = t->reseat_owed;
#endif
        kmemset(t, 0, sizeof(*t));
#if KICKOS_KERNEL_CORES > 1
        t->reseat_owed = reseat_owed;
#endif
#if KICKOS_PRESYNC
        presync_fresh(t);
#endif
        // Must follow the kmemset, which would otherwise zero the directory pointer AND the
        // free-list head the caller already reserved and threaded.
        t->caps = attr.cap_dir;
        t->cap_free_head = attr.cap_free_head;
        t->cap_width = attr.cap_width;
        t->spawner_tag = attr.spawner_tag;
        t->id = assign_thread_id();
        int const pslot = kernel().threads.index_of(t);
        if (pslot >= 0)
        {
            t->lock_id = kernel().threads.lock_id_for(pslot);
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

#if KICKOS_MEMORY_ENFORCED and KICKOS_HAVE_MPU and not KICKOS_HAVE_ASPACE
        KICKOS_ASSERT(attr.regions != nullptr);
        t->mpu = *attr.regions;
#else
        bool const fitted = thread_regions_assemble(t->mpu, thread_domain(t), t->task, attr,
                                                    stack_base, stack_size);
        KICKOS_ASSERT(fitted);
#endif
#if KICKOS_ARCH_HAS_PORTS
        if (not attr.privileged)
        {
            seat_ports(t, attr);
        }
#endif
#if KICKOS_ARCH_ARENA_DCACHE and not KICKOS_HAVE_ASPACE
        if (not attr.privileged)
        {
            thread_region_sync(t);
        }
#endif

        // Rule 7 backstop: no assembled region may overlap a kernel-reserved block.
#if KICKOS_MEMORY_ENFORCED
        for (arch_mpu_region const& r : t->mpu)
        {
            KICKOS_ASSERT(not grant_hits_reserved(r.base, r.size));
        }
#endif

        // The carve comes off the low end of the thread's own stack, inside the region added
        // above, and raising stack_lo past it keeps the thread's SP out of its own libc state
        // and thread_local storage.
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
#if KICKOS_TLS and not KICKOS_TLS_FROM_SP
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
#if KICKOS_LIBC_REENT
        // Idle runs on the shared state, which is what every prime copies from.
        t->reent = reent_shared_state();
        if (carve_home != nullptr and kernel().threads.index_of(t) >= 0)
        {
            size_t const image = task_image(t->task);
            t->reent = stack_base;
            reent_cell_seat(carve_home, stack_base, t->lock_id, tls_libc_carve(image));
            reent_prime(carve_home, image);
        }
#endif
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
