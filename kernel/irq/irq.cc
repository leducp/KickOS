// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include <kickos/irq_route.h>
#include <kickos/irq.h>
#include <kickos/instance.h>
#include <kickos/config.h>
#include <kickos/sync.h>
#include <kickos/irqlock.h>
#include <kickos/klock.h>
#include <kickos/cap.h>
#include <kickos/task.h>
#include <kickos/chip_limits.h> // KICKOS_MAX_IRQ
#include <kickos/thread.h> // Thread::affinity, what the claim and the wait admit
#include <kickos/kernel.h> // KICKOS_ASSERT
#include <kickos/debug.h>  // KICKOS_DEBUG_ASSERT
#include <kickos/arch/arch.h>
#include <kickos/ktrace.h>
#include <kickos/time.h>

#include <kickos/sys/abi.h>   // KOS_IRQ_LEVEL claim flag
#include <kickos/sys/errno.h>

#if KICKOS_KERNEL_CORES > 1
#include <kickos/sys/atomic.h>

#include <stddef.h>
#include <stdint.h>

#include <atomic> // atomic_thread_fence
#endif

namespace kickos
{
    namespace
    {
#if KICKOS_KERNEL_CORES > 1
        // Names no record: the line's own null-object default stands in (kickos/irq.h).
        constexpr uint32_t IRQ_PUB_NONE = 0u;

        // One record per line plus the reserved index 0, so every line can be bound at once.
        constexpr int IRQ_PUB_SLOTS = KICKOS_MAX_IRQ + 1;

        // Set beside the record index while that record retires. Both halves are load-bearing:
        // it fails irq_published's range test, so a dispatch entered on the line runs the
        // null-object default, and it is not IRQ_PUB_NONE, so the line is not claimable until
        // pub_reclaim clears it.
        constexpr uint32_t IRQ_PUB_RETIRING = 0x80000000u;
        static_assert(IRQ_PUB_RETIRING > static_cast<uint32_t>(IRQ_PUB_SLOTS),
                      "a retiring mark inside the record range would dispatch a retired pair");
        // -1 terminates every chain, so an index must survive the link array's narrowing.
        static_assert(IRQ_PUB_SLOTS - 1 <= INT16_MAX,
                      "a record index the link array cannot hold would truncate a chain");

        // Immutable from its publication to its reclamation.
        IrqDispatch g_pub[IRQ_PUB_SLOTS];
        // What a record whose grace period gates no binding slot names. A handle, so compare
        // against it and never test the sign (slotpool.h).
        constexpr int PUB_BINDING_NONE = -1;

        // The binding slot this record's grace period ALSO gates, or PUB_BINDING_NONE.
        int g_pub_binding[IRQ_PUB_SLOTS];
        // The line naming this record, or -1. Reclaiming the record is what frees that line.
        int g_pub_line[IRQ_PUB_SLOTS];
        // The next record on whichever chain this one is on, or -1 for the last. A record is
        // on at most one chain, and a live record is on none of them: that is what makes a
        // free pop safe. Slot 0 is on none of them.
        int16_t g_pub_link[IRQ_PUB_SLOTS];
        int16_t g_free_head = -1;
        int16_t g_pending_head = -1;
        int16_t g_draining_head = -1;

        // A53 cache line, so no two cores write one.
        constexpr size_t IRQ_EPOCH_CACHE_LINE = 64u;

        struct alignas(IRQ_EPOCH_CACHE_LINE) EpochRow
        {
            // Odd exactly while that core is inside kickos_isr_irq. Written by the owning core
            // alone, read by every core.
            Atomic<uint32_t, Order::ACQUIRE | Order::RELEASE> epoch{0u};
            // Dispatch nesting depth, touched by the owning core alone. The epoch turns over
            // on this field's zero crossings ONLY.
            uint32_t depth = 0;
            // An open retirement batch waits out this core's dispatch: its exit raises the pass
            // that reclaims the batch. The owning core's alone, written by a pass nested in its
            // dispatch.
            Atomic<bool, Order::RELAXED> exit_raise{false};
        };

        EpochRow g_epoch_row[KICKOS_KERNEL_CORES];

        // Each core's epoch as sampled when the draining batch was closed.
        uint32_t g_drain_epoch[KICKOS_KERNEL_CORES] = {};
        bool g_drain_open = false;
        // The cores the draining batch has asked for a pass: each once.
        uint32_t g_drain_asked = 0;
        // A reclamation ran since the last pass took it: its INSTANCE watches are owed a look
        // (irq_retire_serve).
        bool g_reclaimed = false;

        // Store-load ordering, which acquire and release do not give: a core unpublishing a
        // record then sampling an epoch, against a core raising its epoch then reading a
        // publication, must not both read the value from before the other's store.
        void epoch_fence()
        {
            std::atomic_thread_fence(std::memory_order_seq_cst);
        }
#endif

        IrqBinding* binding_of_cap(Thread* c, uint32_t cap_handle, uint8_t need, int* err)
        {
            return static_cast<IrqBinding*>(
                cap_resolve_e(c, cap_handle, CapType::CAP_IRQ, need, err));
        }

#if KICKOS_KERNEL_CORES > 1
        // A thread handling a line does not migrate: its own mask must be exactly the claim
        // core, not merely contain it. Refused, never clamped, and the mask is not written.
        // Caller holds the IrqLock the admitted operation runs under: a task-mate may re-mask
        // the caller the moment it drops.
        //
        // This reads the claim, not the arch seam: arch_irq_line_core answers which core may
        // touch a line's gating state, which is global on armv8a and says nothing there about
        // where the line is delivered.
        int admit_claim_core(Thread const* c, IrqBinding const* b)
        {
            if (c->affinity != (1u << b->claim_core))
            {
                return -KOS_EPERM;
            }
            return 0;
        }
#endif

        // The first arm discards the latch whatever the trigger: a raise latched before the
        // line had an owner would phantom-wake the first wait. After that only LEVEL keeps
        // discarding; clearing for EDGE would drop the coalesced raises this path exists to
        // redeliver, so an EDGE driver with a known-stale latch calls irq_discard.
        [[gnu::hot]]
        void rearm_locked(IrqBinding* b, Held held)
        {
            if (not b->needs_rearm)
            {
                return;
            }
            if (b->notify == nullptr)
            {
                // A line that signals nothing must stay masked: unmasking it would open a
                // source whose raise has nowhere to land, which is a lost interrupt rather
                // than a deferred one. irq_ack refuses ahead of this; the ISR's own null test
                // is what makes that refusal total.
                return;
            }
            b->needs_rearm = false;
            if (not b->armed_once)
            {
                if (irq_line_of_pin(b->line))
                {
                    irq_pin_rearm(b);
                    return;
                }
                b->armed_once = true;
                irq_line_op(b->line, LineOp::CLEAR, held);
            }
            else if (b->trigger == IRQ_LEVEL)
            {
                irq_line_op(b->line, LineOp::CLEAR, held);
            }
            irq_line_op(b->line, LineOp::UNMASK, held);
        }

        // ISR context. `arg` is the pre-bound binding, not a line number. The matching unmask
        // is rearm_locked, on the next wait or ack. It reads the binding's own copy of the
        // object pointer and the badge, seated at attach: this path resolves no capability and
        // walks no pool.
        [[gnu::hot]]
        void irq_event_isr(void* arg)
        {
            IrqBinding* b = static_cast<IrqBinding*>(arg);
#if KICKOS_KERNEL_CORES > 1
            // Every raise of a claimed line lands on its claim core (arch_irq_route), so one
            // taken elsewhere was held by that core from before this claim: an earlier owner's
            // raise, which must neither wake this owner nor mask its line.
            if (kickos_kernel_core() != static_cast<uint32_t>(b->claim_core))
            {
                return;
            }
#endif
            irq_line_op_local(b->line, LineOp::MASK);
            if (b->notify == nullptr)
            {
                return;
            }
            // Ahead of the raise, which publishes it to the take.
            b->fired = true;
            (void)notify_raise(b->notify, 1u << b->badge);
        }

        // Null-object default bound to every line with no driver. An unhandled enabled line
        // must be masked or it re-asserts forever. ISR context: mask and count, no I/O.
        // `arg` encodes the line (seeded by irq_init/irq_detach).
        void irq_default_handler(void* arg)
        {
            int line = static_cast<int>(reinterpret_cast<intptr_t>(arg));
            irq_line_op_local(line, LineOp::MASK);
            kernel().irq_spurious_count[kickos_kernel_core()]++;
        }

        void set_default(int irq)
        {
#if KICKOS_KERNEL_CORES > 1
            kernel().irq_table[irq].pub = IRQ_PUB_NONE;
#else
            kernel().irq_table[irq].handler = irq_default_handler;
            kernel().irq_table[irq].arg =
                reinterpret_cast<void*>(static_cast<intptr_t>(irq));
#endif
        }

#if KICKOS_KERNEL_CORES > 1
        // Moves every pending record into the draining batch and samples the epoch each of
        // them must outlive. Only ever called with that batch empty.
        void pub_batch_close()
        {
            KICKOS_DEBUG_ASSERT(g_draining_head < 0);
            if (g_pending_head < 0)
            {
                return;
            }
            g_draining_head = g_pending_head;
            g_pending_head = -1;
            epoch_fence();
            for (uint32_t core = 0; core < KICKOS_KERNEL_CORES; core++)
            {
                g_drain_epoch[core] = g_epoch_row[core].epoch.load();
            }
            g_drain_open = true;
            g_drain_asked = 0;
        }

        // Whether every core inside the dispatch entry when the batch closed has left it. An
        // even sample is already out: waiting for it to change would hang the reclamation on a
        // core that takes no further interrupt.
        bool pub_batch_elapsed()
        {
            for (uint32_t core = 0; core < KICKOS_KERNEL_CORES; core++)
            {
                if ((g_drain_epoch[core] & 1u) == 0u)
                {
                    continue;
                }
                if (g_epoch_row[core].epoch.load() == g_drain_epoch[core])
                {
                    return false;
                }
            }
            return true;
        }

        // Whether core `core`'s dispatch, entered before the draining batch closed, is still the
        // one it is in.
        bool holds_grace(uint32_t core)
        {
            return g_drain_open and (g_drain_epoch[core] & 1u) != 0u
                   and g_epoch_row[core].epoch.load() == g_drain_epoch[core];
        }

        // The open batch completes on its own: each core still inside the dispatch it waits out
        // is asked for a pass, once per batch, and this core's own owes its dispatch exit one. An
        // asked core's pass either finds it out or owes its own exit a pass, so the last holder to
        // leave reclaims. Where none holds it any more, the holder having left since the batch was
        // sampled, this core's next pass reclaims it.
        void pub_batch_ask()
        {
            uint32_t const me = kickos_kernel_core();
            uint32_t cores = 0;
            for (uint32_t core = 0; core < KICKOS_KERNEL_CORES; core++)
            {
                if (holds_grace(core))
                {
                    cores = cores | (1u << core);
                }
            }
            if ((cores & (1u << me)) != 0u)
            {
                g_epoch_row[me].exit_raise = true;
                cores = cores & ~(1u << me);
            }
            else if (cores == 0u)
            {
                klock_resched_self();
            }
            cores = cores & ~g_drain_asked;
            if (cores != 0u)
            {
                g_drain_asked = g_drain_asked | cores;
                klock_resched_ask(cores);
            }
        }

        // Binding slot `idx`, released, is paid for by `payer`'s record until its reclamation.
        void retire_pay(int idx, Task const* payer)
        {
            HeadList* const retiring = task_irq_retiring(payer);
            if (retiring == nullptr)
            {
                return;
            }
            Kernel& k = kernel();
            IrqBinding* const b = k.irq_bindings.slot(idx);
            b->payer = static_cast<uint8_t>(payer - k.tasks().begin() + 1);
            retiring->push(&b->retiring);
        }

        // Binding slot `idx` leaves its payer's list. O(1).
        void retire_unpay(int idx)
        {
            Kernel& k = kernel();
            IrqBinding* const b = k.irq_bindings.slot(idx);
            if (b->payer == 0)
            {
                return;
            }
            Task* const payer = &k.tasks()[b->payer - 1];
            task_irq_retiring(payer)->unlink(&b->retiring);
            b->payer = 0;
            task_irq_retired(payer);
        }

        void pub_reclaim(int slot)
        {
            if (g_pub_line[slot] >= 0)
            {
                kernel().irq_table[g_pub_line[slot]].pub = IRQ_PUB_NONE;
            }
            g_pub_line[slot] = -1;
            if (g_pub_binding[slot] != PUB_BINDING_NONE)
            {
                // No dispatch can still hold this slot's address, so the object pointer the
                // ISR read out of it is now unreachable and the reference may go.
                int const bidx = kernel().irq_bindings.live_index(g_pub_binding[slot]);
                if (bidx >= 0)
                {
                    retire_unpay(bidx);
                    irq_detach_notify(bidx);
                }
                kernel().irq_bindings.free(g_pub_binding[slot]);
            }
            g_pub_binding[slot] = PUB_BINDING_NONE;
            g_pub[slot].handler = nullptr;
            g_pub[slot].arg = nullptr;
            g_pub_link[slot] = g_free_head;
            g_free_head = static_cast<int16_t>(slot);
        }

        // Reclaims whatever a past retirement is owed and opens a batch for the rest; a record
        // whose grace period has not elapsed is left to a later call, which the cores holding it
        // are asked for. Two passes: the first clears the batch a past call left open, the second
        // covers what this call retired. Raises nothing itself: a reclamation leaves its watches
        // to this core's next pass, which may switch where this caller may not.
        void pub_drain()
        {
            for (int pass = 0; pass < 2; pass++)
            {
                if (not g_drain_open)
                {
                    pub_batch_close();
                }
                if (not g_drain_open)
                {
                    return;
                }
                if (not pub_batch_elapsed())
                {
                    pub_batch_ask();
                    return;
                }
                int i = g_draining_head;
                g_draining_head = -1;
                while (i >= 0)
                {
                    // Read before the reclamation, which rethreads this record onto the free
                    // chain and so overwrites its link.
                    int const next = g_pub_link[i];
                    pub_reclaim(i);
                    i = next;
                }
                g_drain_open = false;
                if (not g_reclaimed)
                {
                    g_reclaimed = true;
                    klock_resched_self();
                }
            }
        }

        // The line keeps naming its record, marked retiring, until pub_reclaim frees it: a
        // claim of the line is refused until then, so no rebind can arm it under a dispatch
        // that has already read the record. That grace period also gates binding slot
        // `binding_handle`, or nothing when it is PUB_BINDING_NONE.
        void line_release(int line, int binding_handle, Held held)
        {
            uint32_t const word = kernel().irq_table[line].pub.load();
            uint32_t const slot = word & ~IRQ_PUB_RETIRING;
            if (slot == IRQ_PUB_NONE or slot >= static_cast<uint32_t>(IRQ_PUB_SLOTS))
            {
                kernel().irq_table[line].pub = IRQ_PUB_NONE;
            }
            else
            {
                if (binding_handle != PUB_BINDING_NONE)
                {
                    // Monotone: the record owes this slot until its reclamation, so a second
                    // release of the same line cannot drop it.
                    g_pub_binding[slot] = binding_handle;
                }
                if ((word & IRQ_PUB_RETIRING) == 0u)
                {
                    g_pub_link[slot] = g_pending_head;
                    g_pending_head = static_cast<int16_t>(slot);
                    // BEFORE the epoch sample pub_drain takes: a dispatch that still reads a
                    // live record must be one whose core that sample sees inside the entry.
                    kernel().irq_table[line].pub = slot | IRQ_PUB_RETIRING;
                }
            }
            irq_line_op(line, LineOp::MASK, held);
            pub_drain();
        }

        // Holds a free record for a caller that has not built what it will publish yet, so the
        // publication itself cannot fail; -1 when every record is spoken for. A reserved record
        // is named by no line, so unreserving it is not a reclamation and needs no grace period.
        int pub_reserve()
        {
            int const i = g_free_head;
            if (i < 0)
            {
                return -1;
            }
            g_free_head = g_pub_link[i];
            g_pub_link[i] = -1;
            g_pub_binding[i] = PUB_BINDING_NONE;
            g_pub_line[i] = -1;
            return i;
        }

        void pub_unreserve(int slot)
        {
            g_pub_link[slot] = g_free_head;
            g_free_head = static_cast<int16_t>(slot);
        }

        // Seats the pair in a reserved record and names it from `line`; the fields must be seated
        // before the release store that publishes them.
        void pub_commit(int slot, int line, IrqHandler handler, void* arg)
        {
            g_pub[slot].handler = handler;
            g_pub[slot].arg = arg;
            g_pub_line[slot] = line;
            kernel().irq_table[line].pub = static_cast<uint32_t>(slot);
        }

        // Every record free and no batch open. Pre-start only.
        void pub_reset()
        {
            for (int i = 0; i < IRQ_PUB_SLOTS; i++)
            {
                g_pub[i].handler = nullptr;
                g_pub[i].arg = nullptr;
                g_pub_binding[i] = PUB_BINDING_NONE;
                g_pub_line[i] = -1;
                g_pub_link[i] = -1;
            }
            // Lowest index first, and slot 0 stays off every chain.
            g_free_head = -1;
            for (int i = IRQ_PUB_SLOTS - 1; i >= 1; i--)
            {
                g_pub_link[i] = g_free_head;
                g_free_head = static_cast<int16_t>(i);
            }
            g_pending_head = -1;
            g_draining_head = -1;
            g_drain_open = false;
            g_drain_asked = 0;
            g_reclaimed = false;
        }
#endif

        bool line_unbound(int line)
        {
#if KICKOS_KERNEL_CORES > 1
            return kernel().irq_table[line].pub.load() == IRQ_PUB_NONE;
#else
            return kernel().irq_table[line].handler == irq_default_handler;
#endif
        }

        // False only above one kernel core.
        bool line_bind(int line, IrqHandler handler, void* arg)
        {
#if KICKOS_KERNEL_CORES > 1
            int const slot = pub_reserve();
            if (slot < 0)
            {
                return false;
            }
            pub_commit(slot, line, handler, arg);
#else
            kernel().irq_table[line].handler = handler;
            kernel().irq_table[line].arg = arg;
#endif
            return true;
        }
    }

#if KICKOS_KERNEL_CORES > 1
    IrqDispatch irq_published(int line)
    {
        uint32_t const slot = kernel().irq_table[line].pub.load();
        if (slot == IRQ_PUB_NONE or slot >= static_cast<uint32_t>(IRQ_PUB_SLOTS))
        {
            IrqDispatch d;
            d.handler = irq_default_handler;
            d.arg = reinterpret_cast<void*>(static_cast<intptr_t>(line));
            return d;
        }
        return g_pub[slot];
    }
#endif

    // Must run before any irq_attach/irq_claim, pre-start: after it no slot is null.
    void irq_init()
    {
        IrqLock lock;
        for (uint32_t& count : kernel().irq_spurious_count)
        {
            count = 0;
        }
#if KICKOS_KERNEL_CORES > 1
        pub_reset();
#endif
        for (int i = 0; i < KICKOS_MAX_IRQ; i++)
        {
            set_default(i);
        }
    }

    uint32_t irq_spurious_count()
    {
        uint32_t sum = 0;
        for (uint32_t const count : kernel().irq_spurious_count)
        {
            sum += count;
        }
        return sum;
    }

    int irq_line_admit(int line)
    {
        if (line < 0 or line >= KICKOS_MAX_IRQ)
        {
            return -KOS_EINVAL;
        }
        // The kernel takes this line ahead of kickos_isr_irq, so a binding here would drive
        // nothing and its detach would mask the line the kernel needs. No holder could ever
        // free it, so this is a permanent EPERM and not an EBUSY.
        if (irq_line_kernel_owned(line))
        {
            return -KOS_EPERM;
        }
        return 0;
    }

    int irq_claim_line_admit(int line)
    {
        if (irq_line_of_pin(line))
        {
            return irq_pin_line_admit(line);
        }
        return irq_line_admit(line);
    }

#ifdef KICKOS_PIN_INTERRUPTS
    bool irq_shared_admit(int line, IrqHandler handler)
    {
#if KICKOS_KERNEL_CORES > 1
        return line_unbound(line) or irq_published(line).handler == handler;
#else
        return line_unbound(line) or kernel().irq_table[line].handler == handler;
#endif
    }

    void irq_shared_attach(int line, IrqHandler handler, void* arg, uint32_t core, Held held)
    {
        if (not line_unbound(line))
        {
            return;
        }
        arch_irq_route(line, core);
        // An unbound line leaves a record free for it (IRQ_PUB_SLOTS).
        bool const bound = line_bind(line, handler, arg);
        KICKOS_ASSERT(bound);
        irq_line_op(line, LineOp::CLEAR, held);
        irq_line_op(line, LineOp::UNMASK, held);
    }
#endif

    bool irq_attach(int irq, IrqHandler handler, void* arg)
    {
        if (irq_line_admit(irq) != 0)
        {
            return false;
        }
        IrqLock lock;
#if KICKOS_KERNEL_CORES > 1
        pub_drain();
#endif
        if (not line_unbound(irq))
        {
            return false;
        }
        return line_bind(irq, handler, arg);
    }

    void irq_detach(int irq)
    {
        if (irq < 0 or irq >= KICKOS_MAX_IRQ)
        {
            return;
        }
        IrqLock lock;
#if KICKOS_KERNEL_CORES > 1
        line_release(irq, PUB_BINDING_NONE, lock); // back to the null-object
#else
        set_default(irq); // the null-object, not a null slot
        irq_line_op(irq, LineOp::MASK, lock);
#endif
    }

    namespace
    {
        int claim_shape(int line, unsigned int flags)
        {
            if ((flags & ~static_cast<unsigned int>(KOS_IRQ_LEVEL)) != 0)
            {
                return -KOS_EINVAL;
            }
            // A pin's trigger is kos_pin_trigger_set's to say.
            if (flags != 0 and irq_line_of_pin(line))
            {
                return -KOS_EINVAL;
            }
            return irq_claim_line_admit(line);
        }

        // What a claim of `line` for task `t` asks past its shape before it spends anything.
        // `freed`: the line is bound only to the kernel console's own handler, which the
        // caller's publish detaches.
        int claim_admit(int line, Task const* t, bool freed)
        {
#if KICKOS_KERNEL_CORES > 1
            // Before the budget: a retirement whose grace period has elapsed returns its slot
            // and its payer's charge.
            pub_drain();
#endif
            // Before the binding pool and before the publication record: a task at its budget is
            // refused without spending either. A null `t` is a declaration's create, whose lines
            // its own budget admits.
            if (t != nullptr and not task_admit(t, BudgetKind::IRQ_BINDINGS, 1))
            {
                return -KOS_EAGAIN; // this task holds its budget of bindings already
            }
            if (irq_line_of_pin(line))
            {
                return irq_pin_claim_admit(line);
            }
            // Promised to a binding that still waits for it, whatever the line is bound to now.
            IrqBinding const* const waits = kernel().irq_unseated;
            if (waits != nullptr and waits->line == line)
            {
                return -KOS_EBUSY;
            }
            if (freed)
            {
                return 0;
            }
#if KICKOS_KERNEL_CORES > 1
            if ((kernel().irq_table[line].pub.load() & IRQ_PUB_RETIRING) != 0)
            {
                return -KOS_EAGAIN; // released, but a dispatch on another core may still hold it
            }
#endif
            // This is also what keeps the console line unclaimable until the kernel's own
            // console_tx_deinit has detached it.
            if (not line_unbound(line))
            {
                return -KOS_EBUSY;
            }
            return 0;
        }

        // The admitted claim, its capability installed in `holder` at `slot`, or at the head
        // free slot for a negative one, and the line routed to `core`. With `freed`, the line
        // is left for irq_declared_seat.
        int claim_commit(Thread* holder, int line, unsigned int flags, uint32_t core, int slot,
                         bool freed, uint32_t* out_cap, IrqBinding** out, Held held)
        {
            Kernel& k = kernel();
#if KICKOS_KERNEL_CORES > 1
            // BEFORE the binding and the capability: the publication below must not be able to
            // fail, or a refused claim would have to hand the binding back through the release
            // path, which reads the line to find the record that owes it and would find none.
            int const pub = pub_reserve();
            if (pub < 0)
            {
                return -KOS_ENOMEM;
            }
#endif
            int const i = k.irq_bindings.alloc(holder->task);
            IrqBinding* b = k.irq_bindings.at(i); // total over alloc()'s refusals, below
            if (b == nullptr)
            {
#if KICKOS_KERNEL_CORES > 1
                pub_unreserve(pub);
#endif
                if (i == SLOT_OVER_BUDGET)
                {
                    return -KOS_EAGAIN;
                }
                return -KOS_ENOMEM;
            }
            b->notify = nullptr;
            b->next_signaller = NOTIFY_SIGNALLER_NONE;
            b->badge = 0;
            b->line = line;
            // The first wait over the line's bit arms it: a claim leaves it masked, so there is
            // no window in which the line is armed and unowned. A binding without its line has
            // nothing to arm: a wait over its bit must not reach the line's present owner.
            b->needs_rearm = not freed;
            b->armed_once = false;
            b->fired = false;
            b->trigger = IRQ_EDGE;
            if ((flags & static_cast<unsigned int>(KOS_IRQ_LEVEL)) != 0)
            {
                b->trigger = IRQ_LEVEL;
            }
#if KICKOS_KERNEL_CORES > 1
            b->claim_core = static_cast<uint8_t>(core);
#endif
            k.irq_bindings.refs()[i] = 1; // the holder's cap is the first reference
            int const obj = k.irq_bindings.handle_for(i);
            // Install BEFORE attaching: a failure path must never leave a line bound to a slot
            // that is about to be freed.
            uint8_t const rights = CAP_WAIT | CAP_SIGNAL | CAP_TRANSFER;
            uint32_t cap = KCAP_INVALID;
            int rc = 0;
            if (slot < 0)
            {
                rc = cap_install(holder, obj, CapType::CAP_IRQ, rights, &cap);
            }
            else if (cap_slot_vacant(holder, slot))
            {
                (void)cap_install_at(holder, slot, obj, CapType::CAP_IRQ, rights, KCAP_BADGE_NONE);
            }
            else
            {
                rc = -KOS_EINVAL;
            }
            if (rc != 0)
            {
                k.irq_bindings.refs()[i] = 0;
                k.irq_bindings.free(obj);
#if KICKOS_KERNEL_CORES > 1
                pub_unreserve(pub);
#endif
                return rc;
            }
            *out_cap = cap;
            *out = b;
            if (freed)
            {
                k.irq_unseated = b;
#if KICKOS_KERNEL_CORES > 1
                pub_unreserve(pub);
#endif
                return 0;
            }
            if (irq_line_of_pin(line))
            {
#if KICKOS_KERNEL_CORES > 1
                pub_unreserve(pub);
#endif
                irq_pin_seat(b, i, core, held);
                return 0;
            }
            // After the last exit that can fail: a refused claim must not leave the line routed
            // to a core that owns nothing. The line is masked until the first wait arms it, so
            // the route is programmed while nothing can be delivered against it.
            arch_irq_route(line, core);
            // The ISR is handed the binding's ADDRESS, stable for the slot's life.
#if KICKOS_KERNEL_CORES > 1
            pub_commit(pub, line, irq_event_isr, b);
#else
            line_bind(line, irq_event_isr, b);
#endif
            return 0;
        }

        // Chains `b` onto notification `n`, object `obj`, raising `bit`.
        int bind_chain(IrqBinding* b, Notification* n, int obj, uint8_t bit);
    }

    int irq_claim(Thread* c, int line, unsigned int flags, uint32_t* out_cap)
    {
        IrqLock lock;
        *out_cap = KCAP_INVALID;
        int const shape = claim_shape(line, flags);
        if (shape != 0)
        {
            return shape;
        }
#if KICKOS_KERNEL_CORES > 1
        // Pinned to the core it runs on, which is the core the line is routed to. EPERM and
        // not EINVAL: pinning the caller satisfies it.
        if (c->affinity != (1u << kickos_kernel_core()))
        {
            return -KOS_EPERM;
        }
#endif
        int rc = 0;
        if (irq_line_of_pin(line))
        {
            // Whoever may give a free pin to a new task claims its line for that task first.
            rc = irq_pin_holder_admit(line, c->task, cap_check_authority(c, AUTH_PINS));
        }
        if (rc == 0)
        {
            rc = claim_admit(line, c->task, false);
        }
        if (rc != 0)
        {
            return rc;
        }
        IrqBinding* b = nullptr;
        return claim_commit(c, line, flags, kickos_kernel_core(), -1, false, out_cap, &b, lock);
    }

    int irq_declared_admit(int line, unsigned int flags, Task const* t, bool freed)
    {
        int const shape = claim_shape(line, flags);
        if (shape != 0)
        {
            return shape;
        }
        return claim_admit(line, t, freed);
    }

    int irq_declared_claim(Thread* holder, int line, unsigned int flags, uint32_t core,
                           uint16_t slot, Notification* n, int notify_obj, uint8_t bit, bool freed,
                           Held held)
    {
        int rc = 0;
        if (irq_line_of_pin(line))
        {
            rc = irq_pin_holder_admit(line, holder->task, false);
        }
        if (rc == 0)
        {
            rc = claim_admit(line, holder->task, freed);
        }
        if (rc != 0)
        {
            return rc;
        }
        uint32_t cap = KCAP_INVALID;
        IrqBinding* b = nullptr;
        int const made = claim_commit(holder, line, flags, core, slot, freed, &cap, &b, held);
        if (made != 0)
        {
            return made;
        }
        // A refused bind leaves the claimed line with the holder, whose end releases it.
        return bind_chain(b, n, notify_obj, bit);
    }

    bool irq_declared_seat()
    {
        IrqLock lock;
        IrqBinding* const b = kernel().irq_unseated;
        if (b == nullptr)
        {
            return true;
        }
#if KICKOS_KERNEL_CORES > 1
        pub_drain();
        if (irq_line_retiring(b->line))
        {
            return false;
        }
        arch_irq_route(b->line, b->claim_core);
#else
        arch_irq_route(b->line, kickos_kernel_core());
#endif
        // A free line leaves a record free for it (IRQ_PUB_SLOTS).
        bool const bound = line_bind(b->line, irq_event_isr, b);
        KICKOS_ASSERT(bound);
        b->needs_rearm = true;
        kernel().irq_unseated = nullptr;
        return true;
    }

    namespace
    {
        // Valid links are in [1, the binding pool's count]; an invalid one returns null rather
        // than panic, keeping the interrupt-masked wait path safe. The null check also stops
        // GCC from adding an abort call on RX.
        [[gnu::hot]]
        IrqBinding* signaller_at(uint8_t ref)
        {
            if (ref == NOTIFY_SIGNALLER_NONE)
            {
                return nullptr;
            }
            return kernel().irq_bindings.at(notify_signaller_index(ref));
        }

        IrqBinding* signaller_first(Notification const* n)
        {
            return signaller_at(n->signallers);
        }

        IrqBinding* signaller_next(IrqBinding const* b)
        {
            return signaller_at(b->next_signaller);
        }
    }

    namespace
    {
        int bind_chain(IrqBinding* b, Notification* n, int obj, uint8_t bit)
        {
            int const idx = kernel().irq_bindings.index_of(b);
            if (idx < 0)
            {
                return -KOS_EBADF;
            }
#if KICKOS_KERNEL_CORES > 1
            // One notification, one delivery core: this is the only insertion into a chain, and a
            // binding's claim core is fixed for its life, so the head speaks for every signaller.
            IrqBinding const* const head = signaller_first(n);
            if (head != nullptr and head->claim_core != b->claim_core)
            {
                return -KOS_EPERM;
            }
#endif
            // Signallers may share a badge bit; rearming visits every matching line.
            // Check all tasks holding this IRQ before adding the notification to their holds.
            if (not task_object_admit_binding_notify(idx, obj))
            {
                return -KOS_EAGAIN;
            }
            // The binding retains the notification independently of its capabilities.
            if (not obj_ref_inc(CapType::CAP_NOTIFY, obj, 0))
            {
                return -KOS_EOVERFLOW;
            }
            b->badge = bit;
            b->notify = n;
            b->next_signaller = n->signallers;
            n->signallers = notify_signaller_ref(idx);
            return 0;
        }
    }

    IrqBinding* irq_watch_source(Thread* c, uint32_t irq_cap, int* err)
    {
        return binding_of_cap(c, irq_cap, CAP_WAIT, err);
    }

    bool irq_watch_bound(IrqBinding const* b)
    {
        return b->notify != nullptr;
    }

    int irq_watch_arm(IrqBinding* b, Notification* n, int notify_obj, uint8_t bit)
    {
        return bind_chain(b, n, notify_obj, bit);
    }

    [[gnu::hot]]
    void irq_signallers_rearm(Notification* n, uint32_t mask, Held held)
    {
        for (IrqBinding* b = signaller_first(n); b != nullptr; b = signaller_next(b))
        {
            if ((mask & (1u << b->badge)) != 0u)
            {
                rearm_locked(b, held);
            }
        }
    }

    [[gnu::hot]]
    void irq_signallers_owe_rearm(Notification* n, uint32_t taken)
    {
        for (IrqBinding* b = signaller_first(n); b != nullptr; b = signaller_next(b))
        {
            if ((taken & (1u << b->badge)) != 0u and b->fired)
            {
                b->fired = false;
                b->needs_rearm = true;
            }
        }
    }

    void irq_unchain_signaller(int index)
    {
        IrqBinding* const b = kernel().irq_bindings.at(index);
        if (b == nullptr or b->notify == nullptr)
        {
            return;
        }
        uint8_t const self = notify_signaller_ref(index);
        Notification* const n = b->notify;
        // The head is its own case because it lives in the object and not in a binding, which
        // is why this cannot be one pointer-to-link walk over the whole chain.
        if (n->signallers == self)
        {
            n->signallers = b->next_signaller;
        }
        else
        {
            for (IrqBinding* p = signaller_first(n); p != nullptr; p = signaller_next(p))
            {
                if (p->next_signaller == self)
                {
                    p->next_signaller = b->next_signaller;
                    break;
                }
            }
        }
        b->next_signaller = NOTIFY_SIGNALLER_NONE;
    }

    void irq_detach_notify(int index)
    {
        IrqBinding* const b = kernel().irq_bindings.at(index);
        if (b == nullptr or b->notify == nullptr)
        {
            return;
        }
        Notification* const n = b->notify;
        b->notify = nullptr;
        int const idx = kernel().notifies.index_of(n);
        if (idx >= 0)
        {
            notify_ref_drop(kernel().notifies.handle_for(idx));
        }
    }

#if KICKOS_KERNEL_CORES > 1
    int irq_admit_signallers(Thread const* c, Notification const* n)
    {
        IrqBinding const* const head = signaller_first(n);
        if (head == nullptr)
        {
            return 0;
        }
        return admit_claim_core(c, head);
    }
#endif

    int irq_ack(Thread* c, uint32_t cap_handle)
    {
        IrqLock lock;
        int err = 0;
        IrqBinding* b = binding_of_cap(c, cap_handle, CAP_WAIT, &err);
        if (b == nullptr)
        {
            return -err;
        }
#if KICKOS_KERNEL_CORES > 1
        int const prc = admit_claim_core(c, b);
        if (prc != 0)
        {
            return prc;
        }
#endif
        // A line that signals nothing must never be opened: the raise would land nowhere.
        if (b->notify == nullptr)
        {
            return -KOS_EINVAL;
        }
        // Optional and idempotent: a double ack, or an ack after auto-rearm, is a no-op.
        rearm_locked(b, lock);
        return 0;
    }

    int irq_discard(Thread* c, uint32_t cap_handle)
    {
        IrqLock lock;
        int err = 0;
        IrqBinding* b = binding_of_cap(c, cap_handle, CAP_WAIT, &err);
        if (b == nullptr)
        {
            return -err;
        }
#if KICKOS_KERNEL_CORES > 1
        int const prc = admit_claim_core(c, b);
        if (prc != 0)
        {
            return prc;
        }
#endif
        if (irq_line_of_pin(b->line))
        {
            irq_pin_discard(b);
            return 0;
        }
        // The controller only: needs_rearm and the mask state are both untouched, so a
        // discard can neither arm nor open a line. Discarding an armed line races the
        // device; the latch is only known stale between a wait return and its ack.
        irq_line_op(b->line, LineOp::CLEAR, lock);
        return 0;
    }

    int irq_raise(Thread* c, uint32_t cap_handle)
    {
        IrqLock lock;
        int err = 0;
        IrqBinding* const b = binding_of_cap(c, cap_handle, CAP_SIGNAL, &err);
        if (b == nullptr)
        {
            return -err;
        }
        if (irq_line_of_pin(b->line) or not irq_inject(b->line, lock))
        {
            return -KOS_ENOTSUP;
        }
        return 0;
    }

#if KICKOS_KERNEL_CORES > 1
    void irq_retire_drain()
    {
        pub_drain();
    }

    bool irq_line_retiring(int line)
    {
        return line >= 0 and line < KICKOS_MAX_IRQ
               and (kernel().irq_table[line].pub.load() & IRQ_PUB_RETIRING) != 0;
    }

    bool irq_retire_serve(Held)
    {
        if (g_drain_open or g_pending_head >= 0)
        {
            pub_drain();
        }
        bool const reclaimed = g_reclaimed;
        g_reclaimed = false;
        return reclaimed;
    }
#endif

    void irq_ref_drop(int obj_handle, [[maybe_unused]] Held held)
    {
        Kernel& k = kernel();
        int const idx = obj_ref_last(k.irq_bindings, k.irq_bindings.refs(), obj_handle);
        if (idx < 0)
        {
            return;
        }
        // A waiter is parked on the object, not on this line, and the object's own
        // reference count keeps it alive, so dropping the last capability naming this line
        // strands nobody even while a driver waits.
        //
        // Unchained here and released at the slot free below: a rearm must not reach a
        // line that is going away, but a dispatch on another core may already hold this
        // binding's object pointer and must find the object still there.
        irq_unchain_signaller(idx);
        if (k.irq_unseated == k.irq_bindings.slot(idx))
        {
            // No line ever named it: there is none to mask, and no dispatch can hold it.
            k.irq_unseated = nullptr;
            irq_detach_notify(idx);
            k.irq_bindings.free(obj_handle);
            return;
        }
        if (irq_line_of_pin(k.irq_bindings.slot(idx)->line))
        {
            // Its dispatch reads the binding under the lock this caller holds.
            irq_pin_release(k.irq_bindings.slot(idx));
            irq_detach_notify(idx);
            k.irq_bindings.free(obj_handle);
            return;
        }
        // Read before the release, which may return the slot to the pool.
        int const line = k.irq_bindings.slot(idx)->line;
#if KICKOS_KERNEL_CORES > 1
        // The slot returns with the record's grace period: a dispatch still reading that
        // record is one still holding this slot's address as its pre-bound argument. Until
        // then the task that last held it pays for it.
        retire_pay(idx, cap_drop_payer());
        line_release(line, obj_handle, held);
#else
        // Detach before free: irq_event_isr holds this binding's address as its
        // pre-bound arg, so the slot must leave the dispatch table before it returns
        // to the pool. The detach also masks the line and restores the null-object,
        // which is what lets a later irq_claim of the same line pass its EBUSY test.
        irq_detach(line);
        irq_detach_notify(idx);
        k.irq_bindings.free(obj_handle);
#endif
        // After the mask: the mask must reach the core the route still names, and the seam
        // requires the line masked across the call.
        arch_irq_route(line, KICKOS_IRQ_ROUTE_NONE);
    }
}

// ISR context. `irq` is the device line that fired.
extern "C" [[gnu::hot]] void kickos_isr_irq(int irq)
{
    if (irq < 0 or irq >= KICKOS_MAX_IRQ)
    {
        return;
    }
#if KICKOS_KERNEL_CORES > 1
    // Odd from before the entry is read to after the handler returns; a retirement on another
    // core reads this to tell that this core has left the entry.
    uint32_t const me = kickos_kernel_core();
    ::kickos::EpochRow& row = ::kickos::g_epoch_row[me];
    if (row.depth == 0)
    {
        row.epoch = row.epoch.load() + 1u;
        ::kickos::epoch_fence();
    }
    row.depth = row.depth + 1u;
    // No null check: every publication is a valid callback (the null-object default).
    ::kickos::IrqDispatch const d = ::kickos::irq_published(irq);
    ::kickos::ktrace_irq_enter(static_cast<uint16_t>(irq));
    d.handler(d.arg);
    ::kickos::ktrace_irq_exit(static_cast<uint16_t>(irq));
    row.depth = row.depth - 1u;
    if (row.depth == 0)
    {
        row.epoch = row.epoch.load() + 1u;
        // A release store lets the compiler hoist the read above it, where a pass nested
        // between them sets the flag after it was read and finds the epoch still odd.
        std::atomic_signal_fence(std::memory_order_seq_cst);
        if (row.exit_raise.load())
        {
            row.exit_raise = false;
            ::kickos::IrqLock lock;
            ::kickos::klock_resched_self();
        }
    }
#else
    ::kickos::Kernel& k = ::kickos::kernel();
    // No null check: every slot is a valid callback (the null-object default).
    ::kickos::ktrace_irq_enter(static_cast<uint16_t>(irq));
    k.irq_table[irq].handler(k.irq_table[irq].arg);
    ::kickos::ktrace_irq_exit(static_cast<uint16_t>(irq));
#endif
    ::kickos::ktime_land_at_isr_exit();
}
