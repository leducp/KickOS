// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The instance-scoped kernel runtime core. Several kernel instances may co-reside in one
// host process, one per simulated MCU, so nothing here may become a file-static. App-owned
// objects (TCBs) stay caller-owned; this holds only the runtime's own bookkeeping.
// The sim arch backend keeps its own parallel SimInstance and never crosses the arch seam.
//
// State a module owns privately stays in that module and wraps in InstanceLocal
// (instance_local.h) rather than moving here.

#ifndef KICKOS_INSTANCE_H
#define KICKOS_INSTANCE_H

#include <stdint.h>
#include <stddef.h>

#include <kickos/arch/arch.h>
#include <kickos/chip_limits.h>
#include <kickos/config.h>
#include <kickos/domain.h>
#include <kickos/frame_pool.h>
#include <kickos/endpoint.h>
#include <kickos/instance_local.h>
#include <kickos/irq.h>
#include <kickos/list.h>
#include <kickos/notify.h>
#include <kickos/pools.h>
#include <kickos/presync.h>
#include <kickos/slotpool.h>
#include <kickos/task.h>
#include <kickos/thread.h>
#include <kickos/sync.h>

namespace kickos
{
    // A slot index in [0, KICKOS_KERNEL_CORES). It converts to an integer and no integer converts
    // to it, so a slot is never arch_cpu_id(), the machine's identity, which under AMP answers
    // 1..3 on a peer. A one-core kernel's is slot 0 whatever it is written from: a cast of that
    // identity indexes no further.
#if KICKOS_KERNEL_CORES > 1
    enum KernelCore : uint32_t
    {
    };
#else
    class KernelCore
    {
      public:
        constexpr explicit KernelCore(uint32_t)
        {
        }
        constexpr operator uint32_t() const
        {
            return 0u;
        }
    };
#endif

    // The running core's slot. A macro: an inline function here compiles to other code.
#if KICKOS_MULTICORE_MODEL_SHARED
#define kickos_kernel_core() static_cast<::kickos::KernelCore>(arch_cpu_id())
#else
#define kickos_kernel_core() static_cast<::kickos::KernelCore>(0u)
#endif

    // Read from the thread, never the calling core: this is what lets a core remove a thread
    // another core readied.
    inline KernelCore queue_core_of(Thread const* t)
    {
#if KICKOS_KERNEL_CORES > 1
        return static_cast<KernelCore>(t->queue_core);
#else
        (void)t;
        return static_cast<KernelCore>(0u);
#endif
    }

    // The slots from `first` on, in order.
    class KernelCores
    {
      public:
        class Iterator
        {
          public:
            KernelCore operator*() const
            {
                return static_cast<KernelCore>(at);
            }
            void operator++()
            {
                at++;
            }
            bool operator!=(Iterator other) const
            {
                return at != other.at;
            }

          private:
            friend class KernelCores;
            uint32_t at;
        };

        static constexpr KernelCores all()
        {
            return KernelCores(0u);
        }

        // Every slot but 0, the one kmain boots on.
        static constexpr KernelCores peers()
        {
            return KernelCores(1u);
        }

        Iterator begin() const
        {
            Iterator i;
            i.at = first;
            return i;
        }
        Iterator end() const
        {
            Iterator i;
            i.at = KICKOS_KERNEL_CORES;
            return i;
        }

      private:
        constexpr explicit KernelCores(uint32_t f)
            : first(f)
        {
        }

        uint32_t first;
    };

    struct Kernel;

    // One cell per slot, reached only through Kernel's accessors. They sit on Kernel and not
    // here: a subscript through this member's own address compiles to other code.
    template <typename T>
    class PerCore
    {
        friend struct Kernel;
        T cells[KICKOS_KERNEL_CORES] = {};
    };

#if KICKOS_KERNEL_CORES > 1
    // A ring's depth for a pool of `slots` thread slots. A pool slot is named by at most one
    // HANDOFF, while HANDED, and one RESEAT, while its reseat_owed is set, machine-wide, so a
    // ring this deep cannot fill and a producer never reads the consumer's tail to publish.
    constexpr uint32_t sched_ring_depth_for(uint32_t entries)
    {
        uint32_t depth = 1u;
        while (depth < entries)
        {
            depth = depth << 1u;
        }
        return depth;
    }

    // One dispatch applies at most this many entries, so its masked work is a build constant.
    constexpr uint32_t SCHED_DRAIN_BUDGET = 8u;

    // An entry names a pool slot, as a HANDOFF, or with this bit as a RESEAT.
    constexpr uint16_t SCHED_ENTRY_RESEAT = 0x8000u;
    static_assert(KICKOS_THREAD_SLOT_CEILING <= SCHED_ENTRY_RESEAT,
                  "a pool slot index would reach the RESEAT bit of a ring entry");

    // A line per writer, as the kernel lock's rows are (kernel/sync/klock.cc).
    constexpr size_t SCHED_LINE = 64u;

    using SchedSeq = Atomic<uint32_t, Order::ACQUIRE | Order::RELEASE>;

    // Core p's producer row, written by p alone.
    struct alignas(SCHED_LINE) SchedOut
    {
        SchedSeq head[KICKOS_KERNEL_CORES] = {};       // entries published toward each core
        uint32_t staged[KICKOS_KERNEL_CORES] = {};     // entries written toward each core
        SchedSeq drop_asked[KICKOS_KERNEL_CORES] = {}; // drops p has asked of each holder
        // Every core staged toward, drop-asked or asked a dispatch since the last flush: the
        // flush reads nothing else while it is zero, so a stage or an ask that misses it is never
        // published.
        uint32_t raise = 0;
        // p's level plus one, published at every change of p's bitmap once p has started: zero
        // is "not started", and a non-zero initialiser would move Kernel out of .bss.
        Atomic<uint8_t, Order::ACQUIRE | Order::RELEASE> level = 0;
    };

    // Core c's consumer row, written by c alone.
    struct alignas(SCHED_LINE) SchedIn
    {
        SchedSeq tail[KICKOS_KERNEL_CORES] = {};      // how far c has drained each producer's ring
        SchedSeq drop_took[KICKOS_KERNEL_CORES] = {}; // how far c has answered each asker's drops
        uint8_t cursor = 0;                           // the producer c's next drain starts at
    };
#endif

    // An object pool's storage, the running instance's (<kickos/pools.h>), and the budget its
    // claims are charged to.
    template <class T, SlotStore<T> KernelPools::*Field, BudgetKind Kind>
    struct PoolStore
    {
        static constexpr BudgetKind KIND = Kind;

        static T* slots()
        {
            return pool_local((kickos_kernel_pools.*Field).slots);
        }
        static SlotArrays const* arrays()
        {
            return &(kickos_kernel_pools.*Field).arrays;
        }
        static int count()
        {
            return (kickos_kernel_pools.*Field).arrays.count;
        }
    };

#if not KICKOS_PRESYNC
    struct CreateStage
    {
        kos_task_params task_params = {};
        kos_thread_params params = {};
    };
#endif

    struct Kernel
    {
        Thread*& current(KernelCore c)
        {
            return currents.cells[c];
        }
        Thread* current(KernelCore c) const
        {
            return currents.cells[c];
        }
        Thread*& idle(KernelCore c)
        {
            return idles.cells[c];
        }
        Thread* idle(KernelCore c) const
        {
            return idles.cells[c];
        }
        arch_context& boot(KernelCore c)
        {
            return boots.cells[c];
        }
        // Core c's deadlines, sorted ascending by deadline_ns. A parked thread's deadline is on
        // the queue its queue_core names, which is the core it parked on.
        Thread*& sleepq(KernelCore c)
        {
            return sleepqs.cells[c];
        }

        // --- scheduler mechanism (sched.cc, policy_fifo_rr.cc) ---
        // One set per core. A thread sits on exactly one core's structure, named by its
        // queue_core, so a core picks without consulting any peer's state.
        List ready[KICKOS_KERNEL_CORES][KICKOS_NUM_PRIO]; // per priority; running at front
        uint32_t ready_bitmap[KICKOS_KERNEL_CORES] = {};  // bit p set iff ready[c][p] non-empty
        PerCore<Thread*> currents;
        PerCore<Thread*> idles;
        unsigned live = 0; // non-idle threads not yet EXITED
#if KICKOS_KERNEL_CORES > 1
        // seated_prio[c]: the priority core c's last pass seated, left high across a lowering so
        // that pass sees the drop. Written and read by c alone.
        uint8_t seated_prio[KICKOS_KERNEL_CORES] = {};
        // counted_prio[c]: the highest level a placer may have declined core c at since c last
        // looked for a waiting thread, though no pass of c seats it: a thread on its way to c,
        // raised there by a peer, or gone from c's top between two passes. Any core raises it.
        uint8_t counted_prio[KICKOS_KERNEL_CORES] = {};
        void count_level(uint32_t core, uint32_t prio)
        {
            if (prio > counted_prio[core])
            {
                counted_prio[core] = static_cast<uint8_t>(prio);
            }
        }
        // on_cpu[c]: the thread whose registers core c holds; current runs ahead of it between a
        // booked switch and its exit. Written and read by c alone.
        Thread* on_cpu[KICKOS_KERNEL_CORES] = {};
#endif
        PerCore<arch_context> boots;

        // Per-Kernel monotonic thread-id counter (thread.cc). Starts at 0 so the
        // first thread created (idle, in kmain) is id 0; wraps skip 0 and 0xFFFF.
        uint16_t next_tid = 0;

#if defined(KICKOS_TELEMETRY) && KICKOS_TELEMETRY
        // --- telemetry counters (ktrace.h) ---
        // trace_records_attempted equals the last seq issued and is carried in SESSION for
        // the host cross-check; attempted minus dropped is what was delivered.
        uint16_t trace_seq = 0;
        uint32_t trace_records_attempted = 0;
        uint32_t trace_dropped = 0;
        uint16_t trace_probe_overhead = 0; // measured once at ktrace_init (SESSION)
#endif

        // Tasks currently holding a creator hold (task.cc). Declared here, away from the
        // task pool below, because the two bytes before `sleepqs` are padding on every
        // 32-bit target regardless of telemetry posture: microbit's `_ebss` is its arena
        // base, so a byte that grows the struct costs a whole allocation granule.
        uint16_t task_holds = 0;

        // --- tickless time (time.cc) ---
        PerCore<Thread*> sleepqs;
        // What each core's one-shot comparator is programmed for, and the sole authority for
        // it. UINT64_MAX means disarmed. Zero-initialised deliberately: 0 is a value no
        // computation here can produce (arm_slice answers UINT64_MAX for a FIFO thread,
        // a deadline is floored at now + MIN_DELTA), so the first rearm always programs
        // whatever a bring-up probe left in the hardware.
        uint64_t timer_armed_ns[KICKOS_KERNEL_CORES] = {};
#if KICKOS_SCHED_PERIODIC_TICK
        // Each core's next tick, absolute, moved only by the timer once it has passed; 0 is unset.
        uint64_t tick_next_ns[KICKOS_KERNEL_CORES] = {};
#endif

        // --- object pools, their storage the system's (<kickos/pools.h>) ---
        // The records of the user words threads wait on, one per thread slot since each waiter
        // parks on one, and the live ones listed for the keyed lookup.
        PoolSpan<WordRecord> word_records() const
        {
            return pool_span(kickos_kernel_pools.word_records, kickos_kernel_pools.thread_slots);
        }
        WordRecord* word_active = nullptr;
        // Per declaration, by its dense index, the head of its INSTANCE watches, linked through
        // their capability entries (kernel/task/start_watch.cc).
        PoolSpan<uint16_t> start_watches() const
        {
            return pool_span(kickos_kernel_pools.start_watches, kickos_kernel_pools.decl_count);
        }
        // Endpoint (IPC rendezvous) pool and its object-side refcount, owned by the cap layer:
        // how many caps name slot i. alloc sets 1, delegate bumps, close decrements, and 0
        // frees the slot; obj_ref_inc refuses with -KOS_EOVERFLOW at the uint8_t ceiling rather
        // than wrapping. recv_holders lives solely in the Endpoint struct, and shares that
        // ceiling because one obj_ref_inc moves both counters or neither.
        SlotPool<Endpoint, PoolStore<Endpoint, &KernelPools::endpoints, BudgetKind::ENDPOINTS>> endpoints;
#if KICKOS_AMP_NODE
        FarSendWaits far_send;
#endif
        // How many domain slots past the immortal two were ever claimed (domain.cc); the charged
        // pools' slot the next holdings epoch clears (cap.cc).
        uint16_t domain_fresh = 0;
        uint16_t hold_sweep = 0;
        // Per core: a switch booked for a later exception has not landed yet (ktime_land).
        uint8_t switch_landing_owed[KICKOS_KERNEL_CORES] = {};
        // Idle's TCB; the thread pool below never seats it. Its stack comes from the arena
        // (boot_stack_alloc).
        Thread idle_tcb;
#if KICKOS_KERNEL_CORES > 1
        // The other cores' idle TCBs. Outside the thread pool, exactly as idle_tcb is.
        Thread idle_tcb_peer[KICKOS_KERNEL_CORES - 1];
#endif
        // A spawn's window list, staged here and not on the spawner's stack, whose every byte
        // is one of each thread's kernel block on the trap red zone. Read only within the
        // IrqLock hold that wrote it, which is the cross-core kernel lock above one core.
        kos_window window_stage[KICKOS_MAX_THREAD_WINDOWS] = {};
        // A create's delegations and their destinations, read once from the caller as it
        // starts: its admission and its spawn read these, under the same rule as window_stage.
        kos_cap_grant grant_stage[KICKOS_MAX_SPAWN_GRANTS] = {};
        uint16_t dest_stage[KICKOS_MAX_SPAWN_GRANTS] = {};
#ifdef KICKOS_CHIP_PIN_COUNT
        // Each pin's holder, by kos_pin_t: its task's pool slot plus one, 0 for none.
        uint8_t pin_owner[KICKOS_CHIP_PIN_COUNT] = {};
#endif
#if not KICKOS_PRESYNC
        // A create's parameter copies, under the same rule as window_stage. The presync record
        // holds them where there is one.
        CreateStage create_stage;
#endif
#if KICKOS_MEMORY_ENFORCED and KICKOS_HAVE_MPU and not KICKOS_HAVE_ASPACE
        // A spawn's region set, under the same rule as window_stage.
        MpuSet spawn_regions;
#endif
#if KICKOS_PRESYNC
        // Per thread slot (aspace.h, presync_begin), and how many are live. Under IrqLock, but
        // for the owner's own reads and its staged run's bytes outside it.
        PoolSpan<PresyncRecord> presync() const
        {
            return pool_span(kickos_kernel_pools.presync, kickos_kernel_pools.thread_slots);
        }
        uint32_t presync_live = 0;
#endif
        // Thread pool (see ThreadPool in thread.h): the TCBs + their kernel stacks,
        // intrinsic liveness (a slot is free iff state==EXITED), generation bumped at
        // reclaim (ABA). All allocation goes through thread_create_call().
        ThreadPool threads;
        // Memory-domain pool (see domain.h): shared region sets threads reference.
        // domains()[0] = kernel domain, domains()[1] = default-user (both immortal);
        // the rest are refcounted mem_base domains. All access via domain_*().
        PoolSpan<Domain> domains() const
        {
            return pool_span(kickos_kernel_pools.domains, kickos_kernel_pools.domain_count);
        }
        // The domain pool's free list, the slot freed last first (domain.cc).
        HeadList domain_free;
        // Task pool (see task.h): the groups that hold those domains. A slot is free iff its
        // refcount is 0, it has no creator and no member still sweeps under it. All access via
        // task_*().
        PoolSpan<Task> tasks() const
        {
            return pool_span(kickos_kernel_pools.tasks, kickos_kernel_pools.task_count);
        }
        // The task pool's free list, the slot freed last first, the epoch the last holdings
        // derivation marked with (cap.cc), and how many of its slots were ever claimed.
        HeadList task_free;
        uint16_t hold_epoch = 0;
        uint8_t task_fresh = 0;
        // A task is owed a recompute of what the watches on its death lend its threads
        // (task_watch_lend_owe), in the padding after task_fresh.
        bool watch_lend_owed = false;
#if KICKOS_HAVE_ASPACE
        // Frame-run pool and its object-side refcount, same shape as the pools above.
        SlotPool<FrameRun, PoolStore<FrameRun, &KernelPools::frame_runs, BudgetKind::FRAME_RUNS>> frame_runs;
#endif

        // --- interrupt dispatch + IRQ-as-event bindings (irq.cc) ---
        IrqEntry irq_table[KICKOS_MAX_IRQ]; // line -> handler; ISR reads by index
        // Tier-1 bindings and their object-side refcount, same shape as the pools above.
        // Pooled, not bump-allocated, so a dead driver's line and slot come back:
        // irq_ref_drop detaches before it frees.
        SlotPool<IrqBinding, PoolStore<IrqBinding, &KernelPools::irq_bindings, BudgetKind::IRQ_BINDINGS>>
            irq_bindings;
        // The binding claimed for the kernel console's own line and not yet given it
        // (irq_declared_seat), or null. One at most: its line is refused to every other claim.
        IrqBinding* irq_unseated = nullptr;
        // IRQs on a line with no driver (masked), per core: the ISR that counts takes no lock.
        uint32_t irq_spurious_count[KICKOS_KERNEL_CORES] = {};

        // --- notification objects (notify.cc) ---
        // The object a driver waits on, and the object an IRQ binding signals. Same shape as
        // the pools above; the refcount counts every capability naming a slot, the bind, and
        // each attached IRQ binding.
        SlotPool<Notification, PoolStore<Notification, &KernelPools::notifies, BudgetKind::NOTIFICATIONS>>
            notifies;

#if KICKOS_KERNEL_CORES > 1
        // --- the per-pair rings (sched.cc) ---
        // sched_ring(p, c): the ring core p writes toward core c, one pool slot index per entry,
        // in the pools' storage. Staged under the kernel lock, published by p at the end of its
        // span and drained by c alone. The diagonal is never written.
        SchedOut sched_out[KICKOS_KERNEL_CORES] = {};
        SchedIn sched_in[KICKOS_KERNEL_CORES] = {};
        uint16_t* sched_ring(uint32_t from, uint32_t to) const
        {
            return pool_local(kickos_kernel_pools.sched_rings)
                   + (from * KICKOS_KERNEL_CORES + to) * kickos_kernel_pools.sched_ring_depth;
        }
        // A ring's depth, a power of two, less one.
        uint32_t sched_ring_mask() const
        {
            return kickos_kernel_pools.sched_ring_depth - 1u;
        }
#endif
    };

    // `task_holds` costs nothing only while it occupies the two bytes of padding that a
    // 32-bit target leaves before `sleepqs`; this pins that adjacency. 32-bit only: a 64-bit
    // host aligns `sleepqs` to 8, so six bytes follow `task_holds` there.
    static_assert(sizeof(void*) != 4
                      or offsetof(Kernel, sleepqs)
                             == offsetof(Kernel, task_holds) + sizeof(Kernel::task_holds),
                  "task_holds no longer abuts sleepqs on a 32-bit target, so the free-padding "
                  "claim needs re-measuring: microbit's arena base moves with Kernel's size");

    namespace detail
    {
        extern InstanceLocal<Kernel> g_instance;
    }

    // The single access seam for instance-scoped state.
    inline Kernel& kernel()
    {
        return detail::g_instance.get();
    }

#if KICKOS_KERNEL_CORES > 1
    void sched_flush_owed(uint32_t me);

    // Asks each core in `cores` for a dispatch where the caller's lock span ends. Never the
    // caller's own bit: the flush hands the mask to klock_resched_ask, which strips it.
    inline void sched_ask_at_span_end(uint32_t cores)
    {
        SchedOut& out = kernel().sched_out[kickos_kernel_core()];
        out.raise = out.raise | cores;
    }

    // Publishes what core `me` staged toward each peer, then asks each peer that gained an entry
    // and each holder it drop-asked. Called where `me`'s lock span ends, and never while a switch
    // it booked still has the outgoing frame live: a target could then link a thread whose
    // registers are.
    // Returns whether it published anything.
    inline __attribute__((always_inline)) bool sched_flush(uint32_t me)
    {
        if (kernel().sched_out[me].raise == 0)
        {
            return false;
        }
        sched_flush_owed(me);
        return true;
    }
#else
    inline void sched_ask_at_span_end(uint32_t)
    {
    }
#endif
}

#endif
