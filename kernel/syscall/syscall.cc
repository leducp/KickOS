// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Kernel objects cross this boundary as handles, never as kernel pointers.

#include <kickos/irq_route.h>
#include <kickos/arch/arch.h>
#include <kickos/ampwindow.h>
#include <kickos/chip_limits.h> // KICKOS_MAX_IRQ
#include <kickos/aspace.h>
#include <kickos/cap.h>
#include <kickos/config.h>
#include <kickos/grant.h>
#include <kickos/instance.h>
#include <kickos/sched.h>
#include <kickos/sync.h>
#include <kickos/time.h>
#include <kickos/kernel.h>
#include <kickos/irq.h>
#include <kickos/notify.h>
#include <kickos/irqlock.h>
#include <kickos/ktrace.h>
#include <kickos/ramown.h>
#include <kickos/console_tx.h>
#include <kickos/domain.h>
#include <kickos/task.h>
#include <kickos/watch.h>

#include <kickos/sys/abi.h>

#include "syscall_internal.h"

namespace kickos
{
    // syscall_dispatch answers 8 bytes on every target and the userspace stub narrows that
    // to a fixed 4, so the byte-count producers must already be 4 bytes here. Matching
    // static_assert in user/src/syscall_stubs.cc.
    static_assert(sizeof(endpoint_send(0, 0, 0, 0)) == 4, "must be exactly 4 bytes");
    static_assert(sizeof(endpoint_reply_recv(0, 0, 0, 0)) == 4, "must be exactly 4 bytes");
    static_assert(sizeof(endpoint_call(0, 0, 0, 0, 0)) == 4, "must be exactly 4 bytes");

    bool user_text_in(char* buf, size_t cap, uintptr_t s, size_t* len)
    {
        UserOwner const space = user_space_of(sched::current());
        bool readable = true;
        size_t i = 0;
        for (; i + 1 < cap; i++)
        {
            // Each byte is checked before the privileged copy dereferences it, so the kernel
            // neither faults on a bad pointer nor leaks another domain's page.
            if (not user_readable_ok(s + i, 1) or not kaccess_from_user(&buf[i], space, s + i, 1))
            {
                readable = false;
                break;
            }
            if (buf[i] == '\0')
            {
                break;
            }
            unsigned char const b = static_cast<unsigned char>(buf[i]);
            if (b < 0x20u or b == 0x7Fu)
            {
                buf[i] = '?';
            }
        }
        buf[i] = '\0';
        *len = i;
        return readable;
    }

    namespace
    {
        // The ring refuses an insert it cannot take WHOLE and a CRLF console spends two bytes
        // on a newline, so a chunk of N can need 2N and the smallest configured ring holds
        // 2 * (KICKOS_DIAG_LINE_MAX - 1). Anything wider than that is refused on a board at the
        // Kconfig floor however empty its ring is, and the caller reads that as a short write.
        static constexpr size_t CONSOLE_CHUNK = KICKOS_KCONSOLE_CHUNK;
        static_assert(2u * CONSOLE_CHUNK <= KICKOS_CONSOLE_TX_SIZE - 1u,
                      "a chunk of all newlines must fit the ring, or a full-width write is "
                      "refused whatever the ring holds");

        // noinline keeps the chunk buffer off syscall_dispatch's frame. The write(2) shape:
        // the bytes that went out, or with none, -KOS_EBUSY once the kernel console is not the
        // users', -KOS_EFAULT where the buffer went away and -KOS_ECANCELED where the writer was
        // cancelled waiting. With KOS_KCONSOLE_NOWAIT it answers -KOS_EAGAIN where it would wait.
        __attribute__((noinline)) int32_t console_write_user(uintptr_t buf, size_t len, bool wait)
        {
            char chunk[CONSOLE_CHUNK];
            Thread* const c = sched::current();
            UserOwner const space = user_space_of(c);
            if (len == 0)
            {
                return 0;
            }
            size_t done = 0;
            int32_t none = 0;
            while (done < len)
            {
                size_t n = len - done;
                if (n > sizeof(chunk))
                {
                    n = sizeof(chunk);
                }
                if (not kaccess_from_user(chunk, space, buf + done, n))
                {
                    none = -KOS_EFAULT;
                    break;
                }
                // A line longer than this buffer is several inserts, and under pressure the
                // console can refuse one and accept the next: carrying on would put a hole in
                // the middle of a line whose tail arrived.
                int const w = kconsole_write_user(chunk, n, wait);
                if (w < 0)
                {
                    none = w;
                    break;
                }
                size_t const took = static_cast<size_t>(w);
                done += took;
                if (took < n)
                {
                    break;
                }
            }
            if (done == 0)
            {
                return none;
            }
            return static_cast<int32_t>(done);
        }

        // The caller's message, bounded to `cap` and NUL-terminated, with no control byte.
        void user_panic_text(char* buf, size_t cap, uintptr_t msg)
        {
            buf[0] = '\0';
            if (msg == 0)
            {
                return;
            }
            size_t i = 0;
            (void)user_text_in(buf, cap, msg, &i); // cut where it stops being readable
            // <kickos/sys.h> promises a visible truncation. The probe byte is the first one
            // dropped: unreadable there means nothing was dropped.
            if (i + 1 == cap and user_readable_ok(msg + i, 1))
            {
                char probe = '\0';
                // A refused probe leaves it NUL, so no marker is written: the kernel cannot
                // claim a truncation it could not read.
                if (kaccess_from_user(&probe, user_space_of(sched::current()), msg + i, 1)
                    and probe != '\0')
                {
                    buf[i - 3] = '.';
                    buf[i - 2] = '.';
                    buf[i - 1] = '.';
                }
            }
        }

        constexpr size_t PANIC_MSG_BYTES = 64;

        // noinline is load-bearing in both: the message buffer must not widen
        // syscall_dispatch's frame, which sits on the CALLING thread's stack and is sized by
        // KICKOS_MIN_STACK_SIZE against the deepest ordinary dispatch.
        __attribute__((noinline, noreturn)) void user_panic_system(uintptr_t msg)
        {
            char buf[PANIC_MSG_BYTES];
            user_panic_text(buf, sizeof(buf), msg);
            if (buf[0] == '\0')
            {
                kpanic(diag::kUserPanicNoMsg);
            }
            kpanic(buf);
        }

        // Returns before the caller's death, so the buffer is off the stack the exit descends.
        __attribute__((noinline)) void user_panic_record(uintptr_t msg)
        {
            char buf[PANIC_MSG_BYTES];
            user_panic_text(buf, sizeof(buf), msg);
            kprintf_record(KDIAG_F_TASK_PANIC, sched::current()->name);
            if (buf[0] == '\0')
            {
                kprintf_record(KDIAG_F_TASK_PANIC_MSG, diag::kUserPanicNoMsg);
            }
            else
            {
                kprintf_record(KDIAG_F_TASK_PANIC_MSG, buf);
            }
            krecord_close();
        }
    }
}

using namespace kickos;

#if defined(KICKOS_TELEMETRY) && KICKOS_TELEMETRY
namespace
{
    uint16_t syscall_tid()
    {
        Thread* c = sched::current();
        if (c == nullptr)
        {
            return static_cast<uint16_t>(trace::TRACE_NO_THREAD);
        }
        return c->id;
    }

    // KOS_SYS_EXIT switches away permanently inside the dispatch, so its destructor never
    // runs and it is recorded as ENTER-only; the decoder handles the missing EXIT.
    struct SyscallTrace
    {
        uint16_t tid;
        uint16_t nr;
        SyscallTrace(uint16_t t, uint16_t n) : tid(t), nr(n)
        {
            ktrace_syscall_enter(tid, nr);
        }
        ~SyscallTrace()
        {
            ktrace_syscall_exit(tid, nr);
        }
    };
}
#define KTRACE_SYSCALL_SCOPE(nr) SyscallTrace _kt_syscall(syscall_tid(), static_cast<uint16_t>(nr))
#else
#define KTRACE_SYSCALL_SCOPE(nr) do { } while (0)
#endif

namespace
{
    uint64_t syscall_body(uintptr_t nr, uintptr_t a0, uintptr_t a1,
                          uintptr_t a2, uintptr_t a3, uintptr_t a4);

#if KICKOS_HAVE_ASPACE
    enum arch_map_memtype map_memtype_of(uint32_t attr)
    {
        if ((attr & ARCH_MPU_NOCACHE) != 0)
        {
            return ARCH_MAP_NOCACHE;
        }
        return ARCH_MAP_NORMAL;
    }

    bool presync_wanted(uintptr_t nr)
    {
#if KICKOS_ARCH_ALIAS_DCACHE
        if (nr == KOS_SYS_MEM_SELF_GRANT or nr == KOS_SYS_FRAME_MAP or nr == KOS_SYS_DMA_GET)
        {
            return true;
        }
#endif
        return nr == KOS_SYS_TASK_CREATE;
    }

#if KICKOS_ARCH_ALIAS_DCACHE
    void self_grant_plan(Thread* c, uintptr_t base, size_t size, uintptr_t flags)
    {
        uint32_t attr = ARCH_MPU_R | ARCH_MPU_W;
        if (not cap_check_authority(c, AUTH_MEMORY) or size == 0 or (base + size) < base
            or not mem_flags_to_attr(flags, &attr)
            or not grant_nocache_admissible(attr))
        {
            return;
        }
        aspace_self_grant_note(domain_ranges(thread_domain(c)), base, size,
                               ARCH_MAP_R | ARCH_MAP_W, map_memtype_of(attr));
    }

    void frame_map_plan(Thread* c, uintptr_t a0, uintptr_t a1, uintptr_t a3)
    {
        uint32_t attr = 0u;
        if (not cap_check_authority(c, AUTH_MEMORY)
            or not mem_flags_to_attr(a3, &attr))
        {
            return;
        }
        int err = 0;
        FrameRun const* const run = static_cast<FrameRun*>(
            cap_resolve_e(c, static_cast<uint32_t>(a0), CapType::CAP_FRAME, 0, &err));
        CapEntry const* const fe = cap_lookup(c, static_cast<uint32_t>(a0));
        Domain const* const target = static_cast<Domain*>(
            cap_resolve_e(c, static_cast<uint32_t>(a1), CapType::CAP_ASPACE, 0, &err));
        if (run == nullptr or fe == nullptr or domain_space(target) == nullptr)
        {
            return;
        }
        aspace_cap_map_note(fe->obj, run->base, run->pages, map_memtype_of(attr));
    }

#endif

    // noinline: its frame must not sit below presync_run's interrupt windows (SYSWIN).
    __attribute__((noinline)) void presync_plan(uintptr_t nr, uintptr_t a0, uintptr_t a1,
                                                uintptr_t a2, uintptr_t a3)
    {
        {
            IrqLock lock;
            bool const entering = presync_begin();
            Thread* const c = sched::current();
            if (nr == KOS_SYS_TASK_CREATE and entering)
            {
                task_spawn_presync_enter(a1);
            }
            if (c != nullptr and c->task != nullptr)
            {
#if KICKOS_ARCH_ALIAS_DCACHE
                if (nr == KOS_SYS_MEM_SELF_GRANT)
                {
                    self_grant_plan(c, a0, static_cast<size_t>(a1), a2);
                }
                else if (nr == KOS_SYS_FRAME_MAP)
                {
                    frame_map_plan(c, a0, a1, a3);
                }
#else
                (void)a2;
                (void)a3;
#endif
                if (nr == KOS_SYS_TASK_CREATE and cap_out_check(a2) == 0)
                {
                    task_spawn_presync_plan(static_cast<uint32_t>(a0));
                }
            }
        }
    }

    __attribute__((noinline)) void presync_prepare(uintptr_t nr, uintptr_t a0, uintptr_t a1,
                                                   uintptr_t a2, uintptr_t a3)
    {
        presync_plan(nr, a0, a1, a2, a3);
        presync_run();
    }

    __attribute__((noinline)) bool presync_retry(bool succeeded)
    {
        bool again = false;
        {
            IrqLock lock;
            again = presync_end();
        }
        presync_release(succeeded and not again);
        return again;
    }

#endif
}

namespace kickos
{
#if KICKOS_HAVE_ASPACE
    __attribute__((noinline)) void presync_yield()
    {
        Thread* const c = sched::current();
        if (c != nullptr and c->cancel_kind != CANCEL_NONE and not c->dying)
        {
            sched::exit_current(KOS_EXIT_CANCELLED, sched::EXIT_RETURN);
        }
        if (c != nullptr)
        {
            arch_irq_window();
        }
    }

    namespace
    {
        __attribute__((noinline)) bool map_unwind_step()
        {
            IrqLock lock;
            return presync_map_unwind_pass(lock);
        }
    }

    __attribute__((noinline)) void presync_map_settle()
    {
        while (map_unwind_step())
        {
            presync_yield();
        }
    }

    __attribute__((noinline)) void presync_unmap_finish()
    {
        while (presync_record()->map_into != nullptr)
        {
            presync_yield();
            (void)map_unwind_step();
        }
    }
#endif
}

namespace
{
#ifdef KICKOS_PINMUX_SELECTORS
    struct PinSelector
    {
        uint32_t routed_mask;
        uint32_t routed_value;
        uint8_t shift;
        uint8_t mask;
    };
    struct PinFunction
    {
        uint16_t pin; // or KICKOS_PIN_ANY
        uint8_t selector; // in PIN_SELECTORS
        uint8_t value;
        uintptr_t device; // 0 for the GPIO
    };
    constexpr PinSelector PIN_SELECTORS[] = {KICKOS_PINMUX_SELECTORS};
    constexpr PinFunction PIN_FUNCTIONS[] = {KICKOS_PIN_FUNCTIONS};

    // pin_function_admit's answer for value `value` of selector `selector` alone. Under IrqLock.
    int pin_selector_admit(Task const* t, uint32_t pin, uint8_t selector, uint32_t value)
    {
        for (PinFunction const& f : PIN_FUNCTIONS)
        {
            if (f.selector != selector or f.value != value or (f.pin != pin and f.pin != KICKOS_PIN_ANY))
            {
                continue;
            }
            if (f.device == 0u or dev_window_held_by(f.device, 1u, t))
            {
                return 0;
            }
            return -KOS_EACCES;
        }
        return -KOS_EINVAL;
    }
#endif

    // 0 where `word` leaves pin `pin` a GPIO or routes it to a device task `t` holds, -KOS_EINVAL
    // for a function the chip file lists none of on that pin, -KOS_EACCES for one of a device `t`
    // does not hold. Every selector the chip file's `pinmux` finds in the word is judged. Under
    // IrqLock.
    int pin_function_admit(Task const* t, uint32_t pin, uint32_t word)
    {
        int rc = 0;
#ifdef KICKOS_PINMUX_SELECTORS
        uint8_t selector = 0;
        for (PinSelector const& s : PIN_SELECTORS)
        {
            if (rc == 0 and (word & s.routed_mask) == s.routed_value)
            {
                rc = pin_selector_admit(t, pin, selector, (word >> s.shift) & s.mask);
            }
            selector++;
        }
#else
        (void)t;
        (void)pin;
        (void)word;
#endif
        return rc;
    }

    // KOS_SYS_MEM_SELF_GRANT's checks, which every pass asks again. Under IrqLock.
    int self_grant_args(Thread* c, uintptr_t base, size_t size, uintptr_t flags, uint32_t* attr)
    {
        if (not cap_check_authority(c, AUTH_MEMORY))
        {
            return -KOS_EPERM;
        }
        if (size == 0 or (base + size) < base)
        {
            return -KOS_EINVAL;
        }
        *attr = ARCH_MPU_R | ARCH_MPU_W;
        if (not mem_flags_to_attr(flags, attr))
        {
            return -KOS_EINVAL;
        }
        // BEFORE the already-reachable short-circuit: a chip that cannot honour the
        // memory type would otherwise answer 0 to a request it silently drops.
        if (not grant_nocache_admissible(*attr))
        {
            return -KOS_ENOTSUP;
        }
        return 0;
    }

#if KICKOS_HAVE_ASPACE
    // What a locked pass answers where its edit goes on past it.
    constexpr int PASS_MORE = 1;

    // One locked pass of KOS_SYS_MEM_SELF_GRANT. noinline: its frame is not on the interrupt
    // window's.
    __attribute__((noinline)) int self_grant_pass(uintptr_t base, size_t size, uintptr_t flags)
    {
        IrqLock lock;
        Thread* const c = sched::current();
        uint32_t attr = 0;
        int const arc = self_grant_args(c, base, size, flags, &attr);
        if (arc != 0)
        {
            return arc;
        }
        // The range must be one this task RESERVED, which refuses an address another task
        // reserved; the arena and natural-alignment arms of a region backend do not apply to
        // frame-pool frames.
        struct arch_aspace* const space = domain_space(thread_domain(c));
        VirtualRanges* const ranges = domain_ranges_mut(thread_domain(c));
        enum arch_map_memtype const type = map_memtype_of(attr);
        // A retype in place releases nothing, but may take the write a waiter parked by.
        bool takes_write = false;
        if (ranges != nullptr)
        {
            VirtualRange const* const before = ranges->find(base, size);
            takes_write = before != nullptr
                          and aspace_remap_takes_write(*before, ARCH_MAP_R | ARCH_MAP_W,
                                                       static_cast<uint8_t>(type));
        }
        MapPass pass;
        int const grc = aspace_self_grant(domain_payer(thread_domain(c)), space, ranges, base,
                                          size, ARCH_MAP_R | ARCH_MAP_W, type, &pass);
        if (grc != 0)
        {
            return grc;
        }
        if (pass.done)
        {
            presync_commit();
        }
        if (takes_write and pass.bytes != 0)
        {
            word_reach_lost(space, pass.base, pass.bytes, lock);
        }
        if (pass.done)
        {
            return 0;
        }
        return PASS_MORE;
    }

    // A window between passes. noinline: the window's frame stays off syscall_body's.
    __attribute__((noinline)) int self_grant_call(uintptr_t base, size_t size, uintptr_t flags)
    {
        while (true)
        {
            int const rc = self_grant_pass(base, size, flags);
            if (rc != PASS_MORE)
            {
                return rc;
            }
            presync_yield();
        }
    }

    // The frame run and the space KOS_SYS_FRAME_MAP and KOS_SYS_FRAME_UNMAP name, which every
    // pass of a map resolves again. Under IrqLock.
    int frame_call_caps(Thread* c, uintptr_t fcap, uintptr_t acap, FrameRun** run, int* run_obj,
                        Domain** target)
    {
        // The authority word, not a rights bit: the rights field is full.
        if (not cap_check_authority(c, AUTH_MEMORY))
        {
            return -KOS_EPERM;
        }
        int ferr = 0;
        *run = static_cast<FrameRun*>(
            cap_resolve_e(c, static_cast<uint32_t>(fcap), CapType::CAP_FRAME, 0, &ferr));
        if (*run == nullptr)
        {
            return -ferr;
        }
        CapEntry const* const fe = cap_lookup(c, static_cast<uint32_t>(fcap));
        if (fe == nullptr)
        {
            return -KOS_EBADF;
        }
        *run_obj = fe->obj;
        int aerr = 0;
        *target = static_cast<Domain*>(
            cap_resolve_e(c, static_cast<uint32_t>(acap), CapType::CAP_ASPACE, 0, &aerr));
        if (*target == nullptr)
        {
            return -aerr;
        }
        if (domain_space(*target) == nullptr or domain_ranges_mut(*target) == nullptr)
        {
            return -KOS_EINVAL;
        }
        return 0;
    }

    // KOS_SYS_FRAME_UNMAP's checks, made once, and its first pass. noinline as self_grant_pass.
    __attribute__((noinline)) int frame_unmap_start(uintptr_t fcap, uintptr_t acap, uintptr_t va)
    {
        IrqLock lock;
        FrameRun* run = nullptr;
        int run_obj = 0;
        Domain* target = nullptr;
        int const crc = frame_call_caps(sched::current(), fcap, acap, &run, &run_obj, &target);
        if (crc != 0)
        {
            return crc;
        }
        uint16_t const holder =
            static_cast<uint16_t>(kernel().threads.index_of(sched::current()) + 1);
        int const rc = aspace_cap_unmap(domain_ranges_mut(target), va, run_obj, holder);
        if (rc != 0)
        {
            return rc;
        }
        PresyncRecord* const r = presync_record();
        r->map_into = target;
        r->map_at = va;
        (void)presync_map_unwind_pass(lock);
        return 0;
    }

    // One locked pass of KOS_SYS_FRAME_MAP at *va. noinline as self_grant_pass.
    __attribute__((noinline)) int frame_map_pass(uintptr_t fcap, uintptr_t acap, uintptr_t flags,
                                                 uintptr_t* va, bool resuming)
    {
        IrqLock lock;
        FrameRun* run = nullptr;
        int run_obj = 0;
        Domain* target = nullptr;
        int const crc = frame_call_caps(sched::current(), fcap, acap, &run, &run_obj, &target);
        if (crc != 0)
        {
            return crc;
        }
        uint32_t attr = 0u;
        if (not mem_flags_to_attr(flags, &attr))
        {
            return -KOS_EINVAL;
        }
        MapPass pass;
        uint16_t const holder =
            static_cast<uint16_t>(kernel().threads.index_of(sched::current()) + 1);
        int const mrc = aspace_cap_map(domain_payer(target), domain_space(target),
                                       domain_ranges_mut(target), va, run_obj, run->base,
                                       run->pages, ARCH_MAP_R | ARCH_MAP_W,
                                       map_memtype_of(attr), &pass, holder, resuming);
        if (mrc != 0)
        {
            return mrc;
        }
        PresyncRecord* const r = presync_record();
        // Still held at the end, so the death unwind finds it until its address is delivered.
        // Not after a pass that only took tables: the call holds no range yet.
        if (pass.mapped)
        {
            r->map_into = target;
            r->map_at = *va;
        }
        if (pass.done)
        {
            presync_commit();
            return 0;
        }
        return PASS_MORE;
    }

    __attribute__((noinline)) void frame_map_retract_step()
    {
        IrqLock lock;
        (void)presync_map_retract();
    }

    // A window between passes, as self_grant_call. A sibling may close either handle in one: the
    // passes after the first need none.
    __attribute__((noinline)) int frame_unmap_call(uintptr_t fcap, uintptr_t acap, uintptr_t va)
    {
        int const rc = frame_unmap_start(fcap, acap, va);
        presync_unmap_finish();
        return rc;
    }

    __attribute__((noinline)) int frame_map_call(uintptr_t fcap, uintptr_t acap, uintptr_t out,
                                                 uintptr_t flags)
    {
        Thread* const c = sched::current();
        // A round the dispatch sends again resumes the map the last one left in flight, where it
        // began: the caller's word may name another address by now.
        uintptr_t va = presync_record()->map_at;
        if (presync_record()->map_into == nullptr)
        {
            if (not cap_check_authority(c, AUTH_MEMORY))
            {
                return -KOS_EPERM;
            }
            int const orc = cap_out_check(out, sizeof(uintptr_t));
            if (orc != 0)
            {
                return orc;
            }
            if (not kaccess_from_user(&va, user_space_of(c), out, sizeof(va)))
            {
                return -KOS_EFAULT;
            }
        }
        int rc = PASS_MORE;
        while (rc == PASS_MORE)
        {
            rc = frame_map_pass(fcap, acap, flags, &va, presync_record()->map_into != nullptr);
            if (rc == PASS_MORE)
            {
                presync_yield();
            }
        }
        if (rc == -KOS_ENOMEM and presync_record()->refused)
        {
            return rc;
        }
        if (rc != 0)
        {
            // Refused, or a capability closed between two passes: the map leaves nothing.
            presync_map_settle();
            return rc;
        }
        if (kaccess_word_to_user(user_space_of(c), out, &va))
        {
            presync_record()->map_into = nullptr;
            presync_record()->map_at = 0;
        }
        else
        {
            // A mapping whose address the caller never learnt could not be unmapped.
            frame_map_retract_step();
            rc = -KOS_EFAULT;
        }
        presync_map_settle();
        return rc;
    }
#endif
}

// The death point of a cancelled thread. A cancel breaks the target's park, so it returns to
// userspace with -KOS_ECANCELED and gets ONE window to clean up over memory it already holds;
// its next syscall ends here. Checked on ENTRY and never on exit, which would pre-empt that
// window. A mutex unlock is no death point: a holder killed or slain while running releases, and
// dies at its next entry or its claim, never holding a lock it was giving back. Nor is a word
// wake: a word has no owner a death walk could repair, so a unit its waker was handing over would
// be lost with the waiter left parked.
// Not [[gnu::hot]]: a trap runs one arm of it, and the whole body would push the marked
// functions past the 8 KB flash caches they are laid out for.
extern "C" uint64_t syscall_dispatch(uintptr_t nr,
                                     uintptr_t a0, uintptr_t a1,
                                     uintptr_t a2, uintptr_t a3, uintptr_t a4)
{
    Thread* const caller = sched::current();
    // Every thread starts behind sched::start, which seats current.
    KICKOS_ASSERT(caller != nullptr);
    if (caller->cancel_kind != CANCEL_NONE and not caller->dying and nr != KOS_SYS_MUTEX_UNLOCK
        and nr != KOS_SYS_WORD_WAKE)
    {
        sched::exit_current(KOS_EXIT_CANCELLED, sched::EXIT_RETURN);
    }
    uint64_t rc = 0;
#if KICKOS_HAVE_ASPACE
    // One call site keeps syscall_body inlined: a second adds its frame to the trap red zone.
    bool const synced = presync_wanted(nr);
    while (true)
    {
        if (synced)
        {
            presync_prepare(nr, a0, a1, a2, a3);
        }
        rc = syscall_body(nr, a0, a1, a2, a3, a4);
        if (not synced or not presync_retry(rc == 0))
        {
            break;
        }
        presync_yield();
    }
#else
    rc = syscall_body(nr, a0, a1, a2, a3, a4);
#endif
    return rc;
}

namespace
{
// A create readies its thread without a scheduling pass: this is the pass, taken once the answer
// is in the caller's out-word, so a created thread that outranks the caller runs at once.
uint64_t created(uint64_t answer)
{
    IrqLock lock;
    sched::reschedule(nullptr, lock);
    return answer;
}

// A VALUE answer (<kickos/sys/abi.h>): status 0 with `value` beside it, or a refusal alone.
uint64_t answer(int rc, uint32_t value)
{
    if (rc != 0)
    {
        return static_cast<uint64_t>(rc);
    }
    return kos_u64_join(0, value);
}

uint64_t syscall_body(uintptr_t nr,
                      uintptr_t a0, uintptr_t a1,
                      uintptr_t a2, uintptr_t a3, uintptr_t a4)
{
    KTRACE_SYSCALL_SCOPE(nr);
    switch (nr)
    {
        case KOS_SYS_KCONSOLE_WRITE:
        {
            // The kernel reads buf privileged, so an unbounded buffer would launder another
            // domain's arena page out through the console.
            constexpr size_t MAX_CONSOLE_WRITE = 4096;
            size_t len = static_cast<size_t>(a1);
            if (len > MAX_CONSOLE_WRITE)
            {
                len = MAX_CONSOLE_WRITE;
            }
            uint32_t const flags = static_cast<uint32_t>(a2);
            if ((flags & ~KOS_KCONSOLE_NOWAIT) != 0)
            {
                return static_cast<uint64_t>(-KOS_EINVAL);
            }
            if (not user_readable_ok(a0, len))
            {
                // NOT 0: a len-0 write legitimately returns 0.
                return static_cast<uint64_t>(-KOS_EFAULT);
            }
            bool const wait = (flags & KOS_KCONSOLE_NOWAIT) == 0;
            return static_cast<uint64_t>(console_write_user(a0, len, wait));
        }
        case KOS_SYS_YIELD:
        {
            sched::yield();
            return 0;
        }
        case KOS_SYS_SLEEP:
        {
            return static_cast<uint64_t>(ktime_sleep(
                kos_u64_join(static_cast<uint32_t>(a0), static_cast<uint32_t>(a1)),
                static_cast<uint32_t>(a2)));
        }
        case KOS_SYS_HANDLE_CLOSE:
        {
            IrqLock lock;
            return static_cast<uint64_t>(
                handle_close(sched::current(), static_cast<uint32_t>(a0), lock));
        }
        case KOS_SYS_MUTEX_LOCK:
        {
            if (not ktime_limit_kind_ok(static_cast<uint32_t>(a3)))
            {
                return static_cast<uint64_t>(-KOS_EINVAL);
            }
            // -KOS_EOWNERDEAD is negative but still an ACQUIRE.
            return static_cast<uint64_t>(
                mutex_lock(a0, ktime_limit_word(a1, a2), static_cast<uint32_t>(a3)));
        }
        case KOS_SYS_MUTEX_UNLOCK:
        {
            uint32_t const dead = static_cast<uint32_t>(a1);
            if (dead > 1u)
            {
                return static_cast<uint64_t>(-KOS_EINVAL);
            }
            return static_cast<uint64_t>(mutex_unlock(a0, dead != 0));
        }
        case KOS_SYS_WORD_WAIT:
        {
            if (not ktime_limit_kind_ok(static_cast<uint32_t>(a4)))
            {
                return static_cast<uint64_t>(-KOS_EINVAL);
            }
            return static_cast<uint64_t>(word_wait(a0, static_cast<uint32_t>(a1),
                                                   ktime_limit_word(a2, a3),
                                                   static_cast<uint32_t>(a4)));
        }
        case KOS_SYS_WORD_WAKE:
        {
            return static_cast<uint64_t>(
                word_wake(a0, static_cast<uint32_t>(a1), static_cast<uint32_t>(a2)));
        }
        case KOS_SYS_ENDPOINT_CREATE:
        {
            uint32_t h = KCAP_INVALID;
            int const rc = endpoint_create(&h);
            return answer(rc, h);
        }
        case KOS_SYS_ENDPOINT_BADGE:
        {
            uint32_t h = KCAP_INVALID;
            int const rc = endpoint_badge(sched::current(), static_cast<uint32_t>(a0),
                                          static_cast<uint32_t>(a1), &h);
            return answer(rc, h);
        }
#if KICKOS_AMP_NODE
        case KOS_SYS_AMP_COUNT:
        {
            uint32_t count = 0;
            int const rc =
                amp::count_read(static_cast<uint32_t>(a0), static_cast<uint32_t>(a1), &count);
            return answer(rc, count);
        }
#endif
        case KOS_SYS_SEND:
        {
            // No dispatch IrqLock: endpoint_send takes and releases its own around the
            // park, and a spanning caller lock would livelock ARM.
            return static_cast<uint64_t>(endpoint_send(static_cast<uint32_t>(a0), a1,
                                                       static_cast<size_t>(a2),
                                                       ktime_limit_word(a3, a4)));
        }
        case KOS_SYS_CALL:
        {
            // No dispatch IrqLock, as for SEND: a spanning caller lock would keep BASEPRI
            // raised across the resume barrier and livelock ARM. endpoint_call is the sole
            // validator of the lengths: the stub only saturates, so an oversize length still
            // arrives here out of range.
            return static_cast<uint64_t>(
                endpoint_call(static_cast<uint32_t>(a0), a1, kos_call_lens_send(a2),
                              kos_call_lens_recv(a2), ktime_limit_word(a3, a4)));
        }
        case KOS_SYS_CALL_REG:
        {
            // Reached only when the trap-handler fastpath declined, or this backend has
            // none. The register payload never arrives: dispatch is handed six words and
            // the request occupies more, so the retry re-issues from the stub's own copy.
            return static_cast<uint64_t>(static_cast<uintptr_t>(
                static_cast<uint32_t>(KOS_CALL_REG_FALLBACK)));
        }
        case KOS_SYS_REPLY_RECV:
        {
            kos_reply_t const reply_to =
                kos_u64_join(static_cast<uint32_t>(a0), static_cast<uint32_t>(a4));
            // A null opts is a reply alone, which never blocks the replier, so
            // endpoint_reply's own lock covers the whole job.
            if (a3 == 0)
            {
                return static_cast<uint64_t>(endpoint_reply(reply_to, a1, kos_call_lens_send(a2)));
            }
            return static_cast<uint64_t>(endpoint_reply_recv(reply_to, a1, a2, a3));
        }
        case KOS_SYS_CPU_CLOCK_SET:
        {
            // Out of the -KOS_E* scheme: a u64 Hz whose 0 sentinel already means
            // cannot/unsupported/not-permitted.
            Thread* c = sched::current();
            if (not cap_check_authority(c, AUTH_PSTATE))
            {
                return 0;
            }
            return cpu_clock_set(static_cast<kos_pstate_t>(a0));
        }
        case KOS_SYS_THREAD_CREATE:
        {
            int rc = cap_out_check(a1);
            if (rc != 0)
            {
                return static_cast<uint64_t>(rc);
            }
            rc = thread_create_call(reinterpret_cast<kos_thread_params const*>(a0), a1);
            return created(static_cast<uint64_t>(rc));
        }
        case KOS_SYS_TASK_CREATE:
        {
            int rc = cap_out_check(a2);
            if (rc != 0)
            {
                return static_cast<uint64_t>(rc);
            }
            rc = task_create_call(static_cast<uint32_t>(a0), a1, a2, a3, static_cast<uint32_t>(a4));
            return created(static_cast<uint64_t>(rc));
        }
        case KOS_SYS_CONSOLE_PUBLISH:
        {
            return static_cast<uint64_t>(console_publish_call(static_cast<uint32_t>(a0)));
        }
        case KOS_SYS_WATCH:
        {
            // UNGATED by authority: each kind gates on its source (watch.cc).
            uint32_t h = 0; // which no kind but INSTANCE writes: the answer is then a status alone
            int const rc = watch_call(sched::current(), static_cast<uint32_t>(a0), a1,
                                      static_cast<uint32_t>(a2), &h);
            return answer(rc, h);
        }
        case KOS_SYS_WINDOW_GET:
        {
            // UNGATED: it answers only the caller's own windows (syscall_mem.cc).
            return static_cast<uint64_t>(window_get_call(static_cast<uint32_t>(a0), a1));
        }
        case KOS_SYS_WINDOW_TAKE:
        {
            uint32_t place = 0;
            int const rc = window_take_call(reinterpret_cast<kos_window const*>(a0), &place);
            return answer(rc, place);
        }
        case KOS_SYS_WINDOW_RELEASE:
        {
            // UNGATED: possession of the window is the gate.
            return static_cast<uint64_t>(window_release_call(static_cast<uint32_t>(a0)));
        }
        case KOS_SYS_TASK_STATE:
        {
            // UNGATED by authority, gated by creatorship inside (task.cc) but for the caller's
            // own task. Any int is a status, so it rides the high half beside the bits.
            int32_t status = 0;
            int const state = task_state_call(static_cast<kos_task_t>(a0), &status);
            if (state < 0)
            {
                return static_cast<uint64_t>(state);
            }
            return kos_u64_join(static_cast<uint32_t>(state), static_cast<uint32_t>(status));
        }
        case KOS_SYS_THREAD_JOIN:
        {
            // Blocks, so no dispatch IrqLock. Gated inside, on the caller's task.
            int32_t status = 0;
            int const rc =
                thread_join(static_cast<kos_thread_t>(a0), ktime_limit_word(a1, a2), &status);
            return answer(rc, static_cast<uint32_t>(status));
        }
#if KICKOS_KERNEL_CORES > 1
        case KOS_SYS_CORE_CURRENT:
        {
            IrqLock lock;
            return static_cast<uint64_t>(kickos_kernel_core());
        }
        case KOS_SYS_THREAD_AFFINITY:
        {
            return static_cast<uint64_t>(thread_affinity_call(static_cast<kos_thread_t>(a0),
                                                              static_cast<uint32_t>(a1)));
        }
        case KOS_SYS_TASK_CORES:
        {
            return static_cast<uint64_t>(task_cores(static_cast<kos_task_t>(a0)));
        }
#endif
        case KOS_SYS_THREAD_SET_PRIORITY:
        {
            return static_cast<uint64_t>(thread_set_priority(static_cast<uint32_t>(a0)));
        }
        case KOS_SYS_THREAD_CANCEL:
        {
            // UNGATED by authority, gated by the caller's task inside (syscall_thread.cc).
            return static_cast<uint64_t>(thread_cancel_call(static_cast<kos_thread_t>(a0),
                                                            static_cast<uint32_t>(a1)));
        }
        case KOS_SYS_TASK_SLAY:
        {
            // UNGATED by authority, gated by creatorship inside (syscall_thread.cc).
            return static_cast<uint64_t>(task_slay(static_cast<kos_task_t>(a0)));
        }
        case KOS_SYS_EXIT:
        {
            Thread* c = sched::current();
            Thread* const root = &kernel().threads.slots()[ThreadPool::ROOT_INDEX];
            // Root's exit, or a task-scope exit of root's task, ends the SYSTEM with its status,
            // hence root's AUTH_SYSTEM. Not sched::exit_current, which would report that status to
            // nobody and leave root's slot EXITED but unreclaimable (ThreadPool::retire never
            // lists ROOT_INDEX). A cancelled member dies cancelled, keeping the status its
            // task's end latched.
            bool const task_scope = static_cast<uint32_t>(a1) == KOS_EXIT_TASK;
            bool const roots_task = task_scope and c->task != nullptr
                                    and c->task == root->task and c->cancel_kind == CANCEL_NONE;
            if (kernel().threads.is_root(c) or roots_task)
            {
                if (not cap_check_authority(root, AUTH_SYSTEM))
                {
                    // kos_exit is noreturn and _exit spins after it, so a returned refusal
                    // would loop root forever with nothing on the wire.
                    kpanic(diag::kRootExitRefused);
                }
                kickos_terminate(static_cast<int>(a0));
            }
            sched::ExitCause cause = sched::EXIT_RETURN;
            if (task_scope)
            {
                cause = sched::EXIT_TASK;
            }
            sched::exit_current(static_cast<int>(a0), cause);
            return 0;
        }
        case KOS_SYS_SHUTDOWN:
        {
            Thread* c = sched::current();
            uint32_t const outcome = static_cast<uint32_t>(a1);
            if (not cap_check_authority(c, AUTH_SYSTEM))
            {
                return static_cast<uint64_t>(-KOS_EPERM);
            }
            if (outcome > KOS_SHUTDOWN_BOOTLOADER)
            {
                return static_cast<uint64_t>(-KOS_EINVAL);
            }
            if (outcome == KOS_SHUTDOWN_BOOTLOADER and not cap_check_authority(c, AUTH_BOOTLOADER))
            {
                return static_cast<uint64_t>(-KOS_EPERM);
            }
            if (outcome != KOS_SHUTDOWN_HALT and not reset_owned_here())
            {
                return static_cast<uint64_t>(-KOS_EPERM);
            }
            if (outcome == KOS_SHUTDOWN_HALT)
            {
                kickos_terminate(static_cast<int>(a0));
            }
            console_tx_flush_sync(); // empties the ring only
            arch_console_flush_sync(); // FIFO and shift register: a byte here outruns the reset
            return static_cast<uint64_t>(arch_reboot(outcome));
        }
        case KOS_SYS_TERMINAL_OUTCOME:
        {
            return static_cast<uint64_t>(
                terminal_outcome_set(sched::current(), static_cast<uint32_t>(a0)));
        }
        case KOS_SYS_MONOTONIC_NOW:
        {
            // No user pointer and no way to fail: every value in the u64 range is a valid
            // instant, so this arm is OUT of the -KOS_E* scheme.
            return arch_clock_now();
        }
        case KOS_SYS_REALTIME_NOW:
        {
            // Out of the -KOS_E* scheme as the monotonic clock is.
            return realtime_now();
        }
        case KOS_SYS_REALTIME_SET:
        {
            return static_cast<uint64_t>(realtime_set(
                sched::current(),
                kos_u64_join(static_cast<uint32_t>(a0), static_cast<uint32_t>(a1))));
        }
        case KOS_SYS_CPU_CLOCK_HZ:
        {
            // OUT of the -KOS_E* scheme: a u64 Hz whose 0 sentinel already means
            // unknown / no silicon clock.
            return arch_cpu_clock_hz();
        }
        case KOS_SYS_PERIPH_CLOCK_HZ:
        {
            // OUT of the -KOS_E* scheme: a u32 Hz whose 0 sentinel already means unknown, a
            // place with no device window included.
            IrqLock lock;
            arch_mpu_region const* const r = caller_device_window(static_cast<uint32_t>(a0));
            if (r == nullptr)
            {
                return 0;
            }
            return static_cast<uint64_t>(arch_periph_clock_hz(r->base));
        }
        case KOS_SYS_PINMUX_SET:
        {
            // The backends read-modify-write shared mux state unguarded (RX PMR plus a
            // chip-global PWPR unlock bracket, XMC IOCR, SAM ABSR), so without IrqLock a
            // preempting second caller silently drops the loser's write. No backend waits.
            IrqLock lock;
            Task const* const t = sched::current()->task;
            int rc = task_pin_check(t, static_cast<uint32_t>(a0));
            if (rc == 0)
            {
                rc = pin_function_admit(t, static_cast<uint32_t>(a0), static_cast<uint32_t>(a1));
            }
            if (rc != 0)
            {
                return static_cast<uint64_t>(rc);
            }
            return static_cast<uint64_t>(arch_pinmux_set(a0, a1));
        }
        case KOS_SYS_DMA_GET:
        {
            // UNGATED: holding the device's window is the whole authorisation.
            return static_cast<uint64_t>(dma_get_call(static_cast<uint32_t>(a0), static_cast<size_t>(a1), a2));
        }
        case KOS_SYS_PIN_TRIGGER_SET:
        {
            IrqLock lock;
            return static_cast<uint64_t>(irq_pin_trigger_set(
                sched::current()->task, static_cast<uint32_t>(a0), static_cast<uint32_t>(a1)));
        }
        case KOS_SYS_RAM_ALLOC:
        {
            // POINTER return, OUT of the -KOS_E* scheme: a negative errno cast to void* would
            // be a non-NULL pointer, so EVERY failure path returns 0 (NULL).
#if KICKOS_HAVE_ASPACE
            // A page-aligned range RESERVED in the calling task's own space, mapped nowhere;
            // the frames under it make it a globally unique name the handoff can carry, and
            // they are cleared before the range names them.
            {
                IrqLock lock;
                Thread* const c = sched::current();
                size_t const g = arch_aspace_granule();
                size_t const bytes = static_cast<size_t>(a0);
                if (bytes == 0 or bytes > UINT32_MAX - g)
                {
                    return 0;
                }
                uint32_t const pages = static_cast<uint32_t>((bytes + g - 1u) / g);
                if (not cap_check_authority(c, AUTH_MEMORY)
                    or not task_admit(c->task, BudgetKind::RAM_BLOCKS, 1)
                    or not task_admit(c->task, BudgetKind::RAM_BYTES,
                                      static_cast<uint32_t>(pages * g))
                    or not task_admit(c->task, BudgetKind::PAGES, pages)
                    or aspace_reserve_stage(domain_ranges(thread_domain(c)), bytes,
                                            PresyncStage::RESERVE)
                           == 0)
                {
                    return 0;
                }
            }
            presync_run();
            uintptr_t va = 0;
            {
                IrqLock lock;
                va = aspace_reserve_commit(domain_ranges_mut(thread_domain(sched::current())));
            }
            presync_release(va != 0);
            return va;
#else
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
            // Cleared over the extent a region grants, with interrupts open: it may hold what an
            // earlier incarnation left, and nothing can name it before it is opened. A range is
            // reset only once every member of its task is gone, so never under this clear.
            if (block != nullptr)
            {
                ram_block_clear(block, arch_ram_region_size(static_cast<size_t>(a0)));
                IrqLock lock;
                ram_owner_open(sched::current()->task, block);
            }
            return reinterpret_cast<uintptr_t>(block);
#endif
        }
#if KICKOS_HAVE_ASPACE
        case KOS_SYS_FRAME_MAP:
        {
            return static_cast<uint64_t>(frame_map_call(a0, a1, a2, a3));
        }
        case KOS_SYS_FRAME_UNMAP:
        {
            return static_cast<uint64_t>(frame_unmap_call(a0, a1, a2));
        }
        case KOS_SYS_FRAME_CREATE:
        {
            uint32_t h = KCAP_INVALID;
            int const rc = frame_create_call(a0, &h);
            return answer(rc, h);
        }
        case KOS_SYS_ASPACE_SELF:
        {
            uint32_t h = KCAP_INVALID;
            int const rc = aspace_self_call(&h);
            return answer(rc, h);
        }
        case KOS_SYS_MEM_COUNT:
        {
            uint32_t count = 0;
            int const rc = mem_count_call(static_cast<uint32_t>(a0), &count);
            return answer(rc, count);
        }
#endif
        case KOS_SYS_MEM_SELF_GRANT:
        {
#if KICKOS_HAVE_ASPACE
            return static_cast<uint64_t>(self_grant_call(a0, static_cast<size_t>(a1), a2));
#else
            IrqLock lock;
            Thread* const c = sched::current();
            uintptr_t const base = a0;
            size_t const size = static_cast<size_t>(a1);
            uint32_t attr = 0;
            int const arc = self_grant_args(c, base, size, a2, &attr);
            if (arc != 0)
            {
                return static_cast<uint64_t>(arc);
            }
            // Already reachable by the whole task costs no descriptor. Where the mapping CARRIES the
            // memory type the question is asked of the TYPE in both directions: a request naming no
            // type over a block mapped non-cacheable is the way back from a DMA buffer to ordinary
            // memory. Privileged reach comes from the CACHEABLE background map on a region chip.
            // Elsewhere a block granted whole still changes its recorded type, which a stack in it
            // and another task's window are asked.
            bool already = false;
            if (grant_memtype_programmed())
            {
                already = task_range_typed_ok(base, size, attr);
            }
            else
            {
                already = task_range_writable_ok(base, size)
                          and not task_block_retypes(base, ram_grant_extent(size), attr);
            }
            if (already)
            {
                return 0;
            }
            return static_cast<uint64_t>(task_self_grant(c, base, size, attr, lock));
#endif
        }
        case KOS_SYS_PERIPH_ENABLE:
        {
            IrqLock lock;
            arch_mpu_region const* const r = caller_device_window(static_cast<uint32_t>(a0));
            if (r == nullptr)
            {
                return static_cast<uint64_t>(-KOS_EBADF);
            }
            return static_cast<uint64_t>(arch_periph_enable(r->base));
        }
        case KOS_SYS_PERIPH_DISABLE:
        {
            IrqLock lock;
            arch_mpu_region const* const r = caller_device_window(static_cast<uint32_t>(a0));
            if (r == nullptr)
            {
                return static_cast<uint64_t>(-KOS_EBADF);
            }
            return static_cast<uint64_t>(arch_periph_disable(r->base));
        }
        case KOS_SYS_PERIPH_REG_WRITE:
        {
            // UNGATED: possession of the window is the gate, the chip's list the bound.
            uint32_t const place = static_cast<uint32_t>(a0);
            uint32_t const offset = static_cast<uint32_t>(a1);
            uint32_t const value = static_cast<uint32_t>(a2);
            uint32_t const kind = static_cast<uint32_t>(a3);
            if (kind == KOS_WINDOW_PORTS)
            {
                return static_cast<uint64_t>(port_reg_write_call(place, offset, value));
            }
            // A misaligned offset is -KOS_EINVAL whatever the place holds.
            if (kind != KOS_WINDOW_DEVICE or (offset & (sizeof(uint32_t) - 1u)) != 0)
            {
                return static_cast<uint64_t>(-KOS_EINVAL);
            }
            IrqLock lock;
            arch_mpu_region const* const r = caller_device_window(place);
            if (r == nullptr)
            {
                return static_cast<uint64_t>(-KOS_EBADF);
            }
            // Compared against the size, never as offset + 4: the window size is the only
            // operand that cannot wrap here.
            if (offset > r->size or r->size - offset < sizeof(uint32_t))
            {
                return static_cast<uint64_t>(-KOS_EINVAL);
            }
            return static_cast<uint64_t>(arch_periph_reg_write(r->base, offset, value));
        }
        case KOS_SYS_CAP_NARROW:
        {
            // UNGATED: a gate would be a bit a thread must keep in order to drop the others.
            IrqLock lock;
            return static_cast<uint64_t>(
                cap_narrow(sched::current(), static_cast<uint32_t>(a0),
                           static_cast<uint32_t>(a1), lock));
        }
        case KOS_SYS_PANIC:
        {
            // Root's end is the system's end, whatever root holds.
            Thread* const c = sched::current();
            if (kernel().threads.is_root(c) or cap_check_authority(c, AUTH_SYSTEM))
            {
                user_panic_system(a0);
            }
            user_panic_record(a0);
            sched::exit_current(KOS_EXIT_PANIC, sched::EXIT_FAULTED);
        }
        case KOS_SYS_NOTIFY_CREATE:
        {
            uint32_t h = KCAP_INVALID;
            int const rc = notify_create(sched::current(), &h);
            return answer(rc, h);
        }
        case KOS_SYS_NOTIFY_BADGE:
        {
            uint32_t h = KCAP_INVALID;
            int const rc = notify_badge(sched::current(), static_cast<uint32_t>(a0),
                                        static_cast<uint32_t>(a1), &h);
            return answer(rc, h);
        }
        case KOS_SYS_NOTIFY:
        {
            return static_cast<uint64_t>(
                notify_signal(sched::current(), static_cast<uint32_t>(a0)));
        }
        case KOS_SYS_NOTIFY_BIND:
        {
            return static_cast<uint64_t>(
                notify_bind(sched::current(), static_cast<uint32_t>(a0)));
        }
        case KOS_SYS_NOTIFY_UNBIND:
        {
            return static_cast<uint64_t>(notify_unbind(sched::current()));
        }
        case KOS_SYS_NOTIFY_WAIT:
        {
            return static_cast<uint64_t>(
                notify_wait(sched::current(), static_cast<uint32_t>(a0), ktime_limit_word(a1, a2)));
        }
        case KOS_SYS_IRQ_CLAIM:
        {
            // Only the claim needs AUTH_IRQ; later use is authorized by cap rights.
            if (not cap_check_authority(sched::current(), AUTH_IRQ))
            {
                return static_cast<uint64_t>(-KOS_EPERM);
            }
            uint32_t h = KCAP_INVALID;
            int rc = irq_claim(sched::current(), static_cast<int>(a0),
                               static_cast<unsigned int>(a1), &h);
#if KICKOS_KERNEL_CORES > 1
            while (rc == IRQ_CLAIM_RETIRING)
            {
#if KICKOS_ARCH_IRQ_WINDOW
                arch_irq_window();
#endif
                rc = irq_claim(sched::current(), static_cast<int>(a0),
                               static_cast<unsigned int>(a1), &h);
            }
#endif
            return answer(rc, h);
        }
        case KOS_SYS_IRQ_ACK:
        {
            return static_cast<uint64_t>(irq_ack(sched::current(), static_cast<uint32_t>(a0)));
        }
        case KOS_SYS_IRQ_DISCARD:
        {
            return static_cast<uint64_t>(irq_discard(sched::current(), static_cast<uint32_t>(a0)));
        }
        case KOS_SYS_IRQ_RAISE:
        {
            return static_cast<uint64_t>(irq_raise(sched::current(), static_cast<uint32_t>(a0)));
        }
#if KICKOS_WITNESS_UACCESS
        case KOS_SYS_WITNESS_UACCESS:
        {
            return static_cast<uint64_t>(witness_uaccess(a0, a1, a2));
        }
#endif
#if KICKOS_WITNESS_REWIND
        case KOS_SYS_WITNESS_REWINDS:
        {
            return static_cast<uint64_t>(witness_rewinds());
        }
#endif
#if KICKOS_WITNESS_AMP_GATE
        case KOS_SYS_WITNESS_AMP_GATE:
        {
            return static_cast<uint64_t>(witness_amp_gate(a0, a1, a2));
        }
#endif
        default:
        {
            // An unknown syscall is a caller error: refuse it, never panic the kernel.
            return static_cast<uint64_t>(-KOS_EINVAL);
        }
    }
}
}
