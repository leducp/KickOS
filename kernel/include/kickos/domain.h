// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Memory domains, the unit of memory isolation: a shared region set and a privilege posture.
// On a translating backend a domain also holds the address space its task's threads run under,
// one per task.
//
// A stack is the one region a thread does not share with its task under an MPU, where a sibling
// faults on it; under translation the mapping is task-wide and a sibling reaches it. Portable code
// may rely on neither.
//
// Non-immortal domains are refcounted by the live tasks holding them, plus one reference per
// explicit task's creator hold, and returned to the pool at zero.

#ifndef KICKOS_DOMAIN_H
#define KICKOS_DOMAIN_H

#include <stddef.h>
#include <stdint.h>

#include <kickos/arch/arch.h>
#include <kickos/config.h>
#include <kickos/list.h>
#include <kickos/vrange.h>

namespace kickos
{
    struct Task; // kickos/task.h
    class MpuSet; // kickos/mpuset.h

    // How many region descriptors one domain records: the whole arena of the kernel's, the shared
    // block of a task's. Where a backend translates that block goes into the range list instead.
    enum : size_t { KICKOS_DOMAIN_REGIONS = 1 };

    struct Domain
    {
        // Read through the accessors below only, from anywhere outside domain.cc. Shared
        // regions; attr is unprivileged rights, supervisor coming from the background region.
        arch_mpu_region regions[KICKOS_DOMAIN_REGIONS] = {};
#if KICKOS_HAVE_ASPACE
        // The address space this domain's task runs under. Created with the domain and
        // destroyed at the last release; null on the two immortal singletons.
        struct arch_aspace* space = nullptr;
        // The domain whose reservation this one borrows, or null. Holds one reference on that
        // domain, taken when the handoff succeeds and dropped in drop_space. Written once, at
        // the borrower's construction, so the edges form a forest and no cycle can arise.
        Domain* borrowed_from = nullptr;
        // What that space names, and the syscall entry's oracle. Seeded with the space and
        // thrown away with it.
        VirtualRanges ranges;
        // The task record whose PAGES budget this domain's space is charged to, its slot index
        // plus one, 0 for none. On that record's list of domains while `payer` names it
        // (task_domains_head).
        ListNode payer_node;
        uint8_t payer = 0;
#endif
        // Bumped on every claim and at its task's end and death, so a capability naming
        // (index, generation) cannot be answered by a later occupant or past its task. NOT reset
        // by claim_slot's reinitialisation, which would defeat it. A handle carries its low 16
        // bits and a CAP_ASPACE entry all 32.
        uint32_t generation = 0;
        // Live tasks holding this domain, plus one per explicit task's creator hold and one per
        // borrower; 0 and not immortal => free slot. A CAP_ASPACE capability holds none.
        uint16_t refcount = 0;
        uint8_t region_count = 0;
        bool privileged = false;
        bool immortal = false; // kernel + default-user singletons: never freed
        // The domain pool's free list (domain.cc).
        ListNode free_node;
    };

    // The only sanctioned way to read a domain's regions from outside domain.cc. count is
    // null-safe and returns 0; domain_region_at requires i < domain_region_count(d).
    size_t domain_region_count(Domain const* d);
    arch_mpu_region const* domain_region_at(Domain const* d, size_t i);

    // What every thread of a new task of `d` reaches from its create on, into `set`: image
    // `image`'s code and static data and the task's shared block, or the arena for the kernel's own.
    void domain_regions_seat(Domain const* d, size_t image, MpuSet* set);

    // The (index, generation) handle a CAP_ASPACE entry stores, and its inverse; SlotPool's
    // codec. domain_resolve answers null for a slot whose generation has moved.
    int domain_handle(Domain const* d);
    Domain* domain_resolve(int handle);

    // The live hold count. Null-safe.
    uint16_t domain_refcount(Domain const* d);

    // The address space this domain's task runs under, or null where the backend
    // translates nothing and on the two immortal singletons. Null-safe.
    struct arch_aspace* domain_space(Domain const* d);

#if KICKOS_HAVE_ASPACE
    // The granted-range list of that space, or null on a domain holding none. Null-safe.
    VirtualRanges const* domain_ranges(Domain const* d);

    // The same list, writable. Null-safe.
    VirtualRanges* domain_ranges_mut(Domain* d);

    // How many pool slots hold an address space at all, live or free. A free slot legitimately
    // holds one, so a count above the number of live tasks is not a leak by itself.
    size_t domain_spaces_held(void);

    // At its task's end: no handle minted before resolves any more, though the slot may stay
    // held. Caller holds IrqLock. Null-safe.
    void domain_retire_handles(Domain* d);

    // At its task's death: the space maps no frame run any more, though the space itself may
    // live on. Caller holds IrqLock. Null-safe.
    void domain_retire_space(Domain* d);

    // At its task's death: the space gives back the handoff it borrowed, and the edge to its
    // donor, which no borrower of its own reservations reaches, is returned for the caller to
    // release. Caller holds IrqLock. Null-safe.
    Domain* domain_retire_handoff(Domain* d);

    // At its task's death: the space ends, its data, stacks, tables and every reservation no
    // other space maps going back to the pool; its lent reservations stay, charged to its
    // payer, each until the last mapping of it goes. Caller holds IrqLock. Null-safe.
    void domain_shed(Domain* d);

    // A handoff or memory window of another space over `d`'s reservation at `base` ended; the
    // last one of a shed space's reservation frees it. Caller holds IrqLock. Null-safe.
    void domain_unlend(Domain* d, uintptr_t base);

    // The task record `d`'s space is charged to, or null. Null-safe.
    Task* domain_payer(Domain const* d);
    // `d`'s space is charged to `t`'s record from now on, until `d` goes back to the pool or
    // domain_unpay. A domain already paid for keeps its payer. Caller holds IrqLock.
    void domain_pay(Domain* d, Task* t);
    void domain_unpay(Domain* d);
    // The PAGES of every domain `t`'s record pays for. O(those domains' ranges and tables).
    // Caller holds IrqLock.
    uint32_t domain_pages_paid(Task const* t);
#endif

    // Boot: build the two immortal domains (kernel = whole arena/privileged,
    // default-user = empty/unprivileged). Call once, after arch_init.
    void domain_init(void);

    Domain* domain_kernel(void); // privileged, whole arena
    // Unprivileged, empty region set. On a region backend every no-grant task joins it; on a
    // translating one each such task instantiates it into a slot of its own.
    Domain* domain_default_user(void);

    // The `caller` word of domain_for and task_for. Both sit on the deepest chain the syscall
    // dispatch has, which the trap red zone of a KICKOS_KERNEL_STACKS=0 board is measured
    // against, so an argument added to either deepens it.
    enum : uint32_t
    {
        DOM_CALLER_UNPRIVILEGED = 0u,
        DOM_CALLER_PRIVILEGED = 1u << 0, // resolves the kernel domain, whole arena
        DOM_CALLER_IMAGE_SHIFT = 8u,     // the image a new space is seeded with, from this bit
        // The task record a new space is charged to, its slot index plus one, from this bit.
        DOM_CALLER_PAYER_SHIFT = 16u
    };

    // The `caller` bits naming image `image`, which a new space maps where a backend translates.
    inline uint32_t dom_caller_image(size_t image)
    {
        return static_cast<uint32_t>(image) << DOM_CALLER_IMAGE_SHIFT;
    }

    // The `caller` bits naming task slot `slot` as the payer of a new space.
    inline uint32_t dom_caller_payer(int slot)
    {
        return static_cast<uint32_t>(slot + 1) << DOM_CALLER_PAYER_SHIFT;
    }

    // Resolve the domain a group of threads shares. privileged -> kernel; with a data region ->
    // a domain of its own; otherwise -> the default-user domain or an instance of it. Does not
    // take a reference (task_ref does, from thread_create). No reuse across tasks: two tasks
    // granting the same block get two domains.
    //
    // mem_attr is the memory type the region is committed with, over the R|W every RAM grant
    // already has. A region backend admits nothing here: where it enforces, the caller ran
    // ram_region_admit on the grant before any claim.
    //
    // `donor` is the domain the grant's memory was reserved in; where a backend translates the
    // block is mapped into the new space at the same virtual address and recorded borrowed. A
    // successful handoff takes a reference on the donor.
    //
    // Returns null on refusal and writes the reason to *err (never null; 0 on success):
    //   KOS_ENOTSUP a memory type this chip cannot honour
    //   KOS_EPERM   (translating) a range the donor never reserved
    //   KOS_EBUSY   (translating) another mapping of the range's frames has another memory type
    //   KOS_EAGAIN  (translating) the space's frames pass the PAGES budget of the task record
    //               the `caller` bits name (dom_caller_payer)
    //   KOS_ENOMEM  the domain pool is full, no address space could be built, or the new
    //               space cannot take the range at the donor's address
    Domain* domain_for(uint32_t caller, void* mem_base, size_t mem_size, uint32_t mem_attr,
                       Domain* donor, int* err);

#if not KICKOS_HAVE_ASPACE
    struct Thread; // kickos/thread.h

    enum RamAdmit : uint8_t
    {
        RAM_ADMIT_GRANT, // a region of another task, or a stack
        RAM_ADMIT_SELF   // the granter's task's own: its regions do not hold the block against it
    };

    // The admission of one RAM data region `granter` names, on the extent its descriptor
    // commits, in the one order every path naming a region asks it:
    //   -KOS_ENOTSUP a memory type this chip cannot honour
    //   -KOS_EINVAL  no one descriptor names the extent
    //   -KOS_EPERM   out of the arena or over a reserved block (Rule 7), or in no block the
    //                granter's task reserved
    //   -KOS_EBUSY   held elsewhere with another memory type
    // Caller holds IrqLock.
    int ram_region_admit(Thread const* granter, uintptr_t base, size_t size, uint32_t attr,
                         RamAdmit how);

    // A caller-named thread stack, admitted as a R|W region `granter` names, and refused
    // -KOS_EPERM where it meets the AMP user share: the kernel resumes the thread through
    // frames there, and the other nodes' tasks write the share. Caller holds IrqLock.
    int ram_stack_admit(Thread const* granter, uintptr_t base, size_t size);
#endif

    // Held by the task, not by each of its threads. Three kinds of holder call these outside
    // domain_init: task_ref/task_release, the explicit task's creator hold, and the handoff's
    // hold on the donor, which drop_space hands back for its caller to release.
    void domain_ref(Domain* d);     // a task joins the domain
    void domain_release(Domain* d); // a task leaves; frees the slot at zero
}

#endif
