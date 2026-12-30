// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The rv64imac cross-core doorbell and ticket kernel lock: the CLINT raise, sip.SSIP, the
// service's translation fence, and the secondary park. The protocol over them is in
// arch/common/doorbell_protocol.cc.
//
// An own-image AMP node has the raise and the barrier alone.
//
// The rendezvous cells are shared memory: a CLINT msip word carries the wake and nothing back.
// The holder alone advances g_now_serving.
//
// SSIP carries both a peer's raise and this hart's own device-line injection, so the cell and
// not the raise says a service is owed (kickos_rv64_doorbell_pending).

#include <kickos/arch/arch.h>
#include <kickos/arch/percpu.h>
#include <kickos/arch/doorbell_protocol.h>
#include <kickos/arch/klock_owner.h>
#include <kickos/arch/rv64_doorbell.h>

#if (KICKOS_NUM_CORES > 1 || KICKOS_AMP_NODE)

extern "C"
{

void kickos_doorbell_raise(uint32_t cores)
{
    kickos_rv64_doorbell_send(cores);
}

// A FULL barrier: the pairing it serves is a store then a load on both sides, the one direction
// release and acquire leave free. Over the I/O domain too: the store may be the one that opens this
// core's doorbell at its controller, ahead of the load that finds what was sent before it.
void arch_ipi_fence(void)
{
    __asm volatile("fence iorw, iorw" ::: "memory");
}

}

#endif

#if KICKOS_NUM_CORES > 1

#include <kickos/sys/atomic.h>

#include <stddef.h>
#include <stdint.h>

extern "C" void kfault_terminate(void) __attribute__((noreturn));
extern "C" void kickos_rv64_init(void);

namespace
{
    // Nonzero once hart i has reached the park. Written by that hart alone.
    kickos::doorbell::PartCell g_online[KICKOS_NUM_CORES] = {};

    // A parked secondary drops sie.STIE: a timer trap there would enter kickos_isr_timer with
    // no scheduler to serve.
    constexpr uint64_t SIE_STIE = 1ull << 5;

    constexpr uint64_t SIP_SSIP = 1ull << 1;

    // A hart servicing the doorbell outside its handler owes this call.
    void doorbell_clear(void)
    {
        __asm volatile("csrc sip, %0" ::"r"(SIP_SSIP) : "memory");
    }

    // A self-raise needs no trip through the machine-mode trampoline a peer's raise takes.
    void doorbell_raise_self(void)
    {
        __asm volatile("csrs sip, %0" ::"r"(SIP_SSIP) : "memory");
    }

    struct Part
    {
        static void clear(void)
        {
            doorbell_clear();
        }
        static void raise_self(void)
        {
            doorbell_raise_self();
        }
        static bool inject_owed(void)
        {
            return kickos_rv64_inject_owed() != 0;
        }
        // WFI wakes on an interrupt pending in sie whatever sstatus.SIE says, and the window
        // then takes it.
        static void sleep(void)
        {
            arch_idle_wait();
            arch_irq_window();
        }
        static void open(void)
        {
            arch_irq_window();
        }
        // The timer goes back: this hart is about to own a scheduler that arms deadlines.
        static void before_start(void)
        {
            __asm volatile("csrs sie, %0" ::"r"(SIE_STIE) : "memory");
        }
    };

#if KICKOS_KERNEL_CORES > 1
    // Separate lines so a draw's write does not invalidate the line every waiter loads
    // g_now_serving from.
    alignas(KICKOS_DOORBELL_LINE) uint32_t g_next_ticket = 0;
    alignas(KICKOS_DOORBELL_LINE) uint32_t g_now_serving = 0;
#endif
}

extern "C"
{

int kickos_rv64_doorbell_pending(void)
{
    if (kickos::doorbell::pending())
    {
        return 1;
    }
    return 0;
}

} // extern "C"

// SFENCE.VMA with rs1 = rs2 = x0 is global, so one execution after observing any outstanding
// request covers all of them.
//
// A hart must run SFENCE.VMA itself: the ISA gives no way to perform it for another hart.
kickos::doorbell::Fenced kickos::doorbell::service_fence(Observed)
{
    __asm volatile("sfence.vma zero, zero" ::: "memory");
    return Fenced();
}

extern "C"
{

void kickos_doorbell_poll(void)
{
    kickos::doorbell::poll<Part>();
}

#if KICKOS_KERNEL_CORES > 1
void arch_ipi_raise(uint32_t cores)
{
    uint32_t const self = 1u << arch_cpu_id();
    kickos_rv64_doorbell_send(cores & ~self);
    if ((cores & self) != 0)
    {
        doorbell_raise_self();
    }
}
#endif

// Makes every peer run its own SFENCE.VMA, there being no broadcast form.
void kickos_rv64_translation_rendezvous(uint32_t peers)
{
    arch_ipi_send(peers);
    arch_ipi_wait(peers);
}

#if KICKOS_KERNEL_CORES > 1
void arch_kernel_lock(void)
{
    // Relaxed: a drawn ticket grants nothing and publishes nothing.
    uint32_t const ticket = __atomic_fetch_add(&g_next_ticket, 1u, __ATOMIC_RELAXED);
    // An acquire load would put a fence in every turn of the wait.
    kickos::doorbell::await_turn(
        [ticket] { return __atomic_load_n(&g_now_serving, __ATOMIC_RELAXED) == ticket; });
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    kickos::klock::owner_take();
}

// Pairs with the fence the wait leaves on, so everything done under the lock publishes before the
// next ticket is served.
void arch_kernel_unlock(void)
{
    kickos::klock::owner_drop();
    uint32_t const served = __atomic_load_n(&g_now_serving, __ATOMIC_RELAXED);
    __atomic_store_n(&g_now_serving, served + 1u, __ATOMIC_RELEASE);
}
#endif

void kickos_rv64_doorbell_park(void)
{
    // stimecmp's reset value is not architecturally all-ones, so the timer is disarmed
    // explicitly.
    arch_timer_disarm();
    __asm volatile("csrc sie, %0" ::"r"(SIE_STIE) : "memory");
    kickos::doorbell::park<Part>();
}

uint32_t kickos_rv64_core_online_read(uint32_t id)
{
    if (id >= KICKOS_NUM_CORES)
    {
        return 0;
    }
    return g_online[id].v.load();
}

// A released secondary's first supervisor code. kickos_rv64_init is per-hart and seats this
// hart's identity.
void kickos_rv64_secondary_entry(void)
{
    arch_timer_disarm();
    kickos_rv64_init();

    uint32_t const id = arch_cpu_id();
    if (id != 0 and id < KICKOS_NUM_CORES)
    {
        g_online[id].v = 1u;
        kickos_rv64_doorbell_park();
    }
    while (true)
    {
        __asm volatile("wfi");
    }
}

}

#endif
