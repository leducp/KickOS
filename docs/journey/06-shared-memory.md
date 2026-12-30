<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# 6. Shared memory: arena blocks, grants, and the MPU commit

By the end of this chapter you will have followed a block of RAM from the moment a program asks
the kernel for it to the moment another thread writes into it, and you will have watched the
memory protection unit (MPU) refuse a write one byte past the end of what was granted. On the
way you will see where the block's bytes come from, how the kernel remembers who reserved it,
how a grant joins the regions of a task and is encoded into MPU descriptor words, what a thread
adds to them, and why those words are written into the MPU only at the physical context switch and
not when the scheduler picks the next thread.

The ideas live in the Book. [Protection follows the CPU, not the scheduler's intent](../book/protection-follows-the-cpu-not-the-schedulers-intent.md)
is the main one: it explains why the commit sits where Stop 9 finds it.
[Privilege is three axes, not one bit](../book/privilege-is-three-axes-not-one-bit.md) explains
the "memory posture" half of a thread's privilege, and
[The machine underneath](../book/the-machine-underneath.md) explains a memory map. The contract
is in [Reference: Memory domains](../reference/architecture.md#memory-domains-the-isolation-unit).

## Two words before we start

An **MPU** is a small table in the CPU. Each row (a **region**, or **descriptor**) names a range
of addresses and what unprivileged code may do there: read, write, execute. An access that no
row allows faults. The Cortex-M4 in the `qemu` machine has a PMSAv7 MPU with 8 rows. A PMSAv7
row can only name a power-of-two size of at least 32 bytes, starting at an address that is a
multiple of that size. Remember that: it shapes every number in this chapter.

The MPU does not translate addresses. Every thread sees the same physical memory at the same
addresses, and the MPU only decides which of those addresses each thread may touch. So "sharing
memory" on this machine never means mapping a page somewhere new. The threads of one **task** share
one list of regions, so what the task is granted, each of its threads reaches. Sharing with another
task means adding a row to that task's list that covers the same bytes.

That is also why this chapter has no **frame object**. On a part with page tables, KickOS hands
out physical frames as kernel objects (`kos_frame_create`), and a holder maps them into an
address space (`kos_frame_map`). Those calls are compiled only where `KICKOS_HAVE_ASPACE` is 1,
and on the `qemu` build it is 0: `info functions kos_frame_` in gdb finds nothing. Here the role
of the frame is played by an **arena block**: a run of RAM reserved with `kos_ram_alloc`. The
page-table version of the same story is [10. The MMU](10-the-mmu.md).

## The image we follow

We use the `mpu_fault` app (`user/apps/common/mpu_fault/main.cc`). It is short, and it does
exactly the three things this chapter is about:

```
    void* rA = kos_ram_alloc(BLOCK);
    // ...
    if (kos_mem_self_grant(rA, REGION, 0) != 0)
    {
        kos::print("[domain] ERROR: the grant of region A was refused\n");
        return 1;
    }
    auto w = kos::thread::create(domainA_worker, rA, "domainA", 1);
    // ...
    (void)w.join();
```

`main` reserves an 8 KiB block (`BLOCK`), grants its task the low 4 KiB of that block (`REGION`),
then starts a thread called `domainA`, which gets the block's address as its argument. The worker
writes inside the 4 KiB, which works although it asked for nothing: the grant is its task's. Then it
writes at `base + REGION`, the first byte of the high half, which nobody granted. That write faults,
the kernel kills `domainA`, `main`'s join returns, and the system carries on.

One stop near the end uses the `selftest` image instead, for the other way of sharing a block:
giving it to another task.

```
qemu-system-arm -M mps2-an386 -nographic -semihosting \
    -kernel build/qemu/user/apps/common/mpu_fault/mpu_fault -gdb tcp::1234 -S &
gdb-multiarch build/qemu/user/apps/common/mpu_fault/mpu_fault \
    -ex 'target remote :1234'
```

### Stop 1: the app asks for memory
**Where:** `user/src/syscall_stubs.cc`, `kos_ram_alloc`; `kernel/syscall/syscall.cc`,
`syscall_body` (the `KOS_SYS_RAM_ALLOC` case)

`kos_ram_alloc` is a one-line stub that traps into the kernel with `KOS_SYS_RAM_ALLOC` (number
13), as [02](02-first-syscall.md) showed for every syscall. In the kernel the case has two
arms. The translating arm reserves a range of a task's address space; the region arm, the one
compiled here, is this:

```
            void* block = nullptr;
            {
                IrqLock lock;
                Thread* const c = sched::current();
                if (not cap_check_authority(c, AUTH_MEMORY))
                {
                    return 0;
                }
                // The block AND the record of who reserved it (ramown.h).
                block = ram_owner_alloc(c->task, static_cast<size_t>(a0));
            }
            // ...
            if (block != nullptr)
            {
                ram_block_clear(block, arch_ram_region_size(static_cast<size_t>(a0)));
                IrqLock lock;
                ram_owner_open(sched::current()->task, block);
            }
            return reinterpret_cast<uintptr_t>(block);
```

Three things to notice. Reserving memory is an **authority** (`AUTH_MEMORY`), a power the task
was given at spawn, checked on the calling thread. The return value is a pointer, so there is no
room for an error code: every failure returns `NULL`. And the block is zeroed after the lock is
dropped, so a large clear does not hold off interrupts. Nobody can name the block before it is
clean: `ram_owner_open` marks it usable only then.

A reservation grants **no access**. `main` gets an address back, but its task has no region for
it, so `main` cannot read or write the block until Stop 5.

**Try it:** `break main`, `continue`, `delete`, `break kickos::ram_owner_alloc`, `continue`, `bt`.
The init reserves blocks of its own earlier in the boot, which is why you go to `main` first.

```
Breakpoint 2, kickos::ram_owner_alloc (owner=0x200025b8 <kickos::(anonymous namespace)::system_pools+7288>, size=size@entry=8192) at .../kernel/mem/ramown.cc:165
#1  0x000093aa in (anonymous namespace)::syscall_body (nr=<optimized out>, a0=8192, ...) at .../kernel/syscall/syscall.cc:1201
#2  syscall_dispatch (nr=<optimized out>, a0=8192, ...) at .../kernel/syscall/syscall.cc:760
#3  0x00000660 in svc_trampoline () at .../arch/arm/armv7m/switch.S:710
```

`owner` is `main`'s task. The kernel's objects (tasks, threads, domains) sit in the pools the
build sizes, `system_pools`.

**Why, and the contract:** [Book: The syscall path](../book/the-syscall-path-trap-dispatch-return.md),
[Reference: Memory domains](../reference/architecture.md#memory-domains-the-isolation-unit)
(the paragraph on arena confinement), the `kos_ram_alloc` comment in `user/include/kickos/sys.h`.

### Stop 2: where the bytes come from
**Where:** `kernel/mem/ramown.cc`, `ram_ranges_carve` and `place`;
`arch/common/arch_ram_common.cc`, `arch_ram_alloc` and `arch_ram_carve`;
`arch/include/kickos/arch/arch.h`, `arch_ram_region_size`

The bytes come from the **user-RAM arena**: one stretch of SRAM between two linker symbols,
`__kickos_ram_start` and `__kickos_ram_end`. The shared Cortex-M layout in
`arch/arm/common/cortexm.ld.h` places them, and the chip's linker script includes it
(`arch/arm/chip/mps2/mps2.ld`; on the f411, `arch/arm/chip/stm32f411/stm32f411.ld`). The arena is
used from both ends, and its state is `g_arena` (`arch/common/ram_arena.h`):

- **From the top down**, at boot, `ram_ranges_carve` cuts one **range** for each task the
  composition declares, as large as its RAM budget, for the life of the system. `held` counts what
  the ranges took.
- **From the bottom up**, a **bump allocator** (`ram_arena_alloc`) hands out blocks that never come
  back: the boot stacks, the init's own blocks, and a default stack for each thread spawned
  without one. `used` counts them, and one kept gap is the largest alignment run-up a block
  skipped, which a later block that fits it takes.

`main` is a declared task, so its block is placed inside its own range (`place`), from the top of
the range down. When the task is created again after its death, all its blocks go back at once.

A size is always rounded up to one a single MPU row can describe, and the base is aligned to that
size. On PMSAv7 `arch_ram_region_size` rounds up to the next power of two, with a floor of 32
bytes. An 8 KiB request is already a power of two, so it stays 8 KiB, but it must start on an
8 KiB boundary. A 24-byte request becomes 32 bytes. The rounding is done here, at allocation, so a
later grant of the whole block never has to round up into a neighbour.

**Try it:** at the Stop 1 breakpoint, print the arena bounds and its state, then `finish`:

```
(gdb) p/x (unsigned long)__kickos_ram_start
$1 = 0x20018400
(gdb) p/x (unsigned long)__kickos_ram_end
$2 = 0x203fc000
(gdb) p/x '(anonymous namespace)::g_arena'
$3 = {used = 0x5c00, gap_off = 0x240, gap_len = 0x19c0, held = 0x2000, spare_off = 0x0, spare_len = 0x0}
(gdb) finish
Value returned is $4 = (void *) 0x203fa000
```

`main` is the one task here, and its RAM budget is 8 KiB: `held` is `0x2000`, so its range runs from
`0x203fc000 - 0x2000 = 0x203fa000` to the end of the arena, and the block takes all of it.
`0x203fa000` is a multiple of `0x2000`: natural alignment at work.

**Why, and the contract:** [Book: Thread stacks](../book/thread-stacks-and-the-kiss-tension.md)
(why a no-free bump arena), [Reference: Memory domains](../reference/architecture.md#memory-domains-the-isolation-unit)
("Region budget").

### Stop 3: who may name the block
**Where:** `kernel/mem/ramown.cc`, `ram_owner_alloc` and `ram_owner_nameable`;
`kernel/include/kickos/ramown.h`

The arena keeps no owner, and the MPU does not care who reserved what. So `ram_owner_alloc` writes
a small record beside the allocation, base and rounded size, on a chain that belongs to the
**task** that asked. A task is the group of threads that share one set of regions; ownership is per
task, so any thread of the reserving task may use the block, and a thread of another task may not.

```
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
        // ...
        record(link, slot, at, static_cast<uint32_t>(rsz));
```

The order matters. The task's budget (`admit`: one more block, so many more bytes) and a free
record are checked before any memory is taken: the arena never takes back a block of the init's (the
first arm), so allocating first and then finding the table full would lose it for the life of the
image. Because the records hang on the task, a lookup walks only that task's blocks.

Later, every path that lets a caller name a range of RAM (`kos_mem_self_grant`, a new task's memory
window or block, a caller-owned stack) asks `ram_owner_nameable`: is this range inside one block
that the caller's task reserved, and that is open?

**Try it:** after the `finish` of Stop 2, print the record table, `kickos_kernel_pools.ram_owners`:

```
(gdb) p/x kickos_kernel_pools.ram_owners[0]
$5 = {base = 0x20018600, size = 0x40, next = 0x0, open = 0x1}
(gdb) p/x kickos_kernel_pools.ram_owners[1]
$6 = {base = 0x2001c000, size = 0x2000, next = 0x1, open = 0x1}
(gdb) p/x kickos_kernel_pools.ram_owners[2]
$7 = {base = 0x203fa000, size = 0x2000, next = 0x0, open = 0x0}
```

Entries 0 and 1 are the init's: its 64-byte private block, and the stack it reserved for `main`.
They are chained (`next` is an index plus one). Entry 2 is `main`'s new block, not open yet: the
clear has not run.

**Why, and the contract:** [Reference: Invariants](../reference/invariants.md),
`arena-block-owner-is-the-reserving-task`.

### Stop 4: admitting the grant
**Where:** `kernel/syscall/syscall.cc`, `syscall_body` (the `KOS_SYS_MEM_SELF_GRANT` case);
`kernel/thread/thread.cc`, `task_self_grant` and `ram_region_admit`; `kernel/grant/grant.cc`,
`grant_region_admissible`

`kos_mem_self_grant` asks the kernel to let the caller's task use a range it reserved. The syscall
checks the authority and the arguments, and answers 0 at once if the whole task already reaches the
range. Otherwise it calls `task_self_grant`, whose first step is `ram_region_admit`:

```
        if (not grant_nocache_admissible(attr))
        {
            return -KOS_ENOTSUP;
        }
        // ...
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
        // ...
        if (not memory_type_free(base, rsz, attr, except))
        {
            return -KOS_EBUSY;
        }
```

Read it as questions, each with its own error code. Can this MPU make the range uncached, if that
is asked? (`-KOS_ENOTSUP`.) Can one MPU row describe this range exactly? (`-KOS_EINVAL`.) Is it
inside the user arena, and clear of every block the kernel owns for life, such as the MPU itself
or the interrupt controller? That is "Rule 7", `grant_region_admissible`. Did the caller's task
reserve it? (Both `-KOS_EPERM`.) And is nobody else holding the same bytes with a different
memory type, cached in one place and uncached in another? (`-KOS_EBUSY`.) Notice that the range
is checked at its **rounded** size (`ram_grant_extent`), the size the MPU row will really cover,
never at the size the caller typed.

The same function admits every other grant of RAM: a memory window or a block for a new task, and
a stack the caller brings.

**Try it:** from Stop 3, `delete`, `break kickos::ram_region_admit`, `continue`, `bt 3`, then
`finish`:

```
Breakpoint 3, kickos::ram_region_admit (granter=granter@entry=0x20001fc0 <...>, base=base@entry=541040640, size=size@entry=4096, attr=attr@entry=3, how=how@entry=kickos::RAM_ADMIT_SELF) at .../kernel/thread/thread.cc:319
#1  0x00003fca in kickos::task_self_grant (c=c@entry=0x20001fc0 <...>, base=base@entry=541040640, size=size@entry=4096, attr=attr@entry=3, held=...) at .../kernel/thread/thread.cc:363
#2  0x00009480 in (anonymous namespace)::syscall_body (nr=<optimized out>, a0=541040640, a1=4096, ...) at .../kernel/syscall/syscall.cc:1275
(gdb) finish
Value returned is $8 = 0
```

`541040640` is `0x203fa000`. `attr=3` is `ARCH_MPU_R | ARCH_MPU_W`
(`arch/include/kickos/arch/arch.h`: R is bit 0, W bit 1, X bit 2, `ARCH_MPU_DEV` bit 3,
`ARCH_MPU_NOCACHE` bit 4).

**Why, and the contract:** [Reference: Memory domains](../reference/architecture.md#memory-domains-the-isolation-unit)
("Rule 7 -- the grant path refuses kernel-reserved blocks"),
[Reference: Invariants](../reference/invariants.md), `grant-refuses-kernel-reserved-blocks`.

### Stop 5: the grant joins the task's set
**Where:** `kernel/thread/thread.cc`, `task_self_grant`; `kernel/include/kickos/task.h`,
`Task::set`; `kernel/include/kickos/mpuset.h`, `MpuSet::add_enforced_retyping`;
`kernel/domain/domain.cc`, `domain_regions_seat`

An unprivileged thread has no default access to anything. Everything it may touch, its own stack
aside, is an explicit list that belongs to its **task**: `Task::set`, an `MpuSet`. There is one
list per task, so a grant to the task reaches all its threads, and a thread of another task reaches
none of it.

`domain_regions_seat` starts the list when the task is created:

```
        set->clear();
        if (d != domain_kernel())
        {
            set->append_statics(image);
        }
        bool fitted = true;
        for (size_t i = 0; i < domain_region_count(d); i++)
        {
            arch_mpu_region const* const r = domain_region_at(d, i);
            fitted = set->add(r->base, r->size, r->attr) and fitted;
        }
```

First the **statics** (`arch_domain_static_regions` in `kernel/domain/domain.cc`): the code,
read and execute, and the static data of the task's image, read and write. Then the block the
task was created with, if its creator gave it one (`kos_task_params` `block` and `size`,
[08](08-spawn-and-caps.md)); `main`'s task has none. After that come the windows its creator gave
it (Stop 11), none here either. Then the task grants itself more as it runs, and that is this stop.

`task_self_grant` first asks whether the MPU can hold the new region beside the others and beside
the stack of every thread of the task (`-KOS_EINVAL` if not), and whether a row is left
(`-KOS_ENOMEM` if not). A refusal changes nothing. Then it adds the region:

```
        // Retyped in place: two overlapping descriptors of one block would conflict.
        bool const seated = set.add_enforced_retyping(base, rsz, attr);
```

If a region already names exactly this base and size, it is changed in place (a "retype", for
example from cached to uncached) rather than added twice.

An `MpuSet` holds two things side by side: the list of regions in a portable form (`base`, `size`,
`attr`), and the same list already **encoded** into the words the MPU registers want (`image_`).
Every function that changes the list re-encodes before it returns, so the encoded image is never
stale. The kernel uses the portable list too: when a syscall hands the kernel a pointer,
`user_range_ok` (`kernel/syscall/syscall_mem.cc`) checks it against these same regions and the
caller's stack, so the kernel never accepts a pointer the thread itself could not use.

**Try it:** `delete`, `break kickos::MpuSet::add_enforced_retyping`, `continue`, `up`,
`p/x c->task->set.regions_`, `down`, `finish`, and print the list again:

```
(gdb) p/x c->task->set.regions_
$9 = {{base = 0x0, size = 0x400000, attr = 0x5}, {base = 0x20010000, size = 0x8000, attr = 0x3},
      {base = 0x0, size = 0x0, attr = 0x0}, ...}
(gdb) down
(gdb) finish
Value returned is $10 = true
(gdb) p/x c->task->set.regions_
$11 = {{base = 0x0, size = 0x400000, attr = 0x5}, {base = 0x20010000, size = 0x8000, attr = 0x3},
      {base = 0x203fa000, size = 0x1000, attr = 0x3}, {base = 0x0, size = 0x0, attr = 0x0}, ...}
```

Three regions: code (4 MiB at 0, `attr = 5` is R|X), static data (32 KiB), and the 4 KiB that were
just granted. The list holds seven at most on this board: the eighth MPU row is for the stack of
the running thread.

**Why, and the contract:** [Reference: Memory domains](../reference/architecture.md#memory-domains-the-isolation-unit)
("Region-set contract"), [Book: Privilege is three axes](../book/privilege-is-three-axes-not-one-bit.md),
the `kos_mem_self_grant` comment in `user/include/kickos/sys.h`.

### Stop 6: a thread adds one region, its stack
**Where:** `kernel/syscall/syscall_thread.cc`, `spawn_locked`; `kernel/thread/thread.cc`,
`thread_create` and `thread_stack_seat`; `kernel/include/kickos/mpuset.h`, `MpuSet::encode_stack`

A thread spawned with `kos::thread::create` joins its spawner's task: `spawn_locked` takes
`spawner->task` when the call names no other. It brings no list of memory of its own; the call has
no parameter for one. So `domainA` reaches the 4 KiB because its task does, and it reaches them
from its first instruction.

One thing is its own: its stack. `thread_create` encodes it into one MPU row, kept in the thread's
control block (`Thread::stack_slot`):

```
    void thread_stack_seat(Thread* t)
    {
        t->task->set.encode_stack(reinterpret_cast<uintptr_t>(t->stack_base),
                                  stack_extent(t->stack_size), &t->stack_slot);
    }
```

That is why the MPU must be reloaded even on a switch between two threads of one task: neither
reaches the other's stack. There is one exception. When a region of the task already reads and
writes the whole stack, because the program made the stack from a block it granted itself,
`encode_stack` leaves the row empty: the task's region serves it, and every thread of the task
reaches that stack.

**Try it:** `delete`, `break kickos::thread_stack_seat`, `continue`. The first stop is still inside
`main`'s grant: the new region may cover a stack, so the grant encodes the row of each thread again.
`continue` once more to reach the spawn, `bt 3`, then:

```
Breakpoint 5, kickos::thread_stack_seat (t=0x20002090 <...>) at .../kernel/thread/thread.cc:418
#1  0x00004262 in kickos::thread_create (t=0x20002090 <...>, entry=0x111bd <(anonymous namespace)::domainA_worker(void*)>, arg=0x203fa000, stack_base=0x2001e000, stack_size=8192, attr=...) at .../kernel/thread/thread.cc:521
#2  0x0000a46a in kickos::spawn_locked (..., args=args@entry=0x0 <g_isr_vector>, into=into@entry=0x0 <g_isr_vector>, ...) at .../kernel/syscall/syscall_thread.cc:1034
(gdb) p/x t->task->set.image_
$12 = {slot = {{rbar = 0x0, rasr = 0x603002b}, {rbar = 0x20010000, rasr = 0x1303001d},
               {rbar = 0x203fa000, rasr = 0x13030017}, {rbar = 0x0, rasr = 0x0}, ...}}
(gdb) finish
(gdb) p/x kickos::kickos_kernel_pools.threads[2].stack_slot
$13 = {rbar = 0x2001e000, rasr = 0x13030019}
```

`into` is null: the spawn named no task, so `domainA` joins `main`'s. The task's three regions are
those of Stop 5, now seen as encoded words. The 8 KiB stack comes from the bottom of the arena,
right after `main`'s.

**Why, and the contract:** [Reference: Memory domains](../reference/architecture.md#memory-domains-the-isolation-unit)
(threads belong to a task), [Book: Thread stacks](../book/thread-stacks-and-the-kiss-tension.md).

### Stop 7: one region as two register words
**Where:** `arch/arm/common/arch_mpu_encode_default.cc`, `arch_mpu_encode`, `encode_slot` and `mpu_rasr`

A PMSAv7 row is two 32-bit registers. **RBAR** holds the base address. **RASR** holds the size,
the access permissions, the memory type, and an enable bit. `arch_mpu_encode` fills both for
each region of a task (`arch_mpu_encode_stack` does it for a stack), but only if `arch_mpu_region_encodable` says one row can describe it exactly;
otherwise the region gets no row at all, never a rounded one. The returned bitmask says which
regions got a row.

Take the word of the 4 KiB grant, `0x13030017`, apart:

| Bits | Field | Value | Meaning |
|---|---|---|---|
| 28 | XN | 1 | never execute from here |
| 26:24 | AP | `011` | read/write for privileged and unprivileged code |
| 21:16 | TEX, S, C, B | `000011` | normal memory, write-back cached |
| 5:1 | SIZE | `01011` (11) | 2^(11+1) = 4096 bytes |
| 0 | ENABLE | 1 | the row is active |

The code region's `0x0603002b` has XN clear and AP `110` (read-only for everyone), and SIZE 21,
which is 4 MiB.

**Try it:** no new commands: compare the third slot (the 4 KiB grant, SIZE 11) and `stack_slot`
(the 8 KiB stack, `0x13030019`, SIZE 12) in the output of Stop 6.

**Why, and the contract:** [Book: The CPU reads ahead: memory types](../book/memory-types-and-speculative-access.md)
(why device and normal memory are different types), the ARMv7-M Architecture Reference Manual,
section B3.5 (the MPU registers).

### Stop 8: the scheduler decides, and only stashes
**Where:** `kernel/sched/sched.cc`, `switch_book`; `arch/common/arch_mpu_stash.cc`,
`arch_mpu_apply`

`main` returns from the spawn and sleeps until the worker says it runs, so the scheduler picks
`domainA`. In `switch_book`, the bookkeeping half of a switch, the kernel names what the incoming
thread may touch:

```
            // What the incoming thread may touch is installed here and nowhere else.
            (void)aspace_activate_for(next);
            thread_regions_apply(next);
```

On Cortex-M that does **not** touch the MPU yet. `thread_regions_apply` calls `arch_mpu_apply`,
which only stores two pointers in one global cell: the encoded image of the incoming thread's
task, and the row of its stack:

```
void arch_mpu_apply(struct arch_mpu_region const* regions, size_t n,
                    struct arch_mpu_encoded const* image, struct arch_mpu_slot const* stack)
{
    (void)regions;
    (void)n;
    g_mpu_stash.image = image;
    g_mpu_stash.stack = stack;
}
```

The reason is the subject of the Book chapter. At this moment the **outgoing** thread (`main`,
still inside its syscall) is the one running on the CPU. The real switch of stacks happens later,
in the PendSV exception ([01, Stop 13](01-power-on.md#stop-13-the-first-pendsv-switches-to-root-and-turns-the-mpu-on)
and [03, Stop 8](03-sleep.md#stop-8-the-switch-happens-when-the-lock-opens) show it). If the MPU were
loaded now, `main` would run its last instructions under `domainA`'s regions, where the row of its
own stack is gone.

**Try it:** from Stop 6, `delete`, then
`break arch_mpu_apply if stack->rbar == 0x2001e000`, `continue`, `bt 5`:

```
Breakpoint 6.1, arch_mpu_apply (regions=0x200025f0 <...>, n=3, image=0x20002648 <...>, stack=0x20002114 <...>) at .../arch/common/arch_mpu_stash.cc:34
#1  0x0000095a in kickos::thread_regions_apply (t=0x20002090 <...>) at .../kernel/include/kickos/thread.h:566
#2  kickos::(anonymous namespace)::switch_book (next=0x20002090 <...>, me=..., held=...) at .../kernel/sched/sched.cc:397
#3  kickos::(anonymous namespace)::switch_to (me=..., held=..., next=0x20002090 <...>) at .../kernel/sched/sched.cc:522
#4  kickos::(anonymous namespace)::pick_and_seat (held=..., woken=<optimized out>) at .../kernel/sched/sched.cc:559
(gdb) p/x g_mpu_stash
$14 = {image = 0x20002648, stack = 0x20002044}
```

The image pointer `0x20002648` points into the task, and the stack pointer `0x20002114` into the
new thread's control block (`next` is `0x20002090`). The stash still holds what the last switch
left, `main`'s: the same image, because both threads are of one task, and another stack row.

**Why, and the contract:** [Book: Protection follows the CPU](../book/protection-follows-the-cpu-not-the-schedulers-intent.md),
[Reference: Invariants](../reference/invariants.md), `mpu-apply-on-every-switch-in`.

### Stop 9: the physical switch commits
**Where:** `arch/arm/armv7m/switch.S`, `PendSV_Handler`;
`arch/arm/common/kickos_arch_mpu_commit_default.cc`, `kickos_arch_mpu_commit`;
`arch/arm/common/arch_arm_mpu_pmsav7.cc`, `kickos_arm_mpu_program`

PendSV saves `main`'s registers, loads `domainA`'s stack pointer and registers, sets
`CONTROL.nPRIV` for the incoming thread, and only then, near the end of the exception, commits
the stash:

```
    push    {r0, lr}
    bl      kickos_arch_mpu_commit
    ldr     r0, =g_arch_current
    ldr     r0, [r0]
    bl      kickos_switch_landed
    pop     {r0, lr}
    SWITCH_IN_FRAME
    clrex                           /* the incoming thread's cut STREX fails (DDI0403E A3.4.4) */
    cpsie   i                       /* pair consumed; never resume a thread masked */
    bx      lr                      /* EXC_RETURN -> resume incoming on PSP */
```

`kickos_switch_landed` (`kernel/time/time.cc`) runs under the incoming thread's new rows: it
seats that thread's C library state pointer and finishes the switch's timer bookkeeping
([3. Sleep](03-sleep.md)).

`kickos_arch_mpu_commit` reads `g_mpu_stash`, masks interrupts with `cpsid i`, and calls
`kickos_arm_mpu_program`. The stack's row is MPU row 0 and the task's regions take the rows above
it, in order. That function keeps a copy of the words the MPU already holds,
`g_mpu_held`, and writes only the rows that differ. For each changed row it selects the row
(`MPU_RNR`), disables it, writes the base, then writes the size and permissions, so the row is
never live with a new base and an old size:

```
static __attribute__((noinline)) void mpu_write_slot(uint32_t slot, struct arch_mpu_slot const* s)
{
    reg32(MPU_RNR) = slot;
    reg32(MPU_RASR) = 0;
    reg32(MPU_RBAR) = s->rbar;
    reg32(MPU_RASR) = s->rasr;
}
```

After the writes it issues `dsb` and `isb`, so the next instruction, the exception return,
already runs under the new rows. `MPU_CTRL` stays at `ENABLE | HFNMIENA | PRIVDEFENA` the whole
time.
`PRIVDEFENA` is the **background region**: privileged code (the kernel) may touch any address
the rows do not cover. That is how the kernel spends no rows on itself.

**Try it:** from Stop 8, `delete`,
`break kickos_arm_mpu_program if stack->rbar == 0x2001e000`, `continue`, then look at the record
before and after:

```
Breakpoint 7, kickos_arm_mpu_program (img=0x20002648 <...>, stack=0x20002114 <...>) at .../arch/arm/common/arch_arm_mpu_pmsav7.cc:86
#1  0x000006bc in kickos_arch_mpu_commit () at .../arch/arm/common/kickos_arch_mpu_commit_default.cc:34
(gdb) p/x g_mpu_held[0]
$15 = {{rbar = 0x2001c000, rasr = 0x13030019}, {rbar = 0x0, rasr = 0x603002b},
      {rbar = 0x20010000, rasr = 0x1303001d}, {rbar = 0x203fa000, rasr = 0x13030017}, ...}
(gdb) finish
(gdb) p/x g_mpu_held[0]
$16 = {{rbar = 0x2001e000, rasr = 0x13030019}, {rbar = 0x0, rasr = 0x603002b},
      {rbar = 0x20010000, rasr = 0x1303001d}, {rbar = 0x203fa000, rasr = 0x13030017}, ...}
```

Before: `main`'s stack at `0x2001c000` in row 0, then the code, the static data and the grant in
rows 1 to 3. After: row 0 names `domainA`'s stack. The other rows are the task's, the same for both
threads, and were not rewritten: a switch inside a task costs one row. You can read the hardware
itself: write the row number into `MPU_RNR`, then read `MPU_RBAR` and `MPU_RASR`. (This changes
`MPU_RNR`, which the next commit sets again before it writes anything.)

```
(gdb) set *(unsigned *)0xE000ED98 = 3
(gdb) x/2wx 0xE000ED9C
0xe000ed9c:	0x203fa003	0x13030017
(gdb) x/wx 0xE000ED94
0xe000ed94:	0x00000007
(gdb) info registers psp control
psp            0x2001ffe0          537001952
control        0x1                 1
```

`RBAR` reads back with the row number in its low bits. `MPU_CTRL` is 7: enabled, the rows kept
in force in HardFault and NMI handlers too (`HFNMIENA`), and the background region. The process stack
pointer is already inside `domainA`'s stack (`0x2001e000` to `0x20020000`), and `CONTROL` bit 0
says the thread will run unprivileged.

**Why, and the contract:** [Book: Protection follows the CPU](../book/protection-follows-the-cpu-not-the-schedulers-intent.md)
("The fix: commit protection in the switch epilogue"), [Reference: Invariants](../reference/invariants.md),
`mpu-apply-on-every-switch-in` and `pmsa-reprogram-keeps-the-fixed-rows`.

### Stop 10: a grant does not wait for a switch
**Where:** `kernel/thread/thread.cc`, `task_self_grant`; `arch/common/arch_mpu_stash.cc`,
`arch_mpu_apply_now`

Go back to `main`'s grant of Stop 5. There is no context switch there: `main` keeps running, and
its next instruction may touch the block. A stash would come too late. So `task_self_grant` ends
with the one call that writes the MPU at once:

```
        // Must be effective BEFORE the return: the caller's next instruction may
        // dereference the region, and on a deferred-switch arch apply() only STASHES.
        // apply_now and NOT apply plus commit: a switch to another thread may already be
        // pended, and the pair would leave its epilogue the caller's image to program.
        set.apply_now(&c->stack_slot);
```

`arch_mpu_apply_now` saves the stash cell, puts the caller's pointers there, commits, and puts the
old value back, all with interrupts masked, so a switch that was already pending still finds its own
thread's regions in the stash.

The other threads of the task need nothing more. This board has one core, so none of them runs
during the call. The next switch to one of them hands the commit the same image, which already holds
the new region. When the call returns, the grant is live for every thread of the task.

**Try it:** run `mpu_fault` again. `break main`, `continue`, `break arch_mpu_apply_now`,
`continue`, `break kickos_arm_mpu_program`, `continue`, then look at the record around it:

```
Breakpoint 3, kickos_arm_mpu_program (img=0x20002648 <...>, stack=0x20002044 <...>) at .../arch/arm/common/arch_arm_mpu_pmsav7.cc:86
#1  0x000006bc in kickos_arch_mpu_commit () at .../arch/arm/common/kickos_arch_mpu_commit_default.cc:34
#2  0x000032d0 in arch_mpu_apply_now (regions=<optimized out>, n=<optimized out>, image=0x20002648 <...>, stack=0x20002044 <...>) at .../arch/common/arch_mpu_stash.cc:51
#3  0x000040da in kickos::MpuSet::apply_now (this=0x200025f0 <...>, stack=0x20002044 <...>) at .../kernel/include/kickos/mpuset.h:400
(gdb) p/x g_mpu_held[0]
$1 = {{rbar = 0x2001c000, rasr = 0x13030019}, {rbar = 0x0, rasr = 0x603002b},
      {rbar = 0x20010000, rasr = 0x1303001d}, {rbar = 0x0, rasr = 0x0}, ...}
(gdb) finish
(gdb) p/x g_mpu_held[0]
$2 = {{rbar = 0x2001c000, rasr = 0x13030019}, {rbar = 0x0, rasr = 0x603002b},
      {rbar = 0x20010000, rasr = 0x1303001d}, {rbar = 0x203fa000, rasr = 0x13030017}, ...}
```

Row 3 was empty and holds the grant, and `main` has not left its syscall.

**Why, and the contract:** the `kos_mem_self_grant` comment in `user/include/kickos/sys.h`,
[Reference: Invariants](../reference/invariants.md), `mpu-apply-on-every-switch-in` (why the
stash is one cell).

### Stop 11: sharing a block with another task
**Where:** `kernel/syscall/syscall_thread.cc`, `windows_give` and `window_admit`;
`kernel/thread/thread.cc`, `task_window_seat` and `window_memory_attr`;
`kernel/syscall/syscall_mem.cc`, `window_get_call`; `system/init/compose/walk.cc`

A task can only grant itself what it reserved, so a second task cannot name the block. Its creator
gives it the block, as a **window** in the task create (`kos_task_params` `windows`).
`windows_give` copies the list once and admits each entry before the new task has a thread: a
memory window goes through the `ram_region_admit` of Stop 4, checked against what the **creator**
reserved. Then `task_window_seat` turns the window into a region of the new task's set:

```
        size_t size = w.size;
        uint32_t rights = ARCH_MPU_R | ARCH_MPU_W | ARCH_MPU_DEV;
        if (w.kind == KOS_WINDOW_MEMORY)
        {
            // ...
            size = ram_grant_extent(w.size);
            rights = window_memory_attr(w.flags);
            // ...
        }
        bool const seated = t->set.add_window(w.base, size, rights, place, w.flags);
```

A memory window takes the rounded size of its block and the rights its flags ask for:
`KOS_WINDOW_RO` drops the write bit, `KOS_WINDOW_UNCACHED` adds `ARCH_MPU_NOCACHE`. A device
window (`KOS_WINDOW_DEVICE`, the default kind) is never rounded, because rounding would hand the
holder the neighbouring device's registers; it gets `ARCH_MPU_DEV`, which encodes as device
memory. That is the window a userspace driver receives in [07](07-interrupt-to-a-driver.md). A
window belongs to the task, so every thread of it reaches the memory and finds the window with
`kos_window_get`, which reads it back out of the task's set.

The same mechanism is how a whole system shares memory. The init (`system/init/compose/walk.cc`)
reserves each shared region of the composition with `kos_ram_alloc`, so the init's task owns it,
and hands it to every task that names it as a `KOS_WINDOW_MEMORY` window. A task finds it by
name with `kos_grant_mem`.

**Try it:** run the `selftest` image (`.../user/apps/common/selftest/selftest`). Its arm
`t_window_memory_ro` gives one 32-byte block to one new task after another, first with a writable
window, then with `KOS_WINDOW_RO`. `break '(anonymous namespace)::t_window_memory_ro'`,
`continue`, `delete`, `break kickos::task_window_seat`, `continue`, `p/x w`; then `delete`,
`break kickos::thread_stack_seat`, `continue`, `p/x t->task->set.image_` shows the finished set.
The same again for the second task:

```
$1 = (const kos_window &) @0x200006b0: {base = 0x203f6340, size = 0x20, kind = 0x1, flags = 0x0}
$2 = {slot = {{rbar = 0x0, rasr = 0x603002b}, {rbar = 0x20012000, rasr = 0x13030015},
              {rbar = 0x203f6340, rasr = 0x13030009}, {rbar = 0x0, rasr = 0x0}, ...}}

$3 = (const kos_window &) @0x200006b0: {base = 0x203f6340, size = 0x20, kind = 0x1, flags = 0x1}
$4 = {slot = {{rbar = 0x0, rasr = 0x603002b}, {rbar = 0x20012000, rasr = 0x13030015},
              {rbar = 0x203f6340, rasr = 0x12030009}, {rbar = 0x0, rasr = 0x0}, ...}}
```

The third slot is the window in both. Its two words differ in one hex digit: AP `011`
(unprivileged read/write) became `010` (unprivileged read-only). SIZE 4 is 2^5 = 32 bytes. The
second slot is the static data of the new task's own image (2 KiB at `0x20012000`), not that of its
creator.

**Why, and the contract:** [Reference: Memory domains](../reference/architecture.md#memory-domains-the-isolation-unit)
("Cross-domain sharing = a region deliberately mapped into two domains"), the `kos_window_get`
and `kos_grant_mem` comments in `user/include/kickos/sys.h`,
[Book: Peripheral isolation and the hardware ceiling](../book/peripheral-isolation-and-the-hardware-ceiling.md)
(device windows).

### Stop 12: a stray access
**Where:** `arch/arm/armv7m/arch_armv7m.cc`, `HardFault_Handler` and
`kickos_armv7m_fault_report`; then `kickos_fault_kill_thread`

Back in `mpu_fault`, `domainA` writes `0x1111` at `base + 64`. Row 3 allows it. Then it writes
at `base + REGION`, `0x203fb000`, through `poke`, a function the worker calls through a pointer
so that the store is its first instruction. No row covers that address, and an unprivileged
thread gets no background region, so the MPU refuses the store. The core takes a **MemManage**
exception. The `qemu` vector table (`KICKOS_CORE_VECTORS_V7M` in
`arch/arm/common/core_vectors.inc`) routes MemManage, BusFault and UsageFault to the same handler,
`HardFault_Handler`, which picks the stack the frame was pushed on and calls the C reporter:

```
__attribute__((naked)) void HardFault_Handler(void)
{
    // ...
    __asm volatile(
        KICKOS_ARMV7M_LSPACT_CLEAR
        "tst lr, #4          \n"
        "ite eq              \n"
        "mrseq r0, msp       \n"
        "mrsne r0, psp       \n"
        "mov r1, lr          \n"
        "bl kickos_armv7m_fault_report \n"
        "bx r0               \n");
    // ...
}
```

`kickos_armv7m_fault_report` first asks `kickos_fault_kill_thread` whether this fault can be
contained: a thread faulted on its own process stack, so yes. The thread is killed, the report
returns the `EXC_RETURN` that resumes another thread, and `bx r0` takes it: the rest of the
system keeps running. Only a fault that cannot be contained, one in the kernel itself, goes on
to the panic dump. What the kill does, and who survives it, is
[9. Fault and kill](09-fault-and-kill.md).

**Try it:** run `mpu_fault` again. `break kickos_armv7m_fault_report`, `continue`. Read the two
arguments from `r0` and `r1`, the stacked frame, and the fault registers: `CFSR` at `0xE000ED28`
and `MMFAR` (the faulting address) at `0xE000ED34`.

```
Breakpoint 1, kickos_armv7m_fault_report (frame=0x2001ffd8, exc_return=4294967293) at .../arch/arm/armv7m/arch_armv7m.cc:501
(gdb) p/x $r0
$1 = 0x2001ffd8
(gdb) p/x $r1
$2 = 0xfffffffd
(gdb) x/8wx $r0
0x2001ffd8:	0x203fb000	0x00002222	0x20010150	0x000111b9
0x2001ffe8:	0x00000001	0x00011213	0x000111b8	0x21000000
(gdb) info symbol ((unsigned*)$r0)[6]
(anonymous namespace)::poke(int volatile*, int) in section .kickos_image1_text
(gdb) x/wx 0xE000ED28
0xe000ed28:	0x00000082
(gdb) x/wx 0xE000ED34
0xe000ed34:	0x203fb000
```

The frame holds `r0` to `r3`, `r12`, `lr`, `pc` and `xPSR`: `poke` was called with the cell
`0x203fb000` and the value `0x2222`, and the stacked `pc` is `poke` itself. `CFSR = 0x82` is two
bits of its MemManage byte: bit 1, a data access violation, and bit 7, "the address in MMFAR is
valid". `exc_return = 0xfffffffd` says the frame is on the process stack, the thread's own, at
`0x2001ffd8`. `continue`, and the console shows the kill:

```
[domain] expect fault at 0x203fb000 by the store at 0x111b9
[domain] A: writing my own region
[domain] A: my region ok; writing domain B (expect fault)

=== THREAD FAULT === thread 'domainA' killed, system continues
  PC=0x111b8 CFSR=0x82
  ADDR=0x203fb000
```

**Why, and the contract:** [Book: Whoever stacks the trap frame owns the bounds check](../book/whoever-stacks-the-trap-frame-owns-the-bounds-check.md),
[Reference: Invariants](../reference/invariants.md), `fault-exit-status-reaches-the-creator`.

## What changes with an MMU

On a part with page tables (`qemu-arm64`, `qemu-riscv64`, `qemu-x86_64`), the same calls exist and
mean the same thing, but every stop above changes underneath. The walk is
[10. The MMU](10-the-mmu.md); in short:

- **Stop 1-3:** `kos_ram_alloc` reserves a range of the task's own **address space**, backed by
  frames from the kernel's frame pool (`kernel/mem/frame.cc`, `kernel/mem/frame_pool.cc`), and
  the ownership record is the space's range list (`kernel/include/kickos/vrange.h`), not
  `ramown.cc`.
- **Frames become objects.** `kos_frame_create` mints a run of zeroed frames named by a
  capability, `kos_aspace_self` names the caller's address space, and `kos_frame_map` maps the
  run into any space whose capability the caller holds: true sharing between address spaces.
- **Stop 6-9:** there is no region list to encode. `aspace_activate_for` in `switch_book` installs
  the incoming thread's page-table root, and the protection is whatever the tables say. A grant is
  the task's on both kinds of part. The stack is not: with page tables another thread of the same
  task does reach a thread's stack, and the per-thread stack row is a strength of the region backend
  only.
- **Stop 12:** a stray access is a translation or permission fault on the page tables, reported
  by the same `kickos_fault_kill_thread` path.

## Where to next

- [7. An interrupt to a driver](07-interrupt-to-a-driver.md): a granted block and a device window,
  put to work by a userspace driver.
- [8. Spawn and capabilities](08-spawn-and-caps.md): the rest of the spawn path that Stop 6 cuts
  into, and the task create of Stop 11.
- [9. Fault and kill](09-fault-and-kill.md): what happens after Stop 12.
- [10. The MMU](10-the-mmu.md): the same API over page tables.
- [13. ARMv8-M](13-armv8m.md): PMSAv8, where rows are base and limit instead of power-of-two
  sizes, and where two overlapping rows fault instead of the higher one winning.

## Exercises

1. Change `REGION` in `mpu_fault` to 3000. Predict what `ram_region_admit` sees as `rsz`, and
   whether the worker's second write still faults. Check with `break kickos::ram_region_admit`
   and by watching the console.
2. In Stop 9, rows 1 to 3 were not rewritten. Predict which rows a switch from `domainA` back to
   `main` rewrites. Check with
   `break kickos_arm_mpu_program if stack->rbar == 0x2001c000` and `p/x g_mpu_held[0]` before
   and after `finish`.
3. Predict what happens if `main` never calls `kos_mem_self_grant`. Which of the worker's two
   writes faults, which function reports it, and what does `MMFAR` hold? Remove the call from a
   copy of the app and check with `break kickos_armv7m_fault_report`.
