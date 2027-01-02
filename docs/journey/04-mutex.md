<!-- SPDX-License-Identifier: CECILL-C -->
<!-- Copyright (c) 2026 Philippe Leduc -->
# 4. A mutex: uncontended, contended, priority inheritance

By the end of this chapter you will have followed a mutex on the `qemu` reference walk, from user
code into the kernel and back. A KickOS mutex is one 32-bit word in the memory of the threads that
share it. You will see the word and the user call, the thread's own id that the kernel keeps in
user memory, the compare-and-swap that takes and releases a free word with no kernel entry at all,
and the C library's locks built on it. Then the contended case: the kernel's entry reads the
word, checks who it names, keeps a record only while a thread waits, parks the caller, and hands
the word over at the unlock. Then priority inheritance: a low thread holding, a high thread
waiting, the boost, a two-hop chain, and the drop on unlock. Last come a waiter or a holder that
goes away, and the semaphore as a contrast: it is a word too, and its waiters park on the same
kind of record, but it has no owner, so nothing is ever boosted through it.

The ideas are in two Book chapters: [The blocking substrate](../book/the-blocking-substrate-one-wait-wake-primitive.md)
(how a thread parks and is woken) and [Priority inheritance](../book/priority-inheritance-lending-urgency.md)
(why the mutex exists at all, and the invariants it keeps). This chapter shows the code that
keeps them. It assumes you have read [the first syscall](02-first-syscall.md) (trap, dispatch)
and [sleep](03-sleep.md) (park, wake, the deferred switch).

## The images we use

Two images from the `qemu` build contend a mutex for real:

- **`libcrace`** (`user/apps/common/libcrace/main.cc` and `peer.cc`). Four worker threads, all
  named `racer`, run at the same priority and call `printf`, `malloc` and `free` in a loop. Two
  run in `main`'s task and two in a second task, `peer`. Every one of those C library calls takes
  one of the C library's locks, each a mutex word in the memory of its own task. With two threads
  on each task's locks and a short round-robin slice, a worker often finds a lock held, so the
  kernel's contended path runs hundreds of times. Before the workers start, `main` runs a few
  witnesses that contend a lock on purpose, in threads named `mholder`, `mvictim`, `mfile` and
  the like. The workers share one priority, so nothing is boosted: this is the plain contended
  case.
- **`selftest`** (`user/apps/common/selftest/main.cc`). Its mutex arms build exact scenarios:
  `t_mutex_pi` (a low thread holds, a high thread waits, a medium thread must not get in),
  `t_mutex_chain` (a boost that travels two hops), `t_mutex_multi_held`, `t_mutex_owner_died`,
  `t_mutex_owner_died_nowaiter` and `t_mutex_deadlock`. We use it for priority inheritance and
  for the ways a mutex is left behind.

Launch either one stopped, as [Setup](00-setup.md) explains, and attach gdb:

```
qemu-system-arm -M mps2-an386 -nographic -semihosting \
    -kernel build/qemu/user/apps/common/libcrace/libcrace -gdb tcp::1234 -S &
gdb-multiarch build/qemu/user/apps/common/libcrace/libcrace \
    -ex 'target remote :1234'
```

Many recipes read kernel state through one convenience variable, as in
[Spawn and capabilities](08-spawn-and-caps.md):

```
(gdb) set language c++
(gdb) set $k = &kickos::detail::g_instance.per_instance[0]
```

The first line is needed when the target stopped in C code, as it does at reset: gdb then parses
in C and refuses the C++ name.

Three gdb habits for this chapter. First, never `p kickos::sched::current()`: that makes gdb run
kernel code on the target, and if a breakpoint fires inside it the expression is abandoned. Read
`$k->currents.cells[0]` instead, or wait until the kernel has stored the current thread in a local
(`c` in `mutex_lock`) and print that. Second, several stops use `$_caller_is("...")` or
`$_any_caller_is("...", n)` in a breakpoint condition, so a shared function stops only when a mutex
path called it. They are gdb convenience functions that need a gdb built with Python, which the
Debian `gdb-multiarch` is. Third, the compiler inlines most helpers of the mutex path into
`mutex_lock` and `mutex_unlock`. gdb still shows each one as a frame of its own (`lock_attempt`,
`unlock_attempt`, `owner_resolve`), so a condition names those frames. Some of their locals print as
`<optimized out>`: save what you need in a `$` variable at a stop where it is still visible.

The gdb output below is trimmed: long paths are shortened to `...`, and some long frames are cut
with `...`. Line numbers and addresses are from one run of the `qemu` build and will differ on
yours.

### Stop 1: the word and the user call
**Where:** `user/include/kickos/sys/abi.h`, `kos_mutex_t`, `KOS_MUTEX_INIT`, `KOS_WORD_WAITERS`;
`user/include/kickos/sys.h`, `kos_mutex_lock`, `kos_mutex_unlock`; `user/src/mutex.cc`;
`user/include/kickos/kos.h`, `kos::Mutex`

```c
typedef struct kos_mutex
{
    uint32_t word;
} kos_mutex_t;
#define KOS_MUTEX_INIT {0u}
#define KOS_WORD_WAITERS 0x80000000u
```

A mutex is this one word, naturally aligned, in memory that every thread sharing the mutex can
write. There is no kernel object, no capability and no create call: a static
`kos_mutex_t m = KOS_MUTEX_INIT;` is a ready mutex. The word has two parts. Bits 30 to 0 name the
holder by its **lock id** (Stop 2), and 0 means free. Bit 31, `KOS_WORD_WAITERS`, says that a
thread is or was parked on the word, so its release must enter the kernel.

The two calls take the word's address: `kos_mutex_lock(m, until)` and `kos_mutex_unlock(m)`.
`until` is a deadline on the monotonic clock (`kos_monotonic_t`). `KOS_NEVER` waits forever, and
`KOS_POLL` is a try. `kos_mutex_lock_realtime` takes a deadline on the realtime clock instead. The
C++ class `kos::Mutex` holds a `kos_mutex_t`, has a `constexpr` constructor, and cannot be copied:
a copy would be another word, and so another mutex. Its `lock()`, `try_lock()`, `try_lock_for()`,
`try_lock_until()` and `unlock()` have the shape the C++ standard asks of a mutex, so
`std::lock_guard`, `std::unique_lock`, `std::scoped_lock` and `std::lock` work on it. None of them
returns a code. A try answers true or false. A lock that is refused does not hold the mutex and
throws the `std::system_error` that `std::mutex` throws, such as `resource_deadlock_would_occur`. An
unlock by a thread that does not hold the mutex throws `operation_not_permitted`. When the holder
died with the mutex, the error is `owner_dead`, and every later lock gets it too, until a thread
takes the mutex with the C call, `kos_mutex_lock(m.native(), until)`, repairs what it guards and
unlocks it.

The full list of codes the lock can return is in `user/include/kickos/sys.h`. Read it there. One
code needs a warning even at this distance: `-KOS_EOWNERDEAD` is negative and yet means **you hold
the mutex** (its previous holder died holding it). A caller that treats every negative return as
"not acquired" walks away from a mutex it holds. Stops 8 and 14 show where that code comes from.

**Try it:** on `libcrace`, `break main`, `continue`, `delete`, then `break kos_mutex_lock`,
`continue`:

```
Breakpoint 2.2, kos_mutex_lock (m=0x20010770 <__lock___sfp_recursive_mutex>, until=...) at .../user/src/mutex.cc:41
(gdb) p until
$1 = {ns = 9223372036854775807}
(gdb) p *m
$2 = {word = 0}
(gdb) ptype m
type = struct kos_mutex {
    uint32_t word;
} *
(gdb) p sizeof(*m)
$3 = 4
```

The breakpoint has one location per program in the image, since each program links its own copy
of the user library. The first lock `main` takes is its first `printf`'s, and the word it locks is
one of the C library's locks, `__lock___sfp_recursive_mutex` (Stop 4). It reads 0: free. `until`
is `KOS_NEVER`, the largest signed 64-bit count.

**Why, and the contract:** [Book: Priority inheritance](../book/priority-inheritance-lending-urgency.md),
[Reference: invariants](../reference/invariants.md) (`mutex-word-is-keyed-on-its-memory`)

### Stop 2: the seated id: a thread knows who it is with one load
**Where:** `kernel/include/kickos/lock_id.h`, `lock_id_pack`, `LOCK_ID_SLOT_BITS`;
`kernel/include/kickos/thread.h`, `ThreadPool::lock_id_for`, `Thread::lock_id`;
`kernel/thread/thread.cc`, `thread_create`; `kernel/thread/reent.cc`, `reent_cell_seat`,
`reent_prime`, `reent_seat`; `kernel/time/time.cc`, `kickos_switch_landed`;
`user/src/newlib_reent.cc`, `kickos_self_lock_id`, `running_cell`

To take a word, a thread writes its own id into it, so it must know that id without asking the
kernel. The kernel gives each thread a **lock id** when it creates it:

```cpp
    constexpr uint32_t lock_id_pack(uint32_t gen, uint32_t slot)
    {
        return ((gen & LOCK_ID_GEN_MASK) << LOCK_ID_SLOT_BITS) | (slot + 1u);
    }
```

The low bits are the thread's slot in the thread pool, plus one, so no id is 0. The bits above
are the slot's generation, a counter that moves on each time the slot is used again, so a dead
thread's id does not name the slot's next thread. `LOCK_ID_SLOT_BITS` is wide enough for the
largest thread pool any system may declare (`KICKOS_THREAD_SLOT_CEILING`, 254 here), so the slot
part is the low 8 bits whatever this system's pool holds. Root, the thread that runs the system's
init, is slot 0 with generation 1, so its id is 257 (`0x101`). Each `Thread` keeps its own id in
`Thread::lock_id`.

The kernel writes each thread's id into user memory when it creates the thread. Every thread
has its own C library state (newlib's `struct _reent`) at the base of its stack block, in a
*carve* sized by its image. The carve ends with a small *cell*: a few words for the user
runtime, the state's address, and the lock id. `thread_create` writes the cell
(`reent_cell_seat`) and copies the image's pristine state into the carve (`reent_prime`). The
copy runs under the memory map that admitted the stack, so the kernel writes only what the
thread itself could write.

On this one-core board newlib finds the running thread's state through one word of the image's
data, `_impure_ptr`. `reent_seat` stores the incoming thread's state address there. It runs where
the switch lands (`kickos_switch_landed`), after the incoming thread's memory regions are
installed, since the outgoing thread's regions may hold that word read-only.
`kickos_self_lock_id` loads `_impure_ptr` and then the id from the cell at the end of the state,
so the id costs two loads and no kernel entry. `kos_thread_self` derives the thread's handle from
the same id, so it makes no kernel entry either. Boards that give each thread a thread pointer
find the cell through it instead (`running_cell`). The kernel never reads the id back: every
kernel path takes the caller from its own record of the running thread. A thread that overwrites
its copy misleads only its own locks.

A loop that only reads its own id, or only takes and releases free words, makes no kernel entry.
So it is not a point where a cancel (`kos_thread_cancel`) can end the thread
(POSIX treats a mutex lock the same way), while a `kos_thread_kill` still reaches it.

**Try it:** on `libcrace`:

```
(gdb) x/4i kickos_self_lock_id
   0x10bf0 <kickos_self_lock_id()>:	ldr	r3, [pc, #8]	@ (0x10bfc <kickos_self_lock_id()+12>)
   0x10bf2 <kickos_self_lock_id()+2>:	ldr	r3, [r3, #0]
   0x10bf4 <kickos_self_lock_id()+4>:	ldr.w	r0, [r3, #380]	@ 0x17c
   0x10bf8 <kickos_self_lock_id()+8>:	bx	lr
(gdb) break kickos::reent_cell_seat
(gdb) break kickos::reent_seat
(gdb) continue
Breakpoint 1, kickos::reent_cell_seat (home=home@entry=0x20022000, state=state@entry=0x20022000, self=self@entry=257, carve=384) at .../kernel/thread/reent.cc:61
(gdb) bt 2
#0  kickos::reent_cell_seat (home=home@entry=0x20022000, state=state@entry=0x20022000, self=self@entry=257, carve=384) at .../kernel/thread/reent.cc:61
#1  0x00001a12 in kickos::thread_create (t=<optimized out>, entry=0x10aa1 <kickos_root_entry(void*)>, arg=0x0 <g_isr_vector>, stack_base=0x20022000, stack_size=8192, attr=...) at .../kernel/thread/thread.cc:701
(gdb) continue
Breakpoint 2, kickos::reent_seat (t=t@entry=0x20002d50 <kickos::(anonymous namespace)::system_pools+8720>) at .../kernel/thread/reent.cc:95
(gdb) bt 3
#0  kickos::reent_seat (t=t@entry=0x20002d50 <kickos::(anonymous namespace)::system_pools+8720>) at .../kernel/thread/reent.cc:95
#1  0x00006824 in kickos::kickos_switch_landed (landed=0x20002d50 <kickos::(anonymous namespace)::system_pools+8720>) at .../kernel/time/time.cc:449
#2  0x00000aee in PendSV_Handler () at .../arch/arm/armv7m/switch.S:284
(gdb) p t->name
$1 = "root", '\000' <repeats 11 times>
(gdb) p $seat = (void**)t->task->reent_seat
$2 = (void **) 0x20020000 <_impure_ptr>
(gdb) p t->reent
$3 = (void *) 0x20022000
(gdb) x/wx $seat
0x20020000 <_impure_ptr>:	0x20020008
(gdb) finish
(gdb) x/wx $seat
0x20020000 <_impure_ptr>:	0x20022000
(gdb) x/wx (char*)*$seat + 380
0x2002217c:	0x00000101
```

The first `ldr` fetches the address of `_impure_ptr` from a constant stored beside the code, the
second loads the state's address, and the third loads the id at offset 380, the last word of the
384-byte carve. Root's cell is written when root is created: state and stack block both at
`0x20022000`, id 257. The first seat is the first switch of the run, into root: its state's address
replaces the C library's static state, `_impure_data`, in `_impure_ptr`, and the id sits where
the third load finds it. The listing is the init program's copy of `kickos_self_lock_id`, the
program root runs.

**Why, and the contract:** [Reference: porting, "Thread pointer and kernel stacks"](../reference/porting.md),
[Reference: invariants](../reference/invariants.md) (`a-cancel-reaches-every-park`)

### Stop 3: the user compare-and-swap: a free word costs no kernel entry
**Where:** `user/src/mutex.cc`, `lock`, `kos_mutex_lock`, `kos_mutex_unlock`;
`user/include/kickos/sys/user_cas.h`, `kickos_user_cas`; `user/src/arch/armv7m/user_cas.S`

```cpp
    int lock(kos_mutex_t* m, uint64_t limit, uint32_t kind)
    {
        uint32_t const self = kickos_self_lock_id();
        uint32_t const held = kickos_user_cas(&m->word, 0u, self);
        if (held == 0u)
        {
            return 0;
        }
        if ((held & ~KOS_WORD_WAITERS) == self)
        {
            return -KOS_EDEADLK;
        }
        return kickos_mutex_lock_entry(m, limit, kind);
    }
```

`kos_mutex_lock` calls it with the deadline as a *limit word* (`kos_limit_word`: all ones for
`KOS_NEVER`, 0 for `KOS_POLL`) and the kind `KOS_LIMIT_MONOTONIC`; `kos_mutex_lock_realtime`
passes `KOS_LIMIT_REALTIME`.

`kickos_user_cas(word, expected, desired)` stores `desired` if the word holds `expected`, and
returns what the word held. The lock asks for 0 to become `self`: a free word becomes yours. That
is the whole uncontended lock. If the word already names you, the lock is refused with
`-KOS_EDEADLK`, still in user code: the mutex is not recursive. Otherwise someone else holds it,
and only then does the thread enter the kernel (Stop 5). A try (`KOS_POLL`) also enters once on a
held word. The kernel answers `-KOS_EBUSY` at once for a live holder, and the entry is how it
notices a dead one (Stop 8). A deadline that has already passed is a try too, but a held word
then answers `-KOS_ETIMEDOUT`.

The unlock is the mirror image: it asks for `self` to become 0, and returns 0 when the word was
exactly `self`. A word naming another thread gets `-KOS_EPERM`, again in user code. Only a word
that names you with `KOS_WORD_WAITERS` set makes the unlock enter the kernel, to hand the word to
a waiter (Stop 10).

On a Cortex-M the compare-and-swap is a load-exclusive and store-exclusive pair. The first branch
is for ARMv8-M Mainline, and the second is the one this Cortex-M4 runs:

```
kickos_user_cas:
#if defined(__ARM_ARCH_8M_MAIN__) || defined(__ARM_ARCH_8_1M_MAIN__)
1:  ldaex   r3, [r0]
    cmp     r3, r1
    bne     2f
    stlex   r12, r2, [r0]
#else
1:  ldrex   r3, [r0]
    cmp     r3, r1
    bne     2f
    strex   r12, r2, [r0]
#endif
    cmp     r12, #0
    bne     1b
    movs    r0, r3
    bx      lr
2:  clrex
    movs    r0, r3
    bx      lr
```

`ldrex` loads the word and marks it for exclusive access. `strex` stores only if nothing has
cleared that mark since, and writes 0 to `r12` when it stored. Every exception entry clears the
mark, and the switch clears it again with `clrex` before it resumes a thread, so a thread
preempted between the two instructions fails its store and starts again from the load. It never writes over a value another thread stored in between. Each architecture has
its own routine under `user/src/arch/`, and some need help from the kernel to keep that promise.
The porting reference lists what each one needs.

**Try it:** on `libcrace`, set breakpoints on the kernel's two mutex paths first, so you can see
that they do not fire. The routine is assembly with no frame information, so read its arguments in
registers (`r0` the word, `r1` the expected value, `r2` the new one) and its caller with
`info symbol $lr`. To stop where it returns, put a temporary breakpoint on the return address,
with the Thumb bit cleared:

```
(gdb) break kickos::mutex_lock
(gdb) break kickos::mutex_unlock
(gdb) break kickos_user_cas
(gdb) continue
Breakpoint 3.1, kickos_user_cas () at .../user/src/arch/armv7m/user_cas.S:21
(gdb) info symbol $lr
(anonymous namespace)::lock(kos_mutex*, unsigned long long, unsigned long) + 31 in section .kickos_image0_text
(gdb) info registers r0 r1 r2
r0             0x20020164          537002340
r1             0x0                 0
r2             0x101               257
(gdb) p $w = (unsigned*)$r0
$1 = (unsigned int *) 0x20020164 <__lock___sfp_recursive_mutex>
(gdb) tbreak *($lr & ~1)
(gdb) continue
Temporary breakpoint 4, (anonymous namespace)::lock (m=0x20020164 <__lock___sfp_recursive_mutex>, limit=<optimized out>, kind=kind@entry=0) at .../user/src/mutex.cc:17
(gdb) p/x $r0
$2 = 0x0
(gdb) x/xw $w
0x20020164 <__lock___sfp_recursive_mutex>:	0x00000101
(gdb) continue
Breakpoint 3.1, kickos_user_cas () at .../user/src/arch/armv7m/user_cas.S:21
(gdb) info symbol $lr
kos_mutex_unlock + 21 in section .kickos_image0_text
(gdb) info registers r0 r1 r2
r0             0x20020164          537002340
r1             0x101               257
r2             0x0                 0
(gdb) tbreak *($lr & ~1)
(gdb) continue
Temporary breakpoint 5, kos_mutex_unlock (m=0x20020164 <__lock___sfp_recursive_mutex>) at .../user/src/mutex.cc:53
(gdb) p/x $r0
$3 = 0x101
(gdb) x/xw $w
0x20020164 <__lock___sfp_recursive_mutex>:	0x00000000
```

The first compare-and-swap of the run is root's, in the init program (`.kickos_image0_text`): its
image's start takes and gives back the C library's stream lock (`kickos_image_start_once`,
`user/src/image_start.cc`). The take swaps 0 for 257, root's id, and returns 0, what it found. The
release swaps 257 back for 0 and returns 257. Breakpoints 1 and 2 never stopped in between: the
kernel's mutex code did not run for either call.

**Why, and the contract:** [Book: An atomic buys definedness, not atomicity](../book/an-atomic-buys-definedness-not-atomicity.md),
[Reference: porting, "Compare-and-swap at both levels"](../reference/porting.md),
[Reference: invariants](../reference/invariants.md) (`user-cas-fails-across-a-return`)

### Stop 4: the C library's locks are mutex words
**Where:** `user/src/newlib_lock.cc`, `holder_of`, `libc_lock_take`, `libc_lock_acquire`,
`libc_lock_try_acquire`, `libc_lock_release`, `refuse_inversion`, `kos_libc_malloc_lock`,
`kos_libc_file_lock`; `user/src/toolchain_layout.cc`; `user/include/kickos/sys.h`,
`kickos_mutex_lock_entry`

The C library (newlib) protects its own shared state, the `FILE` buffers and the heap, with locks.
It lets the system supply them by defining the `__retarget_lock_*` functions. KickOS gives each
lock newlib takes its own mutex word. newlib's lock type, `struct __lock`, is a mutex word and a
depth (`user/src/toolchain_layout.cc` checks that layout). The locks newlib names are objects
defined in `newlib_lock.cc`, among them `__lock___sfp_recursive_mutex` (the stream table) and
`__lock___malloc_recursive_mutex` (the heap), and each `FILE` holds its own. They sit in the
static data of whatever owns the heap, so each address space has its own: on this MPU board, each
program image. A `printf` does not wait behind another thread's allocation, and the kernel holds
nothing for these locks until a thread has to wait.

newlib nests its locks (`printf` can take a `FILE` lock and then the stream table's), and one
mutex is not recursive. So the recursion is done here, and the word itself says who holds it:

```cpp
    void libc_lock_acquire(_LOCK_T lock)
    {
        uint32_t const self = kickos_self_lock_id();
        refuse_inversion(lock, self);
        if (holder_of(lock) == self)
        {
            lock->__depth++;
            return;
        }
        (void)libc_lock_take(lock, KOS_NEVER);
    }
```

`holder_of` reads the owner bits of the word. The word names the caller only while the caller
holds it, so a thread that finds its own id there really is the holder, and only the holder
touches `__depth`. A nested take is a load, a compare and an add.

`libc_lock_take` adds the rules a C library needs. A cancelled wait
(`-KOS_ECANCELED`) asks again through `kickos_mutex_lock_entry`, straight to the kernel and never
through the compare-and-swap. So the cancelled thread ends at that kernel entry, and never takes, with
no entry at all, a lock that was freed meanwhile. `-KOS_EBUSY`, a try (`libc_lock_try_acquire`)
that found the lock held, returns false. Any other refusal traps the thread, and so does
`-KOS_EOWNERDEAD`: a heap, a stream or an environment that a dead thread left half edited would
corrupt every later call silently. `refuse_inversion` traps a thread that takes any other lock
while it holds malloc's, since newlib never takes them in that order. A program that needs the
word itself, for instance to try it, gets it from `kos_libc_file_lock(stream)` or
`kos_libc_malloc_lock()`.

**Try it:** on `libcrace`, `break main`, `continue`, `delete`, `break kos_mutex_lock`, `continue`,
`bt 7`:

```
#0  kos_mutex_lock (m=0x20010770 <__lock___sfp_recursive_mutex>, until=...) at .../user/src/mutex.cc:41
#1  0x0001435c in (anonymous namespace)::libc_lock_take (lock=0x20010770 <__lock___sfp_recursive_mutex>, until=...) at .../user/src/newlib_lock.cc:65
#2  0x00015746 in __sfp_lock_acquire () at .../newlib/libc/stdio/findfp.c:267
#3  __sinit (s=0x20024000) at .../newlib/libc/stdio/findfp.c:245
#4  0x00017580 in _vfprintf_r (data=0x20024000, fp=0x20010820 <__sf+108>, fmt0=0x1d091 "libcrace: %d workers x %d rounds\n", ...) at .../newlib/libc/stdio/vfprintf.c:596
#5  0x00015b38 in printf (fmt=0x1d091 "libcrace: %d workers x %d rounds\n") at .../newlib/libc/stdio/printf.c:56
#6  0x00013240 in main () at .../user/apps/common/libcrace/main.cc:578
```

Then `finish` twice (the lock returns `0`, the take `true`) and print the lock and the id in
`main`'s cell. `s`, `__sinit`'s argument, is `main`'s C library state, so its cell ends 384 bytes
on (Stop 2):

```
(gdb) p/x *(struct __lock*)0x20010770
$3 = {__word = 0x2, __depth = 0x1}
(gdb) x/wx (char*)s + 380
0x2002417c:	0x00000002
```

The stream table's lock now holds `main`'s id, 2 (slot 1, generation 0), at depth 1. The take is
inlined into newlib's `__sfp_lock_acquire`, so the second `finish` lands in `__sinit`.

**Why, and the contract:** [Book: What's under #include](../book/whats-under-include-libc-and-the-cxx-runtime.md),
[Reference: invariants](../reference/invariants.md) (`libc-locks-belong-to-the-heap-owner`)

### Stop 5: the kernel's entry: two syscalls that take an address
**Where:** `kernel/syscall/syscall.cc`, `syscall_dispatch`, `syscall_body`, the `KOS_SYS_MUTEX_LOCK`
and `KOS_SYS_MUTEX_UNLOCK` cases; `user/src/mutex.cc`, `kickos_mutex_lock_entry`

The kernel's part begins only when the compare-and-swap found the word held. The two arms are
short:

```cpp
        case KOS_SYS_MUTEX_LOCK:
        {
            if (not ktime_limit_kind_ok(a3))
            {
                return static_cast<uint64_t>(-KOS_EINVAL);
            }
            // -KOS_EOWNERDEAD is negative but still an ACQUIRE.
            return static_cast<uint64_t>(
                mutex_lock(a0, ktime_limit_word(a1, a2), static_cast<uint32_t>(a3)));
        }
        case KOS_SYS_MUTEX_UNLOCK:
        {
            if (a1 > 1u)
            {
                return static_cast<uint64_t>(-KOS_EINVAL);
            }
            return static_cast<uint64_t>(mutex_unlock(a0, a1 != 0));
        }
```

`a0` is the word's address and nothing more: there is no handle to resolve and no right to check.
For the unlock, `a1` is 1 when the C++ library gives back a dead holder's mutex unrepaired.
For the lock, `a1` and `a2` are the two halves of the limit word, and `a3` its kind, which must name the
monotonic or the realtime clock.
The kernel treats the address, and what the word holds, as hostile input (Stop 7). Neither arm
opens the kernel's critical section, the `IrqLock`. `mutex_lock` may park, and the parked thread
must read its result with the critical section closed (Stop 10), so both functions open a short
`IrqLock` of their own for each attempt.

One more line, in the dispatcher, is about the unlock:

```cpp
    if (caller->cancel_kind != CANCEL_NONE and not caller->dying and nr != KOS_SYS_MUTEX_UNLOCK
        and nr != KOS_SYS_WORD_WAKE)
    {
        sched::exit_current(KOS_EXIT_CANCELLED, sched::EXIT_RETURN);
    }
```

A cancelled thread ends at its next syscall entry
([Fault and kill](09-fault-and-kill.md)). The unlock is one of two exceptions, the word wake of
Stop 15 being the other: a holder cancelled while it runs gives the lock back, and dies at its next
entry. Without it, a cancelled holder whose release had
a waiter would die holding the lock, and the waiter would be told `-KOS_EOWNERDEAD` about state its
holder had finished changing.

**Try it:** on `libcrace`, `break kickos::mutex_lock`, `continue`:

```
Breakpoint 1, kickos::mutex_lock (va=va@entry=536938336, limit_word=18446744073709551615, kind=kind@entry=0) at .../kernel/sync/sync.cc:994
(gdb) bt
#0  kickos::mutex_lock (va=va@entry=536938336, limit_word=18446744073709551615, kind=kind@entry=0) at .../kernel/sync/sync.cc:994
#1  0x00006d18 in (anonymous namespace)::syscall_body (nr=24, a0=536938336, a1=4294967295, a2=4294967295, a3=0, a4=0) at .../kernel/syscall/syscall.cc:500
#2  syscall_dispatch (nr=<optimized out>, a0=536938336, a1=4294967295, a2=4294967295, a3=0, a4=0) at .../kernel/syscall/syscall.cc:431
#3  0x00000e0e in svc_trampoline () at .../arch/arm/armv7m/switch.S:690
(gdb) p/x va
$1 = 0x20010760
(gdb) p $k->currents.cells[0]->name
$2 = "mvictim\000\000\000\000\000\000\000\000"
(gdb) p/x *(unsigned*)va
$3 = 0x3
(gdb) info symbol va
__lock___malloc_recursive_mutex in section .kickos_image1_bss
```

`nr=24` is `KOS_SYS_MUTEX_LOCK`, and `a0` is the word's address, `0x20010760`: malloc's lock in
`main`'s image. `a1` and `a2` are all ones, no limit (`KOS_NEVER`), and `a3` is 0,
`KOS_LIMIT_MONOTONIC`. The first contended lock of the run is `mvictim`'s, one of `main`'s
witnesses. It wants malloc's lock while `mholder` holds it (id 3: slot 2, generation 0). The
backtrace stops at `svc_trampoline` because the user frames are on the other stack (the process
stack, PSP).

**Why, and the contract:** [Book: The syscall path](../book/the-syscall-path-trap-dispatch-return.md),
[Reference: invariants](../reference/invariants.md) (`a-cancel-reaches-every-park`)

### Stop 6: the kernel keeps a record only while a thread waits
**Where:** `kernel/include/kickos/word_record.h`, `struct WordRecord`; `kernel/include/kickos/instance.h`,
`Kernel::word_records`, `word_active`; `kernel/include/kickos/pool_storage.h`; `kernel/include/kickos/thread.h`, `Thread` fields `prio`,
`base_prio`, `held_list`, `wait_kind`, `wait_obj`, `wait_va`, `wait_result`

```cpp
    struct WordRecord
    {
        // The word's physical address (kickos/word.h).
        arch_phys_addr_t key = 0;
        Thread* owner = nullptr;
        List waiters;
        WordRecord* next_held = nullptr;   // intrusive link in the owner's held list
        WordRecord* prev_active = nullptr; // intrusive links in the kernel's active list
        WordRecord* next_active = nullptr;
        WordKind kind = WordKind::FREE;
    };
```

This is not the mutex: the mutex is the word. This is the kernel's **record** of a word that some
thread waits on. It lives only while it has a waiter: it is taken at the first park on a word and
freed when its last waiter leaves. `kind` says how the word is used: `PI` for a mutex, `PLAIN`
for a word threads wait on without an owner, such as a semaphore's (Stop 15), and `FREE` for a
record nobody uses. A record is one kind for its whole life, and a call of the other kind on the
same word is refused. While a mutex's record lives, `owner` is the authority on who holds the
word, never the word itself. `owner` and `next_held` mean something only in a `PI` record. `key`
is the word's physical address, so two threads find the same record only when they name the same
memory (Stop 7). `waiters` is a **wait queue**,
the same intrusive list of parked threads every blocking object uses ([sleep](03-sleep.md) met
it). `next_held` chains every record one thread owns into that thread's `held_list`. Priority
inheritance needs that list to answer "who is waiting on anything I hold?". `prev_active` and
`next_active` chain the live records both ways into the kernel's list, `word_active`, so a record
whose last waiter leaves comes off it in one step.

The records sit in a fixed array in the system's pool storage (`kickos_kernel_pools.word_records`,
which `Kernel::word_records` spans), one per thread slot. The system's composition sets how many
thread slots there are. One record per thread slot is always enough: each waiter parks on one
record, and a record with no waiter is free, so there are never more live records than threads.
There is no heap in the kernel, and no budget per mutex: a program may use as many words as it
likes.

The other half of the state is on the threads. Each `Thread` carries two priorities: `prio`, the
**effective** priority the scheduler reads, and `base_prio`, the one it was given. Inheritance only
ever raises `prio`. A parked thread also carries a **wait edge**: `wait_kind` (what it waits for)
and `wait_obj` (for a mutex, the record), plus `wait_va`, the address through which it named the
word, and `wait_result`, where whoever wakes it writes the outcome.

**Try it:** on `libcrace`, `break kickos::mutex_lock`, `continue`:

```
(gdb) p kickos_kernel_pools.thread_slots
$1 = 7
(gdb) p $a = $k->word_active
$2 = (kickos::WordRecord *) 0x20003798 <kickos::(anonymous namespace)::system_pools+11352>
(gdb) p *$a
$3 = {key = 536938288, owner = 0x0 <g_isr_vector>, waiters = {head = 0x2000305c <...>, tail = 0x2000305c <...>}, next_held = 0x0 <g_isr_vector>, prev_active = 0x0 <g_isr_vector>, next_active = 0x0 <g_isr_vector>, kind = kickos::WordKind::PLAIN}
(gdb) p ((kickos::Thread*)((char*)$a->waiters.head - (unsigned)&((kickos::Thread*)0)->link))->name
$4 = "mholder\000\000\000\000\000\000\000\000"
```

This system has 7 thread slots, so 7 records. At the first contended lock of the run, one record
is live, and it is not a mutex's: it is a `PLAIN` record with no owner, and its one waiter is
`mholder`, parked on a semaphore until `main` lets it release malloc's lock. The last command
turns the queue's link back into its thread.

**Why, and the contract:** [Book: The blocking substrate](../book/the-blocking-substrate-one-wait-wake-primitive.md),
[Reference: invariants](../reference/invariants.md) (`mutex-owner-death-reaches-the-next-taker`)

### Stop 7: the contended entry reads the word
**Where:** `kernel/sync/sync.cc`, `mutex_lock`, `lock_attempt`, `record_find`, `record_take`,
`owner_resolve`; `kernel/syscall/word.cc`, `word_open`, `word_could_hold`;
`kernel/include/kickos/word.h`, `WordAccess`

`mutex_lock` calls `lock_attempt` in a loop, each attempt inside its own `IrqLock`. An attempt
whose compare-and-swap fails drops the lock and starts again from the top, so a cancelled thread
reaches its death point, and a word that keeps changing makes only the threads writing it spin.
One attempt, in order:

1. **The cancel check** (`park_cancel_pending`). A thread told to die exits here, before it
   changes anything.
2. **`WordAccess word(c, va, &w)`**: may the caller name this word, what does it name, and can
   the kernel reach it? Its `word_open` refuses a misaligned word (`-KOS_EINVAL`), a word the
   caller cannot write (`-KOS_EFAULT`), and a word in uncached or device memory or in the AMP
   partition's shared memory (`-KOS_EINVAL`). It answers the **key** in `w`: the word's physical
   address. On this MPU board that is the address itself. On a board with an MMU it is the frame
   the address maps to, so one piece of memory mapped at two addresses, in one address space or
   two, is one mutex. Nothing reads the word before this check.
3. **`word.load()`**: the read. The kernel reaches a user word only through a `WordAccess`, one per
   attempt, and its reads and writes go through it. On a board with an MMU it holds the kernel's
   own mapping of the word's page, taken in the walk that found the frame, from the first read to
   the last write, and lets it go before the park. On a board without one it is inline, a plain
   access at the word's own address.
4. **`record_find(w.key)`**: does a thread already wait on this word?
   - With a record, the record is the authority. A `PLAIN` record, a word other threads wait on
     as a semaphore, is `-KOS_EINVAL`. A word whose owner bits disagree with
     `m->owner` was broken by a writer: `-KOS_EINVAL`, and nothing is written. A record the caller
     owns is `-KOS_EDEADLK`. A cleared `KOS_WORD_WAITERS` is set again. The holder is the record's
     owner.
   - With no record, the holder is whoever the word names. A word that is 0 now was freed
     meanwhile: one compare-and-swap takes it and the call returns 0. The caller's own id is
     `-KOS_EDEADLK`. Any other id goes to `owner_resolve`.
5. **A try** answers here, with no boost, no deadline and no park: `KOS_POLL` answers
   `-KOS_EBUSY`, and any other deadline that has already passed answers `-KOS_ETIMEDOUT`.
6. **Pass 1**, the cycle check of Stop 12.
7. **The record.** With none yet, a compare-and-swap sets `KOS_WORD_WAITERS` in the word and
   `record_take` keys a free record on the word, owned by the holder, on the holder's held list
   and the active list. The caller's `wait_va` becomes `va`.
8. **The park** on the record's queue (Stop 9), then **pass 2**, the boost of Stop 11, then the
   deadline, then the switch away.

Every refusal and every retry comes before step 7, and step 7 leads only to the park.

The id read from the word is only a candidate:

```cpp
        Thread* owner_resolve(uint32_t id, WordRef const& w)
        {
            uint32_t const slot = id & LOCK_ID_SLOT_MASK;
            if (slot == 0 or slot > static_cast<uint32_t>(kernel().threads.count()))
            {
                return nullptr;
            }
            Thread* const t = &kernel().threads.slots()[slot - 1u];
            // INACTIVE is a slot never used or still being built, which has held nothing.
            if (t->state == ThreadState::EXITED or t->state == ThreadState::INACTIVE or t->dying
                or t->lock_id != id or not word_could_hold(t, w))
            {
                return nullptr;
            }
            return t;
        }
```

The kernel acts on the id only when its slot holds a live thread that is not on its way out
(`dying`), with exactly that id (so the generation matches), and that could have written this word
with its own memory access (`word_could_hold`). On this board that means its task's MPU regions,
or its own stack, let it write the word. Any other id names no live holder (Stop 8). So a forged word can make the
kernel boost only a thread that could have taken the lock itself.

Each task's static data sits in its own image's window, so a word naming a live thread of
another task, in memory only the forger's task can write, is taken as a dead holder's:
`t_mutex_forged_foreign` in `user/apps/common/selftest/selftest_word.cc` checks that its lock
answers `-KOS_EOWNERDEAD` with no park. A forged id still reaches a thread that can write the same
memory: a thread of the forger's own task, or of a task that shares a window with it. The kernel
then boosts that thread to the waiter's priority, possibly above the priority ceiling of its own
task, for as long as the waiter waits. A try of such a word tells the forger whether that thread is
alive: `-KOS_EBUSY` for a live one, `-KOS_EOWNERDEAD` for a dead one. On a translating board the
named thread's space must map the forger's own frame, so a forged id in private memory is stolen
as dead.

**Try it:** on `libcrace`, `mvictim`'s lock again, with one breakpoint per step. Each `finish`
returns to `lock_attempt`:

```
(gdb) break kickos::mutex_lock
(gdb) continue
(gdb) p/x va
$1 = 0x20010760
(gdb) p $a = $k->word_active
$2 = (kickos::WordRecord *) 0x20003798 <kickos::(anonymous namespace)::system_pools+11352>
(gdb) delete
(gdb) break kickos::word_open
(gdb) continue
Breakpoint 2, kickos::word_open (c=c@entry=0x200031b8 <...>, va=va@entry=536938336, out=out@entry=0x20001a80 <...>, word=word@entry=0x20001a68 <...>) at .../kernel/syscall/word.cc:191
(gdb) p $o = out
$3 = (kickos::WordRef *) 0x20001a80 <kickos::(anonymous namespace)::system_pools+3904>
(gdb) finish
Value returned is $4 = 0
(gdb) p/x *$o
$5 = {key = 0x20010760, space = 0x0, va = 0x20010760}
(gdb) delete
(gdb) break kickos::WordAccess::load
Breakpoint 3 at 0x5c82: kickos::WordAccess::load. (4 locations)
(gdb) continue
Breakpoint 3.1, kickos::WordAccess::load (this=0x20001a68 <...>) at .../kernel/include/kickos/word.h:126
(gdb) finish
(gdb) p/x *(unsigned*)$o->va
$6 = 0x3
(gdb) delete
(gdb) break kickos::word_could_hold
(gdb) continue
Breakpoint 4, kickos::word_could_hold (t=0x20003040 <kickos::(anonymous namespace)::system_pools+9472>, w=...) at .../kernel/syscall/word.cc:210
(gdb) p t->name
$7 = "mholder\000\000\000\000\000\000\000\000"
(gdb) p/x t->lock_id
$8 = 0x3
(gdb) finish
0x00005dfc in kickos::(anonymous namespace)::owner_resolve (id=3, w=...) at .../kernel/sync/sync.cc:572
Value returned is $9 = true
(gdb) delete
(gdb) break arch_cas_u32
(gdb) continue
Breakpoint 5, arch_cas_u32 (word=0x20010760 <__lock___malloc_recursive_mutex>, expected=expected@entry=0x20001a64 <...>, desired=desired@entry=2147483651) at .../arch/include/kickos/arch/atomic_cas_masked.h:17
(gdb) p/x *expected
$10 = 0x3
(gdb) p/x desired
$11 = 0x80000003
(gdb) finish
Value returned is $12 = true
(gdb) p/x *(unsigned*)$o->va
$13 = 0x80000003
(gdb) delete
(gdb) break kickos::wq_park
(gdb) continue
Breakpoint 6.2, kickos::(anonymous namespace)::lock_attempt (lock=..., c=0x200031b8 <...>, va=536938336, ...) at .../kernel/sync/sync.cc:717
(gdb) p $m = m
$14 = (kickos::WordRecord *) 0x200037c0 <kickos::(anonymous namespace)::system_pools+11392>
(gdb) p/x *$m
$15 = {key = 0x20010760, owner = 0x20003040, waiters = {head = 0x0, tail = 0x0}, next_held = 0x0, prev_active = 0x0, next_active = 0x20003798, kind = 0x1}
(gdb) p $m->owner->name
$16 = "mholder\000\000\000\000\000\000\000\000"
(gdb) p $m->owner->held_list == $m
$17 = true
(gdb) p $k->word_active == $m
$18 = true
(gdb) p $m->next_active == $a
$19 = true
(gdb) p/x c->wait_va
$20 = 0x20010760
```

Read it in order. `mholder`'s semaphore record (Stop 6) is already on the active list. `word_open`
accepts the word, and the key is the address itself (this board has no address spaces, so `space`
is null). `WordAccess::load` is inline in its four callers, the lock's, the unlock's, the word
wait's and the word wake's, so the breakpoint has four locations and `finish` prints no value: the
word holds `0x3`, `mholder`'s id. `word_could_hold` is asked about `mholder` and answers true, so
the holder is live. The compare-and-swap, `arch_cas_u32` in the one-core form this board builds,
sets the waiters bit: `0x3` becomes `0x80000003`. `wq_park` is inlined at four places, so gdb
stops at the one in `lock_attempt`. There the record is a `PI` one (`kind` 1) keyed on the word,
owned by `mholder`, first on `mholder`'s held list and at the head of the active list, ahead of
the semaphore's record, and `mvictim`'s `wait_va` is the word's address. The record's queue is
still empty: `wq_park` appends `mvictim` next.

**Why, and the contract:** [Reference: invariants](../reference/invariants.md)
(`mutex-word-is-keyed-on-its-memory`, `ring0-reaches-user-pages-only-through-kaccess`),
[Book: Priority inheritance](../book/priority-inheritance-lending-urgency.md)

### Stop 8: a dead holder's word is taken, and the taker is told
**Where:** `kernel/sync/sync.cc`, `lock_attempt` (the branch with no record), `owner_resolve`;
`user/apps/common/selftest/main.cc`, `t_mutex_owner_died_nowaiter`, `od_solo_owner`

A thread that dies holding a word that nobody waits for was never on the kernel's books. Its id
stays in the word, and that id is the mark. The next taker's compare-and-swap fails, since the word
is not 0, so it enters the kernel. There it finds no record, and `owner_resolve` finds the id dead.
The kernel then takes the word for the caller with one compare-and-swap, from the dead id to the
caller's id, and answers `MUTEX_OWNER_DIED`, which is `-KOS_EOWNERDEAD`:

```cpp
                    if (t == nullptr)
                    {
                        uint32_t expected = v;
                        if (not word.cas(&expected, c->lock_id))
                        {
                            return Attempt::RETRY;
                        }
                        *rc = 0;
                        if (id != 0)
                        {
                            *rc = static_cast<int>(MUTEX_OWNER_DIED);
                        }
                        return Attempt::ANSWERED;
                    }
```

Exactly one taker is told: its own id replaces the dead one, so the next taker finds a live holder
or a free word. The holder's id was written by its own compare-and-swap, so there is no moment at
which the word is held and names nobody. A thread ended between any two of its instructions leaves
the word free or naming itself. A dead id reads as live only when the generation of its slot has
gone all the way round to the same value and a new thread there could write the word. The
invariant below states that limit. A holder that dies with waiters is the other case: its death
hands the word to a waiter (Stop 14).

**Try it:** on `selftest`. In `t_mutex_owner_died_nowaiter`, `odSolo` locks a fresh word and exits,
and then `main` locks it. Stop on that word. `0xff` is the slot mask of this build, and the
thread pool is `kickos_kernel_pools.threads`:

```
(gdb) break kickos::mutex_lock if va == (unsigned)&'(anonymous namespace)::g_ods_m'
(gdb) continue
(gdb) p $va = va
$1 = 536939008
(gdb) p $k->currents.cells[0]->name
$2 = "main", '\000' <repeats 11 times>
(gdb) p/x $k->currents.cells[0]->lock_id
$3 = 0x2
(gdb) p/x *(unsigned*)va
$4 = 0x1a06
(gdb) p $s = &kickos_kernel_pools.threads[(*(unsigned*)va & 0xff) - 1]
$5 = (kickos::Thread *) 0x20004868 <kickos::(anonymous namespace)::system_pools+15656>
(gdb) p $s->name
$6 = "odSolo\000\000\000\000\000\000\000\000\000"
(gdb) p $s->state
$7 = {v_ = kickos::ThreadState::EXITED}
(gdb) p/x $s->lock_id
$8 = 0x1a06
(gdb) p $k->word_active
$9 = (kickos::WordRecord *) 0x0 <g_isr_vector>
(gdb) finish
Value returned is $10 = -142
(gdb) p/x *(unsigned*)$va
$11 = 0x2
```

The word holds `0x1a06`: the low eight bits are 6, so slot 5, and the generation above them is 26.
Slot 5 is `odSolo`, with that same id, and `EXITED`. Nobody waits, so there is no record. The lock
returns `-142`, `-KOS_EOWNERDEAD`, and the word now holds `main`'s id, 2.

**Why, and the contract:** [Book: Priority inheritance, "Owner-died"](../book/priority-inheritance-lending-urgency.md),
[Reference: invariants](../reference/invariants.md) (`mutex-owner-death-reaches-the-next-taker`)

### Stop 9: the contended lock parks the caller
**Where:** `kernel/sync/sync.cc`, `mutex_lock`, `lock_attempt` (the two passes and the park),
`wq_park`, `wq_block`, `park_queueless`, `pi_raise`; `kernel/include/kickos/thread.h`,
`Thread::wait_mutex`, `WAIT_MUTEX`

When a live thread holds the word, the caller must wait, and it lends its priority down the chain
of holders (Stops 11 and 12). The walk follows `wait_mutex()`: for a thread parked on a mutex it
returns that record, and for every other kind of wait it returns null. It runs
twice. Pass 1 only reads, before anything is written: if the chain leads back to the caller and no
wait on it has a deadline, the caller's included, locking would deadlock, and the call returns
`-KOS_EDEADLK` having written nothing. Then the
caller parks on the record's queue (`wq_park`), and only then does pass 2 (`pi_raise`) do the
boosting, so the recomputes it triggers already count the caller as a waiter. Then the deadline is
armed and the scheduler switches away. In `libcrace` all workers share priority 10, so pass 2
stops at its first test (`o->prio >= p`) and boosts nothing.

The switch is the last thing `lock_attempt` does. Back in `mutex_lock`, with the critical section
closed, comes the resume:

```cpp
            if (got == Attempt::PARKED)
            {
                break;
            }
        }
        // The wait_result read must be BOTH outside the critical section AND after the
        // barrier, or it returns the pre-block value.
        wq_confirm_resume(c, epoch);
        return static_cast<int>(c->wait_result);
```

`wq_park` is the shared park of every blocking object that lends along the way. It marks the
thread `BLOCKED`, takes it off the ready list, seats the wait edge (`WAIT_MUTEX` and the record),
and appends it to the record's `waiters`. It returns the thread's `switch_count` before the
switch, called the epoch. `wq_block` is the same park followed at once by the switch, for the
objects that lend nothing:

```cpp
    uint32_t wq_park(List& q, WaitKind kind, void* obj, Held held)
    {
        Thread* c = sched::current();
        uint32_t const epoch = park_queueless(c, kind, obj, held);
        c->wait_queue = &q;
        q.push_back(&c->link);
        return epoch;
    }

    uint32_t wq_block(List& q, WaitKind kind, void* obj, Thread* woken, Held held)
    {
        uint32_t const epoch = wq_park(q, kind, obj, held);
        sched::reschedule(woken, held);
        return epoch;
    }
```

The lock's own tail, after the park:

```cpp
            *epoch = wq_park(ask)(m->waiters, WAIT_MUTEX, m, lock);
            // Pass 2, with c on the waiters its recomputes read.
            pi_raise(t, c->prio, lock);
            ktime_limit_arm(c, limit, lock);
            sched::reschedule(nullptr, lock);
            return Attempt::PARKED;
```

The edge and the queue link are written by the same call, inside the same critical section.
Another locker walking the chain a moment later must already see this thread as "waiting on this
record", or it would stop the walk one hop short.

The queue is not sorted. A thread is appended at the tail, and the waker scans for the highest
priority at pop time. That is what lets a boost change a parked thread's priority with no re-queue.

**Try it:** on `libcrace`, stop at a worker's contended lock. The condition reads the running
thread's name from `$k->currents.cells[0]`, which skips the witnesses `main` runs before its workers
start. Save the thread and the word:

```
(gdb) break kickos::mutex_lock if $_streq($k->currents.cells[0]->name, "racer")
(gdb) continue
(gdb) p $c = $k->currents.cells[0]
$1 = (kickos::Thread *) 0x20003040 <kickos::(anonymous namespace)::system_pools+9472>
(gdb) p $c->prio
$2 = 10 '\n'
(gdb) p/x *(unsigned*)va
$3 = 0x504
(gdb) p $va = va
$4 = 536938336
(gdb) p $k->word_active
$5 = (kickos::WordRecord *) 0x20003798 <kickos::(anonymous namespace)::system_pools+11352>
```

The word is malloc's lock, and it holds `0x504`, another worker's id (slot 3, generation 5), with
no waiters bit yet. The one active record is a semaphore's: a thread waits elsewhere. Now `delete`,
`break kickos::mutex_unlock if va == $va`, `continue`. The holder is giving the word back, and the
worker you saved is parked:

```
(gdb) p $k->currents.cells[0] == $c
$6 = false
(gdb) p $c->state
$7 = {v_ = kickos::ThreadState::BLOCKED}
(gdb) p $c->wait_kind
$8 = kickos::WAIT_MUTEX
(gdb) p $c->wait_obj
$9 = (void *) 0x200037c0 <kickos::(anonymous namespace)::system_pools+11392>
(gdb) p/x $c->wait_va
$10 = 0x20010760
(gdb) p $m = (kickos::WordRecord*)$c->wait_obj
$11 = (kickos::WordRecord *) 0x200037c0 <kickos::(anonymous namespace)::system_pools+11392>
(gdb) p/x $m->key
$12 = 0x20010760
(gdb) p $m->owner == $k->currents.cells[0]
$13 = true
(gdb) p $m->owner->prio
$14 = 10 '\n'
(gdb) p/x *(unsigned*)va
$15 = 0x80000504
(gdb) p/x $m->owner->lock_id
$16 = 0x504
```

The record is keyed on malloc's lock word, its owner is the thread unlocking, and the word now
carries the waiters bit, which is why this unlock entered the kernel. All workers have the same
name, `racer`, so compare thread addresses, not names.

**Why, and the contract:** [Book: The blocking substrate](../book/the-blocking-substrate-one-wait-wake-primitive.md),
[Reference: invariants](../reference/invariants.md) (the deferred-switch entries)

### Stop 10: the holder unlocks and hands the word over
**Where:** `kernel/sync/sync.cc`, `mutex_unlock`, `unlock_attempt`, `wq_peek_highest`,
`wq_pop_highest`, `transfer_to`, `record_free`, `wq_confirm_resume`;
`kernel/include/kickos/word.h`, `WordAccess`; `kernel/sched/sched.cc`, `sched::wake`

`unlock_attempt` starts as the lock does: the `WordAccess` and its load, `record_find`. With no record, the
waiters bit is left over from a waiter that left (Stop 14): if the word names the caller, one
compare-and-swap sets it to 0 (or to the mark of a dead holder, when the mutex is given back
unrepaired), and otherwise the answer is `-KOS_EPERM`. With a record, the caller
must be its owner, and the unlock does not free the word for the waiters to race for. It gives the
word directly to one of them:

```cpp
                // The next holder comes from the record, never from the word.
                Thread* const next = wq_peek_highest(m->waiters);
                KICKOS_ASSERT(next != nullptr); // a record lives only while it has a waiter
                uint32_t handed = next->lock_id;
                if (m->waiters.head != m->waiters.tail)
                {
                    handed = handed | KOS_WORD_WAITERS;
                }
                word.store(handed);
            }
            held_remove(c, m);
            Thread* const woken = wq_pop_highest(m->waiters);
            intptr_t told = 0;
            if (dead)
            {
                told = MUTEX_OWNER_DIED;
            }
            transfer_to(m, woken, told);
            if (m->waiters.empty())
            {
                held_remove(woken, m);
                record_free(m);
            }
            uint8_t const np = thread_effective_prio(c);
            if (np != c->prio)
            {
                sched::set_prio(c, np, lock);
            }
            sched::wake(woken, lock);
```

`wq_peek_highest` walks the queue and keeps the first thread with the strictly highest `prio`, so
among equals the one that waited longest wins (FIFO). The kernel writes that thread's id into the
word, with the waiters bit while others still wait, through the unlocker's own view of the word.
Then the record moves. The pop unlinks the winner and **clears its wait edge**. `transfer_to` makes
it the record's owner, writes `0` to its `wait_result` (a normal grant) and pushes the record onto
its held list. If it was the last waiter, the record is freed at once: the new holder holds the
word, and the kernel forgets it. The releaser's priority is recomputed over what it still holds.
Last, `sched::wake` moves the new holder to `READY` and lets the scheduler decide whether it runs
now.

Everything the waiter needs is written **by the waker**, while the waiter is still parked. A parked
thread never clears its own edge or writes its own result. On this Cortex-M the switch is deferred:
the kernel pends PendSV and the switch happens once the critical section ends. If the waiter cleared
its own edge after waking, there would be a window where it is still parked but already looks like
it waits on nothing.

That deferred switch is also why the waiter's side has a barrier. When `sched::reschedule`
returns inside `lock_attempt`, the thread may not have switched out yet. `wq_confirm_resume` spins until the
thread's `switch_count` has moved past the epoch, which proves a real switch out and back in
happened. Only then is `wait_result` the waker's value.

**Try it:** on `libcrace`, stop at a hand-over between two workers. `up` shows the unlock's own
variables, and `down` comes back before `finish`. The condition turns the queue's first link back
into its thread, as in Stop 6:

```
(gdb) break kickos::wq_pop_highest if $_any_caller_is("kickos::mutex_unlock", 2) && $_streq(((kickos::Thread*)((char*)q.head - (unsigned)&((kickos::Thread*)0)->link))->name, "racer")
(gdb) continue
(gdb) up
#1  0x00005f0c in kickos::(anonymous namespace)::unlock_attempt (lock=<synthetic pointer>..., c=0x20003040 <...>, va=536938336, rc=<synthetic pointer>) at .../kernel/sync/sync.cc:776
(gdb) p $m = m
$1 = (kickos::WordRecord *) 0x200037c0 <kickos::(anonymous namespace)::system_pools+11392>
(gdb) p $c = c
$2 = (kickos::Thread *) 0x20003040 <kickos::(anonymous namespace)::system_pools+9472>
(gdb) p $c->name
$3 = "racer\000\000\000\000\000\000\000\000\000\000"
(gdb) p/x *$m
$4 = {key = 0x20010760, owner = 0x20003040, waiters = {head = 0x200031d4, tail = 0x200031d4}, next_held = 0x0, prev_active = 0x0, next_active = 0x20003798, kind = 0x1}
(gdb) p/x *(unsigned*)va
$5 = 0x504
(gdb) p/x c->lock_id
$6 = 0x803
(gdb) down
(gdb) finish
Value returned is $7 = (kickos::Thread *) 0x200031b8 <kickos::(anonymous namespace)::system_pools+9848>
(gdb) p $w = $
$8 = (kickos::Thread *) 0x200031b8 <kickos::(anonymous namespace)::system_pools+9848>
(gdb) p $w->name
$9 = "racer\000\000\000\000\000\000\000\000\000\000"
(gdb) p $w->state
$10 = {v_ = kickos::ThreadState::BLOCKED}
(gdb) p $w->wait_kind
$11 = kickos::WAIT_NONE
(gdb) p/x $w->lock_id
$12 = 0x504
```

The store has happened before the pop: the word already holds `0x504`, the next holder's id, with
no waiters bit since it was the only waiter, while the record still names the releaser (`0x803`)
as owner. The waiter is still `BLOCKED`, but its edge is already gone. Now `delete`,
`break kickos::sched::wake if t == $w`, `continue`:

```
(gdb) p $w->wait_result
$13 = 0
(gdb) p $w->held_list
$14 = (kickos::WordRecord *) 0x0 <g_isr_vector>
(gdb) p/x *$m
$15 = {key = 0x0, owner = 0x0, waiters = {head = 0x0, tail = 0x0}, next_held = 0x0, prev_active = 0x0, next_active = 0x0, kind = 0x0}
(gdb) p $c->held_list
$16 = (kickos::WordRecord *) 0x0 <g_isr_vector>
(gdb) p $c->prio
$17 = 10 '\n'
(gdb) finish
(gdb) p $w->state
$18 = {v_ = kickos::ThreadState::READY}
```

The new holder's result is 0, a normal grant. It was the last waiter, so the record was freed at
the hand-over: it is on nobody's held list and reads all zero, `FREE`. The new holder is `READY`.
It does not run yet: it has the same priority as the releaser, which keeps the CPU until its slice
ends. A hand-over with more than one waiter keeps the record, owned by the new holder and first on
its held list, and stores the id with the waiters bit. The `libcrace` runs these captures come
from showed none, since each task runs only two workers.

For the waiter's side, start again with
`break kickos::wq_confirm_resume if $_caller_is("kickos::mutex_lock") && $_streq(c->name, "racer")`,
`continue`:

```
Breakpoint 1.1, kickos::wq_confirm_resume (c=0x200031b8 <kickos::(anonymous namespace)::system_pools+9848>, epoch=2) at .../kernel/sync/sync.cc:73
(gdb) p c->switch_count
$1 = {v_ = {... _M_i = 3}, ...}
(gdb) delete
(gdb) finish
(gdb) p c->wait_result
$2 = 0
(gdb) p/x c->lock_id
$3 = 0x504
(gdb) p/x *(unsigned*)va
$4 = 0x504
```

The epoch was 2 and the count is 3: the switch happened, so the read is safe. The word holds this
thread's own id, with no waiters bit because no other worker waits.

**Why, and the contract:** [Book: The blocking substrate](../book/the-blocking-substrate-one-wait-wake-primitive.md),
[Book: Context switching](../book/context-switching-and-the-silicon-contract.md)

### Stop 11: priority inheritance, the boost
**Where:** `kernel/sync/sync.cc`, `lock_attempt` (pass 2), `pi_raise`, `pi_raise_chain`, `pi_next`;
`kernel/sched/sched.cc`,
`sched::set_prio`; `user/apps/common/selftest/main.cc`, `t_mutex_pi`, `pi_low`, `pi_high`, `pi_med`

Now switch to the `selftest` image. In `t_mutex_pi`, `piLo` (priority 8) locks the mutex, then
wakes `piHi` (20), which preempts it. `piHi` wakes `piMd` (12) and then locks the same mutex.
Without inheritance, `piMd` would now run ahead of `piLo` and keep `piHi` waiting for as long as it
liked: that is **priority inversion**. Pass 2, `pi_raise(t, c->prio, lock)`, prevents it:

```cpp
        void pi_raise_chain(Thread* o, uint8_t p, Held held)
        {
            while (o != nullptr and o->prio < p)
            {
                sched::set_prio(o, p, held);
                lender_moved(o);
                o = pi_next(o);
            }
        }
```

`t` is the holder: the record's owner, or the live thread `owner_resolve` found in the word.
`pi_next` is the next hop: the owner of the record `o` waits on, the server of the call `o` waits
in, or null when `o` waits for neither. `lender_moved` marks a parked thread whose priority moved, so that `pi_raise` can then settle what
such a thread lends, through a watch, to a task that has ended (`pi_drain_deaths`).
`sched::set_prio` is the only function that writes an effective priority. On this single-core
build, its job is to keep the ready list consistent: a ready list is filed by priority, so a
`READY` or `RUNNING` thread is taken off, changed, and put back. A `BLOCKED` thread is on no ready
list and its wait queue is not sorted, so the value is simply written.

```cpp
            if (t->state == ThreadState::READY or t->state == ThreadState::RUNNING)
            {
                policy_on_remove(t);
                t->prio = p;
                policy_on_ready(t);
                return;
            }
            // A BLOCKED thread is on no ready list, and neither queue it can be on is
            // prio-ordered: wq_pop_highest rescans at pop, the timer list is deadline-sorted.
            t->prio = p;
```

`base_prio` is never touched. The boost is a loan, recorded only in `prio`, and it goes to whatever
owner the record names, which on this board can be another task's thread that a forged word named
(Stop 7).

**Try it:** on `selftest`. The first boost of the run is this one:

```
(gdb) break kickos::sched::set_prio if $_caller_is("kickos::(anonymous namespace)::pi_raise_chain")
(gdb) continue
Breakpoint 1, kickos::sched::set_prio (t=t@entry=0x20004868 <...+15656>, p=p@entry=20 '\024', held=held@entry=...) at .../kernel/sched/sched.cc:857
(gdb) p t->name
$1 = "piLo", '\000' <repeats 11 times>
(gdb) p t->prio
$2 = 8 '\b'
(gdb) p t->base_prio
$3 = 8 '\b'
(gdb) p t->state
$4 = {v_ = kickos::ThreadState::READY}
(gdb) p/x t->lock_id
$5 = 0x1206
(gdb) p $t = t
$6 = (kickos::Thread *) 0x20004868 <kickos::(anonymous namespace)::system_pools+15656>
(gdb) up 3
#3  0x00005d6a in kickos::(anonymous namespace)::lock_attempt (lock=..., c=0x200046f0 <...>, va=536939092, ...) at .../kernel/sync/sync.cc:719
(gdb) p c->name
$7 = "piHi", '\000' <repeats 11 times>
(gdb) p/x *(unsigned*)va
$8 = 0x80001206
(gdb) p $t->held_list->key == va
$9 = true
(gdb) p $t->held_list->owner == $t
$10 = true
```

`up 3` climbs from `set_prio` through `pi_raise_chain` and `pi_raise` to `lock_attempt`. `piLo` is `READY`, not running: `piHi` preempted it. The word names `piLo`, with
the waiters bit `piHi` has just set, and `piLo`'s held list starts with the record keyed on it.
After this call `piLo` is ready at 20, so when `piHi` switches away, `piLo` runs next, ahead of
`piMd`.

**Why, and the contract:** [Book: Priority inheritance](../book/priority-inheritance-lending-urgency.md),
[Reference: Scheduler](../reference/architecture.md#scheduler-the-core-constraint)

### Stop 12: the chain
**Where:** `kernel/sync/sync.cc`, `lock_attempt` (pass 1), `pi_raise_chain` (pass 2);
`kernel/include/kickos/thread.h`, `Thread::wait_mutex`; `user/apps/common/selftest/main.cc`, `t_mutex_chain`, `ch_a`, `ch_b`, `ch_c`

A boost must follow the chain of holders. In `t_mutex_chain`, `chC` (5) holds M2. `chB` (10) holds
M1 and then blocks on M2, which boosts `chC` to 10. Then `chA` (20) blocks on M1. Pass 2 starts at
M1's holder, `chB`: it is below 20, so it is boosted. It is itself parked on M2, so `wait_mutex()`
returns M2's record and the walk moves to that record's owner, `chC`, and boosts it too. Without
that second hop, `chD` (15) would run ahead of `chC`, and `chA` would wait behind `chD`.

The walk ends when a holder is parked neither on a mutex nor in a call (`pi_next` returns null), or when a
holder is already at the caller's priority or above. That early stop is safe: every holder further
along was boosted at least that high when its own waiter blocked. For a thread parked on a
**semaphore**'s word (`WAIT_WORD`) it returns null too, so inheritance stops there: a semaphore has
no owner to boost.
Pass 1 comes first, read-only, and only for a caller with no deadline. It follows the mutexes alone
(`wait_mutex()`) and stops at a thread that waits in a call. If the mutexes lead back to the caller,
the lock would deadlock. It is refused before pass 2 has boosted anyone, so a refused lock leaves no
boost behind. A wait with a deadline ends any cycle it is in by giving up, so pass 1 stops at the
first one it meets and the caller parks. Every cycle of mutexes alone therefore has such a wait in
it, and no walk of pass 1 goes round one. Nothing refuses a cycle that goes through a call: with no
deadline in it, it lasts until one of its threads is cancelled. Pass 2 can go round a cycle of either
kind, and there the early stop ends it: after one turn every thread of the cycle is at the caller's
priority.

**Try it:** on `selftest`, stop only at a boost of a thread that is itself waiting on a mutex:

```
break kickos::sched::set_prio if $_caller_is("kickos::(anonymous namespace)::pi_raise_chain") && t->wait_kind == kickos::WAIT_MUTEX
```

```
Breakpoint 1, kickos::sched::set_prio (t=t@entry=0x20004868 <...+15656>, p=p@entry=20 '\024', held=held@entry=...) at .../kernel/sched/sched.cc:857
(gdb) p t->name
$1 = "chB", '\000' <repeats 12 times>
(gdb) p t->state
$2 = {v_ = kickos::ThreadState::BLOCKED}
(gdb) p ((kickos::WordRecord*)t->wait_obj)->owner->name
$3 = "chC", '\000' <repeats 12 times>
(gdb) p ((kickos::WordRecord*)t->wait_obj)->owner->prio
$4 = 10 '\n'
(gdb) up 3
(gdb) p c->name
$5 = "chA", '\000' <repeats 12 times>
```

To see every loan and every return in the whole run, log both directions:

```
break kickos::sched::set_prio if $_caller_is("kickos::(anonymous namespace)::pi_raise_chain")
commands
silent
printf "boost %s: %d -> %d (base %d)\n", t->name, t->prio, p, t->base_prio
continue
end
break kickos::sched::set_prio if $_caller_is("kickos::(anonymous namespace)::unlock_attempt")
commands
silent
printf "drop  %s: %d -> %d (base %d)\n", t->name, t->prio, p, t->base_prio
continue
end
continue
```

The first lines it prints:

```
boost piLo: 8 -> 20 (base 8)
drop  piLo: 20 -> 8 (base 8)
boost chC: 5 -> 10 (base 5)
boost chB: 10 -> 20 (base 10)
boost chC: 10 -> 20 (base 5)
drop  chC: 20 -> 5 (base 5)
drop  chB: 20 -> 10 (base 10)
boost odOwn: 8 -> 12 (base 8)
boost mhB: 6 -> 12 (base 6)
boost mhB: 12 -> 20 (base 6)
drop  mhB: 20 -> 6 (base 6)
```

Read the chain lines: one hop when `chB` blocks, two hops when `chA` blocks, and each thread handed
back down to its own base when it unlocks. `odOwn` has a boost and no drop: it dies holding its
mutex (Stop 14). Run the same breakpoints on `libcrace` and only `main` and a few of its witnesses show
up (`mholder`, `mrunner`), never a `racer`: equal priorities never boost.

**Why, and the contract:** [Book: Priority inheritance, "Boosting: the lock path"](../book/priority-inheritance-lending-urgency.md)

### Stop 13: the drop on unlock
**Where:** `kernel/sync/sync.cc`, `unlock_attempt`, `thread_effective_prio`, `donated_prio`;
`user/apps/common/selftest/main.cc`, `t_mutex_multi_held`

On unlock the releaser's priority is not "reset to base". It is recomputed from what is still
lending to it. `thread_effective_prio` starts from `donated_prio`, whose first part is this:

```cpp
        uint8_t p = t->base_prio;
        for (WordRecord* h = t->held_list; h != nullptr; h = h->next_held)
        {
            Thread const* const w = wq_peek_highest(h->waiters);
            if (w != nullptr and w->prio > p)
            {
                p = w->prio;
            }
        }
```

The held list holds only records, so only words that someone waits on, and those are exactly the
ones that lend. `donated_prio` goes on to count two more kinds of donor: callers waiting for this
thread's reply, and callers queued on an endpoint it serves. Those are
[call and reply](05-call-and-reply.md)'s. For a thread of a task that has ended,
`thread_effective_prio` adds the priority of a thread waiting for that death through a watch. One function computes all of them, so a mutex unlock
in the middle of serving a call never throws away the caller's loan.

The recompute is what makes holding two mutexes correct. In `t_mutex_multi_held`, `mhB` (6) holds
M1 and M2, `mhD` (12) waits on M2 and `mhH` (20) on M1. When `mhB` hands M2 to `mhD`, M1 still has a
waiter at 20, so the recompute gives 20 again and `set_prio` is not called at all. That is why the
log above shows two `boost mhB` and one `drop mhB`, the drop coming only at the unlock of M1. A reset
to base at the first unlock would let `mhD` run, and `mhH` would wait behind it.

The drop is followed by `sched::wake` of the new holder, whose scheduling pass takes over. An
unlock with no waiter has nothing to drop: when the last waiter left without the lock, its
departure already took the loan back (Stop 14).

**Try it:** on `selftest`:

```
(gdb) break kickos::sched::set_prio if $_caller_is("kickos::(anonymous namespace)::unlock_attempt")
(gdb) continue
(gdb) p t->name
$1 = "piLo", '\000' <repeats 11 times>
(gdb) p t->prio
$2 = 20 '\024'
(gdb) p p
$3 = 8 '\b'
(gdb) p t->state
$4 = {v_ = kickos::ThreadState::RUNNING}
(gdb) p $lo = t
$5 = (kickos::Thread *) 0x20004868 <kickos::(anonymous namespace)::system_pools+15656>
(gdb) delete
(gdb) break kickos::wq_confirm_resume if $_caller_is("kickos::mutex_lock")
(gdb) continue
Breakpoint 2.1, kickos::wq_confirm_resume (c=0x200046f0 <...+15280>, epoch=3) at .../kernel/sync/sync.cc:73
(gdb) p c->name
$6 = "piHi", '\000' <repeats 11 times>
(gdb) p c->prio
$7 = 20 '\024'
(gdb) p c->wait_result
$8 = 0
(gdb) p $lo->prio
$9 = 8 '\b'
(gdb) p $lo->state
$10 = {v_ = kickos::ThreadState::READY}
```

The releaser is lowering itself. `piHi` got the mutex and the CPU straight away. `piLo` is back at
8 and waits behind `piMd`.

**Why, and the contract:** [Book: Priority inheritance, "Reverting: the unlock path"](../book/priority-inheritance-lending-urgency.md)

### Stop 14: when a waiter or a holder goes away
**Where:** `kernel/thread/park.cc`, `thread_abort_park_no_resched` (the `WAIT_MUTEX` case);
`kernel/sync/sync.cc`, `word_waiter_left`, `pi_settle`, `mutex_owner_exit`, `word_reach_lost`;
`kernel/sched/sched.cc`, `exit_current`; `user/apps/common/selftest/main.cc`, `t_mutex_deadlock`,
`t_mutex_owner_died`

Two exits from the normal story.

A **waiter that leaves** without the lock, because its time ran out or its thread or task is being
killed, is not handed the word. `thread_abort_park_no_resched` undoes its park:

```cpp
                WordRecord* const m = t->wait_mutex();
                KICKOS_ASSERT(m != nullptr); // WAIT_MUTEX never parks without one
                t->wait_queue->unlink(&t->link);
                Thread* const owner = m->owner;
                word_waiter_left(m);
                if (owner != nullptr)
                {
                    pi_settle(owner, held);
                }
```

It unlinks the waiter first, so the recompute no longer counts it. `word_waiter_left` frees the
record if that was its last waiter. Then `pi_settle` recomputes the holder's priority, and the
holder's own holder after it, down the chain for as long as a priority changes. The word is never touched: a
waiters bit left set costs the holder one unlock entry, which finds no record and clears the word.
A waiter whose word leaves its reach is ended the same way, with `-KOS_EFAULT`
(`word_reach_lost`): on a board with address spaces, where a mapping is taken away or a stack is
freed; on an MPU board, where its task makes the block of the word uncached. So a parked waiter
can always write its word, which the next case relies on.

A **holder that dies** with waiters must not strand them. `exit_current` calls
`mutex_owner_exit` as the thread leaves its task (`leave_locked`), after what goes with it is
unmapped (its stack, and the task's windows where it is the last thread), so only words that stay
are handed over:

```cpp
        while (dying->held_list != nullptr)
        {
            WordRecord* const m = dying->held_list;
            held_remove(dying, m);
            Thread* const next = wq_pop_highest(m->waiters);
            KICKOS_ASSERT(next != nullptr); // a record lives only while it has a waiter
            uint32_t handed = next->lock_id;
            if (not m->waiters.empty())
            {
                handed = handed | KOS_WORD_WAITERS;
            }
            // A waiter can always write its word: every call removing that reach ended the
            // waits through it first, so the store cannot fail.
            {
                WordAccess word(word_ref_parked(next, m->key));
                KICKOS_ASSERT(word.reached());
                word.store(handed);
            }
            transfer_to(m, next, MUTEX_OWNER_DIED);
            if (m->waiters.empty())
            {
                held_remove(next, m);
                record_free(m);
            }
            sched::wake(next, held);
        }
```

It is the hand-over of Stop 10 with two differences. The word is written through the waiter's own
view of it (`word_ref_parked`: the waiter's address space and `wait_va`), since the dying thread's
memory may be leaving. The waiter's result is `MUTEX_OWNER_DIED` (`-KOS_EOWNERDEAD`), so it knows the
protected state may be inconsistent. The dying thread's priority is not recomputed: it keeps its
boost for the rest of its teardown. A word the dying thread holds with no waiter is not on its held
list at all, and keeps its id for the next taker to find dead (Stop 8).
[Fault and kill, Stop 7](09-fault-and-kill.md) shows the dying side of this hand-over.

**Try it:** a waiter that times out. In `t_mutex_deadlock`, `main` first tries a mutex that `cycA`
(10) holds with `KOS_POLL`, which answers `-KOS_EBUSY` with no park, then locks it with a deadline
2 ms ahead, and the timer ends the wait. On `selftest`:

```
(gdb) break kickos::thread_abort_park_no_resched if t->wait_kind == kickos::WAIT_MUTEX
(gdb) continue
Breakpoint 1, kickos::thread_abort_park_no_resched (t=0x20003fe8 <kickos::(anonymous namespace)::system_pools+13960>, result=-116, held=...) at .../kernel/thread/park.cc:25
(gdb) p t->name
$1 = "main", '\000' <repeats 11 times>
(gdb) p result
$2 = -116
(gdb) p $m = (kickos::WordRecord*)t->wait_obj
$3 = (kickos::WordRecord *) 0x200048d0 <kickos::(anonymous namespace)::system_pools+16240>
(gdb) p/x *$m
$4 = {key = 0x20010904, owner = 0x20004240, waiters = {head = 0x20004004, tail = 0x20004004}, next_held = 0x0, prev_active = 0x0, next_active = 0x200048a8, kind = 0x1}
(gdb) p $o = $m->owner
$5 = (kickos::Thread *) 0x20004240 <kickos::(anonymous namespace)::system_pools+14560>
(gdb) p $o->name
$6 = "cycA", '\000' <repeats 11 times>
(gdb) p $o->prio
$7 = 10 '\n'
(gdb) p $o->base_prio
$8 = 10 '\n'
(gdb) p $va = t->wait_va
$9 = 536938756
(gdb) p/x *(unsigned*)$va
$10 = 0x80002505
(gdb) finish
Value returned is $11 = true
(gdb) p $o->prio
$12 = 10 '\n'
(gdb) p/x *$m
$13 = {key = 0x0, owner = 0x0, waiters = {head = 0x0, tail = 0x0}, next_held = 0x0, prev_active = 0x0, next_active = 0x0, kind = 0x0}
(gdb) p/x *(unsigned*)$va
$14 = 0x80002505
(gdb) delete
(gdb) break kickos::mutex_unlock if va == $va
(gdb) continue
(gdb) p $k->currents.cells[0]->name
$15 = "cycA", '\000' <repeats 11 times>
(gdb) p/x *(unsigned*)va
$16 = 0x80002505
(gdb) finish
Value returned is $17 = 0
(gdb) p/x *(unsigned*)$va
$18 = 0x0
```

`-116` is `-KOS_ETIMEDOUT`. `main` was the record's only waiter, so the record is free afterwards.
`cycA` was at its base priority, so there was no loan to take back, and it stays at 10. The word still carries the waiters bit, so `cycA`'s unlock enters the kernel, finds no
record and clears the word to 0.

A holder that dies with a waiter parked is `t_mutex_owner_died`: `odWt` (12) waits on a semaphore,
`odOwn` (8) locks a mutex and posts that semaphore, `odWt` runs and parks on the mutex, and `odOwn`
exits holding it. On `selftest`:

```
(gdb) break kickos::mutex_owner_exit if $_streq(dying->name, "odOwn")
(gdb) continue
(gdb) p dying->prio
$1 = 12 '\f'
(gdb) p dying->base_prio
$2 = 8 '\b'
(gdb) p $w = (kickos::Thread*)((char*)dying->held_list->waiters.head - (char*)&((kickos::Thread*)0)->link)
$3 = (kickos::Thread *) 0x20004690 <kickos::(anonymous namespace)::system_pools+15280>
(gdb) p $w->name
$4 = "odWt", '\000' <repeats 11 times>
(gdb) p $va = $w->wait_va
$5 = 536939092
(gdb) p/x *(unsigned*)$va
$6 = 0x80000403
(gdb) p/x dying->lock_id
$7 = 0x403
(gdb) p/x $w->lock_id
$8 = 0x1a05
(gdb) finish
(gdb) p/x *(unsigned*)$va
$9 = 0x1a05
(gdb) p $w->wait_result
$10 = -142
(gdb) p $k->currents.cells[0]->name
$11 = "odWt", '\000' <repeats 11 times>
```

At the death the word names `odOwn`, with the waiters bit, and `odOwn` runs at the 12 it borrows.
After the hand-over the word names `odWt` alone, `odWt`'s lock will return `-142`, `-KOS_EOWNERDEAD`,
and `odWt` already has the CPU. The value of `wait_va` and the ids differ from build to build.

**Why, and the contract:** [Book: Priority inheritance, "Owner-died"](../book/priority-inheritance-lending-urgency.md),
[Reference: invariants](../reference/invariants.md) (`mutex-owner-death-reaches-the-next-taker`,
`a-cancel-reaches-every-park`)

### Stop 15: the semaphore, the same substrate without an owner
**Where:** `user/src/sem.cc`, `kos_sem_wait`, `kos_sem_post`; `kernel/sync/sync.cc`, `word_wait`,
`word_wake`, `wake_attempt`; `user/include/kickos/sys/abi.h`, `kos_sem_t`, `KOS_SYS_WORD_WAIT`,
`KOS_SYS_WORD_WAKE`

A semaphore is a word too (`kos_sem_t`). Bits 30 to 0 hold its count, and bit 31 is the same
`KOS_WORD_WAITERS` bit the mutex word uses: a thread is or was parked on it. Like the mutex, it has
no kernel object, no capability and no create call, and a thread that can write the word can use
it. Its uncontended half is a compare-and-swap in user mode. Here is the post:

```cpp
int kos_sem_post(kos_sem_t* s)
{
    uint32_t v = __atomic_load_n(&s->word, __ATOMIC_RELAXED);
    while ((v & KOS_WORD_WAITERS) == 0u)
    {
        if (v == static_cast<uint32_t>(KOS_SEM_COUNT_MAX))
        {
            return -KOS_EOVERFLOW;
        }
        uint32_t const seen = kickos_user_cas(&s->word, v, v + 1u);
        if (seen == v)
        {
            return 0;
        }
        v = seen;
    }
    int const rc = kos_word_wake(&s->word, 1u, 1u);
    if (rc < 0)
    {
        return rc;
    }
    return 0;
}
```

With the waiters bit clear, the post adds one to the count and never enters the kernel. With the
bit set, it asks the kernel to wake one waiter and to hand it one unit: `kos_word_wake` traps with
`KOS_SYS_WORD_WAKE` (83).

The wait takes a unit the same way while the count is not 0. When the count is 0, a poll
(`KOS_POLL`) answers `-KOS_EAGAIN` and leaves the word as it found it. Otherwise the wait sets the
waiters bit with a compare-and-swap, then calls `kos_word_wait(&s->word, want, until)`
(`KOS_SYS_WORD_WAIT`, 82), where `want` is the value it has just written. In the kernel,
`word_wait` makes the checks of Stop 7: the cancel check, the `WordAccess`, `record_find` (a `PI`
record is `-KOS_EINVAL`) and the load through it. Then it compares. A word that no longer
holds `want` answers `-KOS_EAGAIN` at once, and the user code reads the word again. That
comparison, made under the kernel's lock, is what stops a post that lands between the user's read
and the park from being lost. A deadline that has already passed answers `-KOS_ETIMEDOUT`, even
for `KOS_POLL`: unlike the mutex, a plain word wait has no `-KOS_EBUSY`. A word that still holds
`want` parks the caller on a `PLAIN` record, tagged `WAIT_WORD`, with its deadline armed.

`wake_attempt` does the post's half, under the lock:

1. The `WordAccess` and `record_find`. A `PI` record is `-KOS_EINVAL`.
2. It counts the waiters it will wake, `k`, the smaller of `n` and the number parked, and the
   units it will hand, the smaller of `units` and `k`. The units no waiter takes, `left`, can be
   more than 0 only when every waiter is woken.
3. It writes the word with a compare-and-swap, never a plain store, because threads on other cores
   change the count in user mode at any moment. The new value is the count plus `left`, with the
   waiters bit kept only while some waiter stays parked. A failed swap drops the lock and starts
   again from step 1.
4. Only once the swap has landed does it pop the `k` waiters, highest priority first, and wake
   them. Each of the first ones, up to the units handed, gets `wait_result` 1, a unit. Any others
   get 0.

Compare it with Stop 10. The differences are why the mutex is a primitive of its own:

- A semaphore has **no owner**. Any thread that can write the word can post. A mutex unlock must
  come from the holder.
- With no owner there is nobody to lend priority to. `wait_mutex()` answers null for a `WAIT_WORD`
  park, so the chain walk of Stop 12 stops there.
- With no waiter, a post is **banked** in the count for a later wait. A mutex has nothing to bank.
- A post that finds a waiter hands its unit to that waiter inside the kernel, and the count does
  not move, so a running thread's compare-and-swap cannot take the unit first.
- The kernel keeps the two kinds apart: a mutex lock on a word with a `PLAIN` record, or a word
  wait or wake on a word with a `PI` record, answers `-KOS_EINVAL`.
- Like the mutex unlock, `KOS_SYS_WORD_WAKE` is never the death point of a cancel. A poster cancelled
  while it runs completes its hand-over and dies at its next kernel entry.
- No interrupt handler posts a semaphore. An interrupt readies a thread through a notification
  ([7. Interrupt to a driver](07-interrupt-to-a-driver.md)).

**Try it:** on `hello` (the image of [3. Sleep](03-sleep.md)), `break kickos::word_wake`,
`continue`. The first stop is `ping` posting `g_pong` after its first sleep, while `pong` is
parked on that word. `p n` and `p units` are both 1, and `p/x *(unsigned*)va` is `0x80000000`: a
count of 0, with the waiters bit `pong` set before it parked. `finish` returns 1, one waiter
woken, and the word now reads 0: the unit went to `pong`, not into the count, and the bit is
clear because no waiter is left.

**Why, and the contract:** [Book: The blocking substrate](../book/the-blocking-substrate-one-wait-wake-primitive.md),
[Reference: Object model, capabilities & IPC](../reference/architecture.md#object-model-capabilities--ipc)
("Synchronization surface")

## Where to next

- [5. Call and reply](05-call-and-reply.md): the other two kinds of priority donor, and the
  endpoint wait queues.
- [11. Multicore](11-multicore.md): `sched::set_prio` when the holder's ready list belongs to
  another core (the `RESEAT` request), and what the kernel lock adds to the `IrqLock`.
- [9. Fault and kill](09-fault-and-kill.md): the exit that hands a dying holder's words to their
  waiters.
- [Book: Priority inheritance](../book/priority-inheritance-lending-urgency.md) for the full
  argument, and [Book: One kernel lock, many ready queues](../book/one-lock-many-ready-queues.md).

## Exercises

1. **Self-deadlock.** In `selftest`, `t_mutex_deadlock` locks a mutex it already holds, more than
   once and in more than one way. Predict where each refusal is decided, in user code or in the
   kernel, and what it returns. Then catch the first one in user code, where the word already
   names the caller. The word's address is read in the arm's own frame, where its name resolves,
   and `kos_mutex_lock` receives the word in `r0`:

   ```
   break '(anonymous namespace)::t_mutex_deadlock'
   continue
   p $dl = &'(anonymous namespace)::g_dl_self'
   delete
   break kos_mutex_lock if $r0 == (unsigned)$dl && *(unsigned*)$r0 != 0
   continue
   bt 2
   finish
   ```

   Then catch the one the kernel answers, on the same word:

   ```
   delete
   break kickos::mutex_lock if va == (unsigned)$dl
   continue
   finish
   ```

   Check your prediction against the values `finish` prints and against `KOS_EDEADLK` in
   `system/include/kickos/sys/errno.h`. Then read the test to see how its second refusal reaches
   the kernel at all, when `kos_mutex_lock` would have answered it in user code.
2. **Who wins among equals.** In `libcrace`, at a hand-over (Stop 10), save `$h = q.head` in
   `wq_pop_highest` before `finish`. Predict whether `&$w->link == $h`. What would change if
   `wq_peek_highest` used `>=` instead of `>`?
3. **Break the chain.** In `t_mutex_chain`, imagine `chB` waits on a semaphore instead of on M2.
   Predict the log of Stop 12, then reason about what `chD` (15) would do to `chA`.
