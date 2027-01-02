// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Architecture and runtime hooks for kernel fixtures. To check required symbols:
//   nm --undefined-only <objects> | comm -23 - <defined-symbols>

#include <stdio.h>
#include <stdlib.h>

#include <kickos/console_tx.h>
#include <kickos/domain.h>
#include <kickos/instance.h>
#include <kickos/irq.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/klock.h>
#include <kickos/sched.h>
#include <kickos/sync.h>
#include <kickos/task.h>
#include <kickos/time.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>

#include "kfixture.h"

// Set where the real kernel/init/console.cc is linked, which defines what these stub.
#ifndef KSEAM_REAL_CONSOLE
#define KSEAM_REAL_CONSOLE 0
#endif

// Set where the real kernel/domain/domain.cc is linked, which defines what domain_for,
// domain_ref and domain_release stub.
#ifndef KSEAM_REAL_DOMAIN
#define KSEAM_REAL_DOMAIN 0
#endif

extern "C"
{
#if defined(KICKOS_ARCH_CURRENT_ONE_READ)
    void* arch_current_load(void)
    {
        return kickos::kernel().current(kickos_kernel_core());
    }

    void arch_current_store(void*)
    {
    }
#endif

    // A zero lock count marks a capability-sweep gap for injected actions.
    arch_irq_state_t arch_irq_save(void)
    {
        kickos::testfix::note_irq_save();
        return 0;
    }

    void arch_irq_restore(arch_irq_state_t)
    {
        kickos::testfix::note_irq_restore();
    }

    int arch_in_isr(void)
    {
        if (kickos::testfix::irq_depth() == 0)
        {
            kickos::testfix::g_in_isr_unmasked++;
        }
        if (kickos::testfix::g_in_isr)
        {
            return 1;
        }
        return 0;
    }

#if KICKOS_HAVE_MPU
    void kickos_arch_mpu_load(struct arch_mpu_encoded const* image, struct arch_mpu_slot const* stack)
    {
        kickos::testfix::g_now_ns += kickos::testfix::g_seat_cost_ns;
        kickos::testfix::g_loads++;
        kickos::testfix::g_loaded_stack = stack;
        kickos::testfix::g_loaded_devices = 0;
        for (unsigned i = 0; i < ARCH_MPU_TASK_SLOTS; i++)
        {
            if (arch_mpu_encoded_seated(image, i) and (image->attr[i] & ARCH_MPU_DEV) != 0)
            {
                kickos::testfix::g_loaded_devices++;
            }
        }
    }

    // This fixture describes MPU regions but does not enforce them.
    uint32_t arch_mpu_encode(struct arch_mpu_region const* regions, size_t n, struct arch_mpu_encoded* out)
    {
        for (size_t i = 0; i < n; i++)
        {
            out->attr[i] = regions[i].attr;
        }
        out->seated = (static_cast<uint32_t>(1) << n) - 1u;
        return out->seated;
    }

    void arch_mpu_encode_stack(uintptr_t base, size_t size, struct arch_mpu_slot* out)
    {
        out->base = base;
        out->size = size;
    }
#endif

    // IRQ tests inspect Kernel::irq_table; the default handler marks a free line.
    void arch_irq_mask(int line)
    {
        if (line >= 0 and line < KICKOS_MAX_IRQ)
        {
            kickos::testfix::g_line_armed[line] = false;
        }
    }

    void arch_irq_unmask(int line)
    {
        if (line >= 0 and line < KICKOS_MAX_IRQ)
        {
            kickos::testfix::g_line_armed[line] = true;
        }
    }

    void arch_irq_route(int line, uint32_t)
    {
        kickos::testfix::g_routed_armed = 0;
        if (line >= 0 and line < KICKOS_MAX_IRQ and kickos::testfix::g_line_armed[line])
        {
            kickos::testfix::g_routed_armed = 1;
        }
    }

    bool arch_irq_line_kernel_owned(int)
    {
        return false;
    }

    bool arch_irq_inject(int)
    {
        return true;
    }

    void arch_irq_clear_pending(int line)
    {
        if (line >= 0 and line < KICKOS_MAX_IRQ)
        {
            kickos::testfix::g_line_clears[line]++;
        }
    }

    void arch_idle_wait(void)
    {
        kickos::testfix::note_park();
    }

#if KICKOS_NUM_CORES > 1
    // At one core arch_cpu_id is a macro folding to a literal and no source in the tree may
    // define it.
    uint32_t arch_cpu_id(void)
    {
        return kickos::testfix::g_core;
    }
#endif

#if KICKOS_KERNEL_CORES > 1
    void arch_kernel_lock(void)
    {
        kickos::testfix::note_klock_acquire();
    }

    void arch_kernel_unlock(void)
    {
        kickos::testfix::note_klock_release();
    }

#if KICKOS_DEBUG
    int arch_kernel_lock_held(void)
    {
        if (kickos::testfix::klock_held())
        {
            return 1;
        }
        return 0;
    }
#endif

    // A raise naming the calling core is its own; the rest is a cross-core raise.
    void arch_ipi_raise(uint32_t cores)
    {
        uint32_t const self = 1u << kickos::testfix::g_core;
        if ((cores & self) != 0)
        {
            kickos::testfix::g_ipi_self_raises++;
        }
        if ((cores & ~self) != 0)
        {
            kickos::testfix::g_ipi_sends++;
            kickos::testfix::g_ipi_send_mask |= cores & ~self;
        }
    }

    void arch_ipi_send(uint32_t cores)
    {
        kickos::testfix::g_ipi_sends++;
        kickos::testfix::g_ipi_send_mask |= cores;
    }

    void arch_ipi_wait(uint32_t)
    {
    }
#endif

#if defined(KICKOS_TELEMETRY) && KICKOS_TELEMETRY
    uint32_t arch_trace_now(void)
    {
        return static_cast<uint32_t>(kickos::testfix::g_now_ns);
    }

    void arch_trace_stamp_id(struct arch_context*, uint16_t) {}

    int kickos_rtt_write_record_ch1(uint8_t const*, size_t)
    {
        return 1; // accepted: a 0 here would count a drop on every record
    }
#endif

    // The stub returns, so restore the lock and depth that sched::start
    // will release when its scope exits.
    void arch_start(struct arch_context*, struct arch_context*)
    {
        kickos::klock_enter();
    }

    void arch_switch(struct arch_context* from, struct arch_context* to)
    {
        kickos::testfix::note_switch(kickos::testfix::thread_of_context(from),
                                     kickos::testfix::thread_of_context(to));
    }

    void arch_ctx_redirect(struct arch_context* ctx, void (*entry)(void* arg),
                           void* stack_base, size_t stack_size)
    {
        kickos::testfix::note_ctx_redirect(kickos::testfix::thread_of_context(ctx), entry,
                                           stack_base, stack_size);
    }

    // Link-only stubs.
    bool arch_fault_is_user_thread(void*)
    {
        return false;
    }

    void arch_fault_redirect_to_exit(void*)
    {
    }

#if not KSEAM_REAL_CONSOLE
    void console_note_driver_death(void)
    {
        kickos::testfix::g_console_noted++;
        kickos::testfix::trace_add("note");
    }

    // The device is back with the driver's end.
    int console_users_admitted(void)
    {
        return 1;
    }

    int console_chip_writers(void)
    {
        return 0;
    }

    // No ring: a refused writer offers its line again at once.
    int console_tx_make_room(uint32_t)
    {
        return 0;
    }

    int console_tx_room_want(uint32_t needed)
    {
        kickos::testfix::g_room_wanted = needed;
        return 0;
    }

    uint32_t console_tx_sent(void)
    {
        return 0;
    }

    uint32_t console_held_ready(void)
    {
        return kickos::testfix::g_held_len - kickos::testfix::g_held_off;
    }

    char const* console_held_data(void)
    {
        return kickos::testfix::g_held + kickos::testfix::g_held_off;
    }

    void console_held_take(uint32_t n)
    {
        kickos::testfix::g_held_off = kickos::testfix::g_held_off + n;
    }

    void console_held_written(void)
    {
    }

    // Always fail shutdown so exit(0) cannot hide unrun tests.
    // Tests of last-thread exit must keep another thread live.
    void kickos_terminate(int status)
    {
        printf("FIXTURE FAIL: kickos_terminate(%d) ended the arm\n", status);
        exit(1);
    }
#endif
}

extern "C" int arch_periph_disable(uintptr_t base)
{
    using namespace kickos::testfix;
    if (g_periph_disables < PERIPH_RECORD_MAX)
    {
        g_periph_disabled[g_periph_disables] = base;
    }
    g_periph_disables++;
    if (g_periph_disable_probe != nullptr)
    {
        g_periph_disable_probe();
    }
    kickos::Thread const* const c = kickos::kernel().current(kickos_kernel_core());
    for (arch_mpu_region const& r : kickos::thread_regions(c))
    {
        if ((r.attr & ARCH_MPU_DEV) != 0 and r.base == base)
        {
            g_periph_disables_held++;
            break;
        }
    }
    return g_periph_disable_rc;
}

#if not KSEAM_REAL_CONSOLE
void console_on_driver_death(void)
{
    kickos::testfix::g_console_reclaimed++;
    kickos::testfix::trace_add("reclaim");
}
#endif

namespace kickos
{
#if not KSEAM_REAL_CONSOLE
    // Link-only stubs: a record here never reaches a console.
    void krecord_end(Task const*)
    {
    }

    void krecord_close(void)
    {
    }

    uint64_t console_line_wait(Thread const*, List** queue, Held)
    {
        *queue = nullptr;
        return 0;
    }

    void kconsole_slain(void)
    {
    }

    uint32_t kprintf_fault(char const* fmt, ...)
    {
        if (testfix::g_fault_fmts < testfix::FAULT_FMT_MAX)
        {
            testfix::g_fault_fmt[testfix::g_fault_fmts] = fmt;
            testfix::g_fault_fmts = testfix::g_fault_fmts + 1;
        }
        return 0;
    }

    void kprintf_record(char const* fmt, ...)
    {
        if (testfix::g_fault_fmts < testfix::FAULT_FMT_MAX)
        {
            testfix::g_fault_fmt[testfix::g_fault_fmts] = fmt;
            testfix::g_fault_fmts = testfix::g_fault_fmts + 1;
        }
    }

    bool kconsole_record_wait(uint32_t)
    {
        return false;
    }

    bool console_window_held(void)
    {
        return testfix::g_console_window_held;
    }

    extern "C" __attribute__((weak)) int console_handover_refused(void)
    {
        return static_cast<int>(testfix::g_handed_over_by != nullptr or testfix::g_handover_task != nullptr);
    }

    void console_publish_settle(Thread const* t)
    {
        if (testfix::g_handed_over_by == t)
        {
            testfix::g_handed_over_by = nullptr;
            testfix::g_handover_task = t->task;
        }
    }

    bool console_handed_over_by(Task const* t)
    {
        return t != nullptr and testfix::g_handover_task == t;
    }

    void console_handover_pass(Task const* from, Task const* to)
    {
        if (console_handed_over_by(from))
        {
            testfix::g_handover_task = to;
        }
    }

    void console_handover_keep(Task const* from, Thread* to)
    {
        if (console_handed_over_by(from))
        {
            testfix::g_handover_task = nullptr;
            testfix::g_handed_over_by = to;
        }
    }

    bool console_handover_undo(Thread const* publisher, Task const* t)
    {
        bool const undone = console_handed_over_by(t)
                            or (publisher != nullptr and testfix::g_handed_over_by == publisher);
        if (undone)
        {
            testfix::g_handed_over_by = nullptr;
            testfix::g_handover_task = nullptr;
        }
        return undone;
    }
#endif

#if not KSEAM_REAL_DOMAIN
    // A domain per task: the production default-user singleton is not shared here.
    Domain* domain_for(uint32_t, void*, size_t, uint32_t, Domain*, int* err)
    {
        void (*const probe)() = testfix::g_domain_for_probe;
        testfix::g_domain_for_probe = nullptr;
        if (probe != nullptr)
        {
            probe();
        }
        *err = 0;
        for (int i = 0; i < testfix::FIXTURE_DOMAIN_SLOTS; i++)
        {
            if (testfix::g_domain_refs[i] == 0 and not testfix::g_domain_live[i])
            {
                testfix::g_domain_live[i] = true;
                return &testfix::g_domains[i];
            }
        }
        *err = KOS_ENOMEM;
        return nullptr;
    }

    void domain_ref(Domain* d)
    {
        int const i = testfix::domain_index(d);
        if (i < 0)
        {
            return;
        }
        testfix::g_domain_refs[i]++;
    }

    void domain_regions_seat(Domain const* d, size_t, MpuSet* set)
    {
        set->clear();
        if (d != nullptr and d->region_count != 0)
        {
            (void)set->add(d->regions[0].base, d->regions[0].size, d->regions[0].attr);
        }
    }

    void domain_release(Domain* d)
    {
        int const i = testfix::domain_index(d);
        if (i < 0)
        {
            return;
        }
        if (testfix::g_domain_refs[i] == 0)
        {
            // Admission can be abandoned before taking a reference. Free that live slot
            // without decrementing; releasing an already-free slot is an error.
            if (not testfix::g_domain_live[i])
            {
                printf("FIXTURE FAIL: domain_release below zero\n");
                exit(1);
            }
            testfix::g_domain_live[i] = false;
            return;
        }
        testfix::g_domain_refs[i]--;
        if (testfix::g_domain_refs[i] == 0)
        {
            testfix::g_domain_live[i] = false;
        }
#if KICKOS_HAVE_ASPACE
        testfix::note_member_release();
#endif
    }

#if KICKOS_HAVE_ASPACE
    void domain_retire_handles(Domain* d)
    {
        if (d != nullptr)
        {
            d->generation++;
        }
    }

    // No fake domain holds a space.
    Domain* domain_retire_handoff(Domain*) { return nullptr; }
    void domain_shed(Domain*) {}
#endif
#endif

#ifndef KFIXTURE_REAL_TIME
    uint64_t ktime_now()
    {
        return testfix::g_now_ns;
    }

    void ktime_rearm(Thread const*, Held)
    {
    }

    void ktime_deadline_cancel(Thread* t, Held)
    {
        t->on_timer = false;
        t->timer_wall = false;
    }

    // The realtime clock reads the monotonic one here: no set ever offsets it. No clock runs
    // either, so an unpassed deadline expires only through thread_abort_park.
    bool ktime_limit_word_passed(uint64_t word, uint32_t)
    {
        return word <= testfix::g_now_ns;
    }

    void ktime_deadline_arm_at(Thread* t, uint64_t deadline_ns, bool wall, Held)
    {
        t->deadline_ns = deadline_ns;
        t->on_timer = true;
        t->timer_wall = wall;
    }

    void ktime_limit_word_arm(Thread* t, uint64_t word, uint32_t kind, Held held)
    {
        ktime_deadline_arm_at(t, word, kind == KOS_LIMIT_REALTIME, held);
    }

    // No deadline is queued here to move.
    void ktime_wall_shift(int64_t, Held)
    {
    }

    void ktime_slice_start(Thread* t, Held)
    {
        policy_on_switch_in(t, testfix::g_now_ns);
    }

    void ktime_seat(Thread* t, Held held)
    {
        if (policy_sliced(t))
        {
            ktime_slice_start(t, held);
        }
    }

    void ktime_land(Held held)
    {
        if (kernel().switch_landing_owed[kickos_kernel_core()] == 0)
        {
            return;
        }
        kernel().switch_landing_owed[kickos_kernel_core()] = 0;
        ktime_seat(kernel().current(kickos_kernel_core()), held);
    }

    void ktime_land_at_isr_exit()
    {
        if (kernel().switch_landing_owed[kickos_kernel_core()] == 0)
        {
            return;
        }
        IrqLock lock;
        ktime_land(lock);
    }
#endif
}

#ifdef KFIXTURE_REAL_TIME
namespace kickos
{
    namespace testfix
    {
        uint64_t g_comparator[KICKOS_KERNEL_CORES] = {};

        namespace
        {
            uint64_t& comparator_here()
            {
#if KICKOS_KERNEL_CORES > 1
                return g_comparator[g_core];
#else
                return g_comparator[0];
#endif
            }
        }
    }
}

// The real kernel/time/time.cc answers the ktime half; this is the clock beneath it.
extern "C"
{
    uint64_t arch_clock_now(void)
    {
        return kickos::testfix::g_now_ns;
    }

    void arch_timer_arm(uint64_t deadline_ns)
    {
        kickos::testfix::g_timer_writes++;
        kickos::testfix::comparator_here() = deadline_ns;
    }

    void arch_timer_disarm(void)
    {
        kickos::testfix::g_timer_writes++;
        kickos::testfix::comparator_here() = UINT64_MAX;
    }
}
#endif
