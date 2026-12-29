// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Fault isolation: a fault taken in unprivileged thread context, in a thread that is
// not already dying, kills that thread and its TASK, and nothing beyond. Every other
// fault panics. The arch handler asks kickos_fault_kill_thread and returns when it says
// yes; the exception return then lands in kickos_thread_fault_exit, which prints and exits.
//
// The task and not the thread because siblings share the address space the faulting thread
// was writing when it died. sched::exit_current draws that line and needs EXIT_FAULTED to
// draw it: a fault sets no cancel_kind, so a contained fault and an ordinary return arrive
// indistinguishable there.

#include <kickos/arch/arch.h>
#include <kickos/instance.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/sched.h>
#include <kickos/thread.h>

#include <kickos/sys/abi.h> // KOS_EXIT_FAULT
#include <kickos/sys/witness.h>

#if KICKOS_WITNESS_UACCESS
namespace kickos
{
    // syscall_witness.cc: a ring-0 read the witness armed for this thread, here where the frame
    // the kill redirect built is running.
    void witness_uaccess_fault_exit(Thread const* c);
}
#endif

namespace
{
    // The window between the redirect and the stub is PREEMPTIBLE (`dying` is not set until
    // exit_current runs), so a second thread's fault can overwrite this before the first stub
    // reads it, and above one core the stub can run on another core than the fault's. `owner`
    // keeps that honest: a stub finds the record it owns on any core, and prints no fault facts
    // where none is left instead of printing another thread's.
    enum class PcKind : uint8_t
    {
        EXACT,
        UNVERIFIED,
        NONE
    };

    struct FaultRecord
    {
        // The thread's handle, so a slot seated again owns none of its predecessor's records.
        kos_thread_t owner;
        // Non-null only on a record the owner's slay exit prints.
        char const* banner;
        char const* status_name;
        uint64_t status;
        uintptr_t pc;
        uintptr_t addr;
        // Null where the core latched `addr`.
        char const* addr_unit;
        bool addr_valid;
        bool valid;
        PcKind pc_kind;
        bool svc_dropped;
        // The exception whose entry the fault was taken in, 0 for none.
        uint32_t at_entry;
        // Null on every record but a contained M-profile PSP refusal's.
        char const* why;
        char const* site;
        uint32_t need;
        uint32_t lo;
        uint32_t hi;
    };

    constinit ::kickos::InstanceLocal<FaultRecord[KICKOS_NUM_CORES]> g_fault_all = {};

    // This core's cell, which only a fault taken on this core writes.
    FaultRecord& fault_record()
    {
        return g_fault_all.get()[arch_cpu_id()];
    }

    kos_thread_t owner_handle(::kickos::Thread const* t)
    {
        int const i = ::kickos::kernel().threads.index_of(t);
        if (i < 0)
        {
            return KOS_THREAD_NONE;
        }
        return ::kickos::kernel().threads.handle_for(i);
    }

    // The valid record `t` owns, on whichever core took its fault, or null. Caller holds IrqLock
    // until it has read the record, as every writer holds it over the owner and the facts.
    FaultRecord* owned_record(::kickos::Thread const* t)
    {
        kos_thread_t const h = owner_handle(t);
        if (h == KOS_THREAD_NONE)
        {
            return nullptr;
        }
        for (FaultRecord& r : g_fault_all.get())
        {
            if (r.valid and r.owner == h)
            {
                return &r;
            }
        }
        return nullptr;
    }

    // Runs in the faulting thread's own context, so `current` IS the thread that faulted.
    void record(char const* status_name, uint64_t status, uintptr_t pc, uintptr_t addr,
                int addr_valid, PcKind pc_kind)
    {
        ::kickos::IrqLock lock;
        FaultRecord& r = fault_record();
        r.owner = owner_handle(::kickos::sched::current());
        r.banner = nullptr;
        r.status_name = status_name;
        r.status = status;
        r.pc = pc;
        r.addr = addr;
        r.addr_unit = nullptr;
        r.addr_valid = (addr_valid != 0);
        r.valid = true;
        r.pc_kind = pc_kind;
        r.svc_dropped = false;
        r.at_entry = 0;
        r.why = nullptr;
    }
}

extern "C" void kickos_fault_record(char const* status_name, uint64_t status,
                                    uintptr_t pc, uintptr_t addr, int addr_valid)
{
    record(status_name, status, pc, addr, addr_valid, PcKind::EXACT);
}

extern "C" void kickos_fault_record_unverified_pc(char const* status_name, uint64_t status,
                                                  uintptr_t pc, uintptr_t addr, int addr_valid)
{
    record(status_name, status, pc, addr, addr_valid, PcKind::UNVERIFIED);
}

extern "C" void kickos_fault_record_svc_dropped(void)
{
    fault_record().svc_dropped = true;
}

extern "C" void kickos_fault_record_at_entry(uint32_t exception)
{
    fault_record().at_entry = exception;
}

extern "C" bool kickos_fault_defer_kill(void)
{
    ::kickos::Thread* const c = ::kickos::sched::current();
    if (c == nullptr or ::kickos::sched::is_idle(c) or c->dying)
    {
        return false;
    }
    ::kickos::IrqLock lock;
    c->fault_deferred = 1;
    return true;
}

extern "C" void kickos_fault_record_no_pc(char const* status_name, uint64_t status,
                                          uintptr_t addr, int addr_valid)
{
    record(status_name, status, 0, addr, addr_valid, PcKind::NONE);
}

extern "C" void kickos_fault_record_addr_unit(char const* unit)
{
    fault_record().addr_unit = unit;
}

extern "C" bool kickos_fault_frame_trusted(void const* frame, size_t bytes)
{
    ::kickos::Thread* const c = ::kickos::sched::current();
    if (c == nullptr or ::kickos::sched::is_idle(c))
    {
        return false;
    }
    if (c->stack_base == nullptr or c->stack_size == 0)
    {
        return false;
    }
    uintptr_t const lo = reinterpret_cast<uintptr_t>(c->stack_base);
    uintptr_t const hi = lo + c->stack_size;
    uintptr_t const f = reinterpret_cast<uintptr_t>(frame);
    // Written on the room REMAINING rather than as f + bytes <= hi, so a frame pointer
    // near the top of the address space cannot pass by overflowing the addition.
    return f >= lo and f < hi and bytes <= (hi - f);
}

#if KICKOS_KERNEL_STACKS
// The same guard for a backend whose trap entry has been moved onto the per-thread kernel
// stack: the frame is expected in the RUNNING thread's own block,
// [kernel_sp - KICKOS_KERNEL_STACK_SIZE, kernel_sp), the top being what thread_create seated
// and what the entry loads. kernel_sp 0 is refused: no block was seated, so there is no frame
// of this kind to believe.
extern "C" bool kickos_fault_frame_on_kernel_stack(void const* frame, size_t bytes)
{
    ::kickos::Thread* const c = ::kickos::sched::current();
    if (c == nullptr or ::kickos::sched::is_idle(c))
    {
        return false;
    }
    uintptr_t const hi = c->ctx.kernel_sp;
    if (hi == 0)
    {
        return false;
    }
    uintptr_t const lo = hi - KICKOS_KERNEL_STACK_SIZE;
    uintptr_t const f = reinterpret_cast<uintptr_t>(frame);
    // Room REMAINING, for the reason stated above.
    return f >= lo and f < hi and bytes <= (hi - f);
}
#endif

// Where a backend's redirect puts the SP, so the stub runs with the whole stack under it
// rather than at the depth the fault reached. 0 means DO NOT RELOCATE. See arch.h for the
// contract the backends implement against. The answer is the thread's own kernel block where
// one is seated, its user stack otherwise: a sibling sharing the dying thread's domain can
// rewrite the frames of a descent that prints a fault record and then walks cap_teardown and
// the scheduler.
//
// IT IS THE BLOCK'S TOP AND NOT WHERE THE DISPATCH LEFT OFF. Seated at the top, the stub
// DISCARDS any syscall_dispatch frames the block still holds, which is sound because the
// thread is dying and nothing resumes it, and it makes the block requirement the MAX of the
// dispatch class and the exit class rather than their SUM, which no block on any arch holds.
//
// kernel_sp 0 falls back to the user stack: every thread on the four armv7m presets where
// KICKOS_KERNEL_STACKS resolves 0. That fallback is measured as the EXIT class of
// check_trap_redzone.sh against the spawn floor.
extern "C" uintptr_t kickos_fault_stack_top(void)
{
    ::kickos::Thread* const c = ::kickos::sched::current();
    if (c == nullptr or ::kickos::sched::is_idle(c))
    {
        return 0;
    }
#if KICKOS_KERNEL_STACKS
    if (c->ctx.kernel_sp != 0)
    {
        return c->ctx.kernel_sp;
    }
#endif
    if (c->stack_base == nullptr or c->stack_size == 0)
    {
        return 0;
    }
    return reinterpret_cast<uintptr_t>(c->stack_base) + c->stack_size;
}

extern "C" struct arch_context* kickos_fault_contain_wild_stack(struct arch_context* offender,
                                                                char const* banner,
                                                                char const* sp_name, uintptr_t sp)
{
    ::kickos::IrqLock lock;
    ::kickos::Thread* const slain = ::kickos::sched::context_owner(offender, lock);
    bool const cancelled = slain != nullptr and slain->cancel_kind != ::kickos::CANCEL_NONE;
    struct arch_context* const next = kickos_thread_contain_wild_stack(offender, nullptr);
    if (next == nullptr)
    {
        return nullptr;
    }
    slain->wild_stack_contained = 1;
    if (not cancelled)
    {
        slain->slain_by_fault = 1;
    }
    // `current` is not the offender where a booked switch moved it, so the record names the
    // slain thread itself.
    FaultRecord& r = fault_record();
    r.owner = owner_handle(slain);
    r.banner = banner;
    r.status_name = sp_name;
    r.status = sp;
    r.pc = 0;
    r.addr = 0;
    r.addr_valid = false;
    r.valid = true;
    r.pc_kind = PcKind::NONE;
    r.why = nullptr;
    return next;
}

extern "C" struct arch_context* kickos_fault_contain_wild_psp(struct arch_context* offender,
                                                              char const* banner, char const* why,
                                                              char const* site, uint32_t psp,
                                                              uint32_t need, uint32_t lo,
                                                              uint32_t hi)
{
    struct arch_context* const next = kickos_fault_contain_wild_stack(offender, banner, "PSP", psp);
    if (next == nullptr)
    {
        return nullptr;
    }
    FaultRecord& r = fault_record();
    r.why = why;
    r.site = site;
    r.need = need;
    r.lo = lo;
    r.hi = hi;
    return next;
}

namespace
{
    // The refusal kickos_fault_contain_wild_stack made of `t`, as its record. noinline, as
    // fault_record_print.
    __attribute__((noinline)) void fault_contained_print(::kickos::Thread const* t)
    {
        char const* banner = nullptr;
        char const* sp_name = nullptr;
        unsigned long long sp = 0;
        char const* why = nullptr;
        char const* site = nullptr;
        unsigned need = 0;
        unsigned lo = 0;
        unsigned hi = 0;
        {
            ::kickos::IrqLock lock;
            FaultRecord* const r = owned_record(t);
            if (r != nullptr and r->banner != nullptr)
            {
                banner = r->banner;
                sp_name = r->status_name;
                sp = static_cast<unsigned long long>(r->status);
                why = r->why;
                site = r->site;
                need = r->need;
                lo = r->lo;
                hi = r->hi;
                r->valid = false;
            }
        }
        if (banner != nullptr)
        {
            ::kickos::kprintf_record("%s", banner);
            ::kickos::kprintf_record(KDIAG_F_FAULT_SP, t->name, sp_name, sp);
            if (why != nullptr)
            {
                ::kickos::kprintf_record(KDIAG_F_FAULT_WILD_PSP, why, site, need, lo, hi);
            }
        }
        else
        {
            ::kickos::kprintf_record(KDIAG_F_THREAD_CONTAINED, t->name);
            ::kickos::kprintf_record(KDIAG_F_FAULT_SP_LOST);
        }
    }
}

extern "C" bool kickos_fault_kill_thread(void* frame)
{
    if (not arch_fault_is_user_thread(frame))
    {
        return false;
    }
    ::kickos::Thread* const c = ::kickos::sched::current();
    // The core's own half of the rule, stated here so it does not rest on every backend's
    // predicate being exact: nothing to kill before the scheduler runs, and idle may not be
    // killed.
    if (c == nullptr or ::kickos::sched::is_idle(c))
    {
        return false;
    }
    // Set at the top of exit_current and never cleared, so a fault taken anywhere in the
    // death path (a re-fault on an overflowed stack is the case that matters) reaches the
    // dump instead of looping through the redirect again.
    if (c->dying)
    {
        return false;
    }
    arch_fault_redirect_to_exit(frame);
    return true;
}

namespace
{
    // noinline: its locals stay off the frame exit_current descends from.
    __attribute__((noinline)) void fault_record_print(::kickos::Thread const* c)
    {
        char const* who = "?";
        if (c != nullptr)
        {
            who = c->name;
        }
        // Read before the first line: a line can wait for the console, and another thread's
        // fault rewrites the record meanwhile. uint64_t is `unsigned long` on a 64-bit target
        // and `unsigned long long` on a 32-bit one, so the cast is what keeps ONE format string
        // -Wformat-clean on both.
        bool owned = false;
        char const* status_name = nullptr;
        unsigned long long status = 0;
        void* pc = nullptr;
        void* addr = nullptr;
        char const* addr_unit = nullptr;
        bool addr_valid = false;
        PcKind pc_kind = PcKind::NONE;
        bool svc_dropped = false;
        uint32_t at_entry = 0;
        {
            ::kickos::IrqLock lock;
            FaultRecord* const r = owned_record(c);
            if (r != nullptr)
            {
                owned = true;
                status_name = r->status_name;
                status = static_cast<unsigned long long>(r->status);
                pc = reinterpret_cast<void*>(r->pc);
                addr = reinterpret_cast<void*>(r->addr);
                addr_unit = r->addr_unit;
                addr_valid = r->addr_valid;
                pc_kind = r->pc_kind;
                svc_dropped = r->svc_dropped;
                at_entry = r->at_entry;
                // Consumed, so a later kill that somehow reaches here without a fresh capture
                // prints nothing of this fault's.
                r->valid = false;
            }
        }
        // kprintf_record, not kprintf: a published console DROPS the kernel chip path, and this
        // record is the one line naming the dead thread on the boards whose composition carries
        // a console driver.
        char const* format = KDIAG_F_THREAD_FAULT;
        if (::kickos::kernel().threads.is_root(c))
        {
            format = KDIAG_F_INIT_FAULT;
        }
        ::kickos::kprintf_record(format, who);
        if (not owned)
        {
            ::kickos::kprintf_record(KDIAG_F_FAULT_PC_LOST);
            return;
        }
        // status_name is null on v6-M, which latches no status.
        if (pc_kind == PcKind::NONE and status_name == nullptr)
        {
            ::kickos::kprintf_record(KDIAG_F_FAULT_NO_PC_BARE);
        }
        else if (pc_kind == PcKind::NONE)
        {
            ::kickos::kprintf_record(KDIAG_F_FAULT_NO_PC, status_name, status);
        }
        else if (pc_kind == PcKind::UNVERIFIED)
        {
            ::kickos::kprintf_record(KDIAG_F_FAULT_PC_UNVERIFIED, pc, status_name, status);
        }
        else if (status_name == nullptr)
        {
            ::kickos::kprintf_record(KDIAG_F_FAULT_PC, pc);
        }
        else
        {
            ::kickos::kprintf_record(KDIAG_F_FAULT_PC_STAT, pc, status_name, status);
        }
        if (addr_valid)
        {
            ::kickos::kprintf_record(KDIAG_F_FAULT_ADDR, addr);
            if (addr_unit != nullptr)
            {
                ::kickos::kprintf_record(KDIAG_F_FAULT_ADDR_UNIT, addr_unit);
            }
        }
        if (svc_dropped)
        {
            ::kickos::kprintf_record(KDIAG_F_FAULT_SVC_DROPPED);
        }
        if (at_entry != 0)
        {
            ::kickos::kprintf_record(KDIAG_F_FAULT_AT_ENTRY, static_cast<unsigned>(at_entry));
        }
    }
}

extern "C" void kickos_thread_fault_exit(void)
{
    ::kickos::Thread* const c = ::kickos::sched::current();
#if KICKOS_WITNESS_UACCESS
    ::kickos::witness_uaccess_fault_exit(c);
#endif
#if KICKOS_KERNEL_STACKS
    // The stub completes the death on any stack, so this is the only witness that it runs
    // where a domain sibling cannot rewrite its frames.
    KICKOS_ASSERT(c == nullptr or c->ctx.kernel_sp == 0
                  or kickos_fault_frame_on_kernel_stack(__builtin_stack_address(), 0));
#endif
    if (c != nullptr and c->wild_stack_contained != 0)
    {
        fault_contained_print(c);
    }
    else
    {
        fault_record_print(c);
    }
    ::kickos::krecord_close();
    ::kickos::sched::exit_current(KOS_EXIT_FAULT, ::kickos::sched::EXIT_FAULTED);
}
