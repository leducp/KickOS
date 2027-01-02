// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The K-seam fixture's state and helpers; the contract is in kfixture.h.

#include "../common/seam_pools.h"

#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <map>
#include <memory>
#include <new> // Thread holds a kickos::Atomic, so a reset is a re-construction
#include <vector>

#include <kickos/cap.h>
#include <kickos/endpoint.h>
#include <kickos/image.h>
#include <kickos/instance.h>
#include <kickos/irq.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/list.h>
#include <kickos/notify.h>
#include <kickos/sched.h>
#include <kickos/sync.h>
#include <kickos/task_watch.h>
#include <kickos/time.h>
#include <kickos/watch.h>

#include <kickos/sys/abi.h>
#include <kickos/sys/errno.h>

#include "kfixture.h"

#if KICKOS_HAVE_ASPACE
// One image, empty, for a gate whose link states none (tests/unit/common/host_image.cmake states
// one over these): what a declaration's create prices its data copy from.
extern "C"
{
    __attribute__((weak)) uintptr_t __kickos_image_frames[6] = {};
}
__asm__(".weak __kickos_image_frames_end\n"
        ".set __kickos_image_frames_end, __kickos_image_frames + 48\n"
        ".weak __kickos_image_frames_anchor\n"
        ".set __kickos_image_frames_anchor, 0\n");
#endif

namespace kickos
{
    // The pairing lives beside the receive in syscall_ipc.cc, which only the IPC fixtures compile:
    // here no receive parks.
    __attribute__((weak)) Thread* endpoint_pair_waiting(Endpoint*, Held)
    {
        return nullptr;
    }

    namespace testfix
    {
        bool g_in_isr = false;
        uint32_t g_in_isr_unmasked = 0;
        uint64_t g_now_ns = 0;
        uint64_t g_seat_cost_ns = 0;
        uint32_t g_loads = 0;
        void const* g_loaded_stack = nullptr;
        uint32_t g_loaded_devices = 0;
        uint32_t g_timer_writes = 0;
        uint32_t g_irq_saves = 0;

        Domain g_domains[FIXTURE_DOMAIN_SLOTS] = {};
        uint16_t g_domain_refs[FIXTURE_DOMAIN_SLOTS] = {};
        bool g_domain_live[FIXTURE_DOMAIN_SLOTS] = {};

        int domain_index(Domain const* d)
        {
            for (int i = 0; i < FIXTURE_DOMAIN_SLOTS; i++)
            {
                if (&g_domains[i] == d)
                {
                    return i;
                }
            }
            return -1;
        }

        uint16_t domain_refs(Domain const* d)
        {
            int const i = domain_index(d);
            if (i < 0)
            {
                return 0;
            }
            return g_domain_refs[i];
        }

        uint32_t g_switches = 0;
        Thread* g_redirect_target = nullptr;
        void (*g_redirect_entry)(void* arg) = nullptr;
        uintptr_t g_redirect_stack_top = 0;
        uint32_t g_redirects = 0;
        char g_held[128] = {};
        uint32_t g_held_len = 0;
        uint32_t g_held_off = 0;
        uint32_t g_console_noted = 0;
        uint32_t g_room_wanted = 0;
        uint32_t g_console_reclaimed = 0;
        char const* g_fault_fmt[FAULT_FMT_MAX] = {};
        uint32_t g_fault_fmts = 0;
        bool g_console_window_held = false;
        Thread const* g_handed_over_by = nullptr;
        Task const* g_handover_task = nullptr;
        void (*g_domain_for_probe)() = nullptr;
        void (*g_periph_disable_probe)() = nullptr;
        bool g_console_window_served = false;
        uint32_t g_parked = 0;
        uintptr_t g_periph_disabled[PERIPH_RECORD_MAX] = {};
        uint32_t g_periph_disables = 0;
        uint32_t g_periph_disables_held = 0;
        int g_periph_disable_rc = 0;
        bool g_line_armed[KICKOS_MAX_IRQ] = {};
        int g_routed_armed = -1;
        uint32_t g_line_clears[KICKOS_MAX_IRQ] = {};

#if KICKOS_KERNEL_CORES > 1
        uint32_t g_core = 0;
        uint32_t g_parks_committed = 0;
        uint32_t g_parks_without_lock = 0;
        uint32_t g_exit_window_opened = 0;
        Thread* g_park_from = nullptr;
        ThreadState g_park_from_state = ThreadState::INACTIVE;
        uint32_t g_ipi_sends = 0;
        uint32_t g_ipi_send_mask = 0;
        uint32_t g_ipi_self_raises = 0;
#endif

        Fixture g_fx;

        namespace
        {
            constexpr int32_t TRACE_CAP = 512;
            char g_trace[TRACE_CAP] = {};
            int32_t g_trace_len = 0;

            jmp_buf g_park_jmp;
            bool g_park_armed = false;

            ParkWaker g_park_waker = nullptr;
            SwitchAction g_switch_action = nullptr;

            uint32_t g_irq_depth = 0;
            bool g_gap_watch = false;
            bool g_in_gap_action = false;
            uint32_t g_gap_seen = 0;
            uint32_t g_gap_at = 0;
            GapAction g_gap_action = nullptr;

#if KICKOS_KERNEL_CORES > 1
            bool g_klock_held = false;
            SwapMode g_swap_mode = SwapMode::IMMEDIATE;
            // A deferred swap's ends: the first `from` an exception booked, which is the frame
            // the core stands on, and the last `to`.
            Thread* g_pending_from = nullptr;
            Thread* g_pending_to = nullptr;
#endif
        }

#if KICKOS_KERNEL_CORES > 1
        namespace
        {
            void commit_park(Thread* from)
            {
                g_parks_committed++;
                g_park_from = from;
                g_park_from_state = from->state;
                if (not g_klock_held)
                {
                    g_parks_without_lock++;
                }
                g_pending_from = nullptr;
                g_pending_to = nullptr;
                kickos_switch_unlock();
            }

            // A booking back onto the frame the core stands on parks nothing and still ends the
            // lock span.
            void commit_pending()
            {
                if (g_pending_from == nullptr)
                {
                    return;
                }
                if (g_pending_to == g_pending_from)
                {
                    g_pending_from = nullptr;
                    g_pending_to = nullptr;
                    kickos_switch_unlock();
                    return;
                }
                commit_park(g_pending_from);
            }
        }

        void set_swap_mode(SwapMode m)
        {
            g_swap_mode = m;
        }

        void exception_exit()
        {
            commit_pending();
        }

        bool klock_held()
        {
            return g_klock_held;
        }

        void note_klock_acquire()
        {
            if (g_klock_held)
            {
                printf("FIXTURE FAIL: the kernel lock was acquired while already held\n");
                exit(1);
            }
            g_klock_held = true;
        }

        void note_klock_release()
        {
            if (not g_klock_held)
            {
                printf("FIXTURE FAIL: the kernel lock was released while free\n");
                exit(1);
            }
            g_klock_held = false;
            Thread* const c = kernel().current(kickos_kernel_core());
            if (c != nullptr and c->state == ThreadState::EXITED and c != g_park_from)
            {
                g_exit_window_opened++;
            }
        }
#endif

        char const* trace()
        {
            return g_trace;
        }

        void trace_reset()
        {
            g_trace[0] = '\0';
            g_trace_len = 0;
        }

        // Advance by bytes written, not snprintf's potentially larger return value.
        void trace_add(char const* fmt, ...)
        {
            if (TRACE_CAP - g_trace_len <= 1)
            {
                return;
            }
            if (g_trace_len > 0)
            {
                g_trace[g_trace_len] = ' ';
                g_trace_len++;
            }
            int const room = TRACE_CAP - g_trace_len;
            va_list ap;
            va_start(ap, fmt);
            int const n = vsnprintf(&g_trace[g_trace_len], static_cast<size_t>(room), fmt, ap);
            va_end(ap);
            if (n < 0)
            {
                g_trace[g_trace_len] = '\0';
                return;
            }
            int written = n;
            if (written > room - 1)
            {
                written = room - 1;
            }
            g_trace_len += written;
        }

        Thread* thread_of_context(struct arch_context* c)
        {
            return KICKOS_CONTAINER_OF(c, Thread, ctx);
        }

        namespace
        {
            void resolve_park(Thread* w)
            {
                w->wait_result = WAIT_RESULT_POISON;
                // Credit the parked thread explicitly; the returning switch stub cannot resume it.
                w->switch_count.store(w->switch_count.load() + 1u);
                if (g_park_waker == nullptr)
                {
                    printf("FIXTURE FAIL: no waker armed for the park of thread %u\n", w->id);
                    exit(1);
                }
                ParkWaker const fn = g_park_waker;
                g_park_waker = nullptr;
                fn(w);
            }
        }

        void wake_next_park(ParkWaker fn)
        {
            g_park_waker = fn;
        }

        void note_switch(Thread* from, Thread* to)
        {
            g_switches++;
            trace_add("switch%u>%u", from->id, to->id);
#if KICKOS_KERNEL_CORES > 1
            // Commit the outgoing park before resolving the incoming wake.
            if (g_swap_mode == SwapMode::IMMEDIATE)
            {
                commit_park(from);
            }
            else
            {
                if (g_pending_from == nullptr)
                {
                    g_pending_from = from;
                }
                g_pending_to = to;
            }
#endif
            // Only RUNNING threads become READY on switch-out; blocked threads stay blocked.
            if (from->state == ThreadState::BLOCKED)
            {
                resolve_park(from);
            }
            if (g_switch_action != nullptr)
            {
                SwitchAction const fn = g_switch_action;
                g_switch_action = nullptr;
                fn();
            }
        }

        void run_at_next_switch(SwitchAction fn)
        {
            g_switch_action = fn;
        }

        void note_ctx_redirect(Thread* t, void (*entry)(void* arg), void* base, size_t size)
        {
            g_redirects++;
            g_redirect_target = t;
            g_redirect_entry = entry;
            g_redirect_stack_top = reinterpret_cast<uintptr_t>(base) + size;
            trace_add("redirect%u", t->id);
        }

        void note_park()
        {
            g_parked++;
#if KICKOS_KERNEL_CORES > 1
            commit_pending();
#endif
            if (g_park_armed)
            {
                g_park_armed = false;
                longjmp(g_park_jmp, 1);
            }
            printf("FIXTURE FAIL: parked with no arm waiting for it\n");
            exit(1);
        }

        void note_irq_save()
        {
            g_irq_saves++;
            g_irq_depth++;
        }

        uint32_t irq_depth()
        {
            return g_irq_depth;
        }

        void note_irq_restore()
        {
            if (g_irq_depth > 0)
            {
                g_irq_depth--;
            }
            if (g_irq_depth != 0 or not g_gap_watch or g_in_gap_action)
            {
                return;
            }
            g_gap_seen++;
            trace_add("gap%u", g_gap_seen);
            if (g_gap_action == nullptr or g_gap_seen != g_gap_at)
            {
                return;
            }
            GapAction const fn = g_gap_action;
            g_gap_action = nullptr;
            g_in_gap_action = true;
            fn();
            g_in_gap_action = false;
        }

        void run_in_chunk_gap(GapAction fn, uint32_t ordinal)
        {
            g_gap_watch = true;
            g_gap_seen = 0;
            g_gap_at = ordinal;
            g_gap_action = fn;
        }

        uint32_t gaps_seen()
        {
            return g_gap_seen;
        }

        namespace
        {
            kos_task_decl const* g_decls = nullptr;
            size_t g_decl_count = 0;
            uintptr_t g_decl_start = 0;
        }

        void declare(kos_task_decl const* decls, size_t count)
        {
            g_decls = decls;
            g_decl_count = count;
        }

        void decl_start(uintptr_t entry)
        {
            g_decl_start = entry;
        }

        namespace
        {
            // The tasks of threads no case joined to one, outside the pool, and the directory row
            // of each.
            struct LoneTask
            {
                Task task;
                std::vector<CapEntry*> row;
            };
            std::map<Thread*, std::unique_ptr<LoneTask>> g_lone;
        }

        void reset()
        {
            g_lone.clear();
            g_decls = nullptr;
            g_decl_count = 0;
            g_decl_start = 0;
            // Disable gap injection before resetting traces or taking scheduler locks.
            g_gap_watch = false;
            g_in_gap_action = false;
            g_gap_action = nullptr;
            g_gap_seen = 0;
            g_gap_at = 0;
            g_park_waker = nullptr;
            g_switch_action = nullptr;
            if (g_irq_depth != 0)
            {
                printf("FIXTURE FAIL: an IrqLock leaked (g_irq_depth=%u)\n", g_irq_depth);
                exit(1);
            }
            g_irq_depth = 0;
#if KICKOS_KERNEL_CORES > 1
            // Clear pending switch state so later lock acquisition cannot be skipped.
            if (g_klock_held)
            {
                printf("FIXTURE FAIL: the kernel lock survived the arm\n");
                exit(1);
            }
            g_core = 0;
            g_swap_mode = SwapMode::IMMEDIATE;
            g_pending_from = nullptr;
            g_pending_to = nullptr;
            g_parks_committed = 0;
            g_parks_without_lock = 0;
            g_exit_window_opened = 0;
            g_park_from = nullptr;
            g_park_from_state = ThreadState::INACTIVE;
            g_ipi_sends = 0;
            g_ipi_send_mask = 0;
            g_ipi_self_raises = 0;
#endif
            if (cap_teardown_active())
            {
                printf("FIXTURE FAIL: a capability sweep is still in flight\n");
                exit(1);
            }
            new (&kernel()) Kernel{};
            pools_reset();
            kernel().threads.gen()[ThreadPool::ROOT_INDEX] = 1; // as claim_boot leaves it
            fixture_init()->refcount = 1;
            new (&g_fx) Fixture{};
            g_in_isr = false;
            g_in_isr_unmasked = 0;
            g_word_fault = false;
            g_now_ns = 0;
#ifdef KFIXTURE_REAL_TIME
            for (uint64_t& c : g_comparator)
            {
                c = 0;
            }
#endif
            g_seat_cost_ns = 0;
            g_loads = 0;
            g_loaded_stack = nullptr;
            g_loaded_devices = 0;
            g_timer_writes = 0;
            g_irq_saves = 0;
            for (int i = 0; i < FIXTURE_DOMAIN_SLOTS; i++)
            {
                g_domains[i] = Domain{};
                g_domain_refs[i] = 0;
                g_domain_live[i] = false;
            }
            g_switches = 0;
            g_redirect_target = nullptr;
            g_redirect_entry = nullptr;
            g_redirect_stack_top = 0;
            g_redirects = 0;
            g_held_len = 0;
            g_held_off = 0;
            g_console_noted = 0;
            g_room_wanted = 0;
            g_console_reclaimed = 0;
            g_fault_fmts = 0;
            g_console_window_held = false;
            g_handed_over_by = nullptr;
            g_handover_task = nullptr;
            g_domain_for_probe = nullptr;
            g_periph_disable_probe = nullptr;
            g_console_window_served = false;
            g_parked = 0;
            for (uintptr_t& b : g_periph_disabled)
            {
                b = 0;
            }
            g_periph_disables = 0;
            g_periph_disables_held = 0;
            g_periph_disable_rc = 0;
            for (int line = 0; line < KICKOS_MAX_IRQ; line++)
            {
                g_line_armed[line] = false;
                g_line_clears[line] = 0;
            }
            g_routed_armed = -1;
            trace_reset();

            // Reset capability state stored outside Kernel.
            cap_slab_init();
            cap_console_reset();
            // Install the default handler: irq_claim does not treat a null handler as free.
            irq_init();
            sched::init();
            g_fx.idle.base_prio = KICKOS_PRIO_IDLE;
            g_fx.idle.prio = KICKOS_PRIO_IDLE;
            {
                IrqLock lock;
                sched::add(&g_fx.idle, lock);
            }
            sched::start();
        }

#if KICKOS_KERNEL_CORES > 1
        bool unstage(Thread const* t)
        {
            Kernel& k = kernel();
            int const slot = k.threads.index_of(t);
            bool found = false;
            if (slot < 0)
            {
                return false;
            }
            for (uint32_t p = 0; p < KICKOS_KERNEL_CORES; p++)
            {
                for (uint32_t c = 0; c < KICKOS_KERNEL_CORES; c++)
                {
                    uint16_t* const ring = k.sched_ring(p, c);
                    uint32_t const mask = k.sched_ring_mask();
                    uint32_t const tail = k.sched_in[c].tail[p].load();
                    uint32_t const head = k.sched_out[p].head[c].load();
                    uint32_t const staged = k.sched_out[p].staged[c];
                    uint32_t kept = tail;
                    uint32_t kept_head = tail;
                    for (uint32_t i = tail; i != staged; i++)
                    {
                        uint16_t const e = ring[i & mask];
                        if (static_cast<int>(e) == slot)
                        {
                            found = true;
                            continue;
                        }
                        ring[kept & mask] = e;
                        kept++;
                        if (i - tail < head - tail)
                        {
                            kept_head = kept;
                        }
                    }
                    k.sched_out[p].staged[c] = kept;
                    k.sched_out[p].head[c].store(kept_head);
                }
            }
            return found;
        }
#endif

        // Keyed on the rings and not on `state`, which a caller may already have rewritten.
        void detach_ready(Thread* t)
        {
#if KICKOS_KERNEL_CORES > 1
            if (unstage(t))
            {
                return;
            }
#endif
            policy_on_remove(t);
        }

        // base_prio is the anchor a priority recompute falls back to.
        Thread* spawn(int slot, uint8_t prio)
        {
            if (slot < 0 or slot >= MAX_TEST_THREADS)
            {
                printf("FIXTURE FAIL: spawn slot %d out of range\n", slot);
                exit(1);
            }
            Thread* th = new (&g_fx.t[slot]) Thread{};
            th->base_prio = prio;
            th->prio = prio;
            th->id = static_cast<uint16_t>(slot + 1);
            // Outside the pool, so a word naming it resolves to no thread: generation 1, where
            // seat_pool's slots stay at 0.
            th->lock_id = lock_id_pack(1u, static_cast<uint32_t>(slot));
#if KICKOS_KERNEL_CORES > 1
            // Supply the placement mask normally set by thread_create; zero is unschedulable.
            th->affinity = KICKOS_CORE_SET_ALL;
#endif
            {
                IrqLock lock;
                sched::add(th, lock);
            }
            return th;
        }

        // Fixture IDs start at 10 to distinguish them from spawned threads.
        // Use the real pool allocator when a test needs a resolvable thread handle.
        Thread* seat_pool(int slot, uint8_t prio)
        {
            if (slot < 0 or slot >= KICKOS_SEAM_THREAD_SLOTS)
            {
                printf("FIXTURE FAIL: pool slot %d out of range\n", slot);
                exit(1);
            }
            Kernel& k = kernel();
            // The slot's own state survives its reuse, as it does across thread_create.
            kos_reply_t const call_id = k.threads.slots()[slot].call_id;
#if KICKOS_KERNEL_CORES > 1
            uint8_t const reseat_owed = k.threads.slots()[slot].reseat_owed;
#endif
            Thread* w = new (&k.threads.slots()[slot]) Thread{};
#if KICKOS_KERNEL_CORES > 1
            w->reseat_owed = reseat_owed;
#endif
            w->base_prio = prio;
            w->prio = prio;
            w->id = static_cast<uint16_t>(10 + slot);
            w->lock_id = k.threads.lock_id_for(slot);
            w->call_id = call_id | static_cast<uint32_t>(slot + 1);
#if KICKOS_KERNEL_CORES > 1
            // Supply the placement mask normally set by thread_create; zero is unschedulable.
            w->affinity = KICKOS_CORE_SET_ALL;
#endif
            if (k.threads.next <= slot)
            {
                k.threads.next = slot + 1;
            }
            {
                IrqLock lock;
                sched::add(w, lock);
            }
            return w;
        }

        void park_join(Thread* w, Thread* target)
        {
            detach_ready(w);
            testfix::seat_blocked(w);
            w->wait_kind = WAIT_JOIN;
            w->wait_obj = target;
            // Poison wait_result so tests cannot pass without a waker writing it.
            w->wait_result = WAIT_RESULT_POISON;
        }

        // Use the real pool because served-endpoint links are pool indices.
        // Keep initialization consistent with endpoint_slot_claim.
        Endpoint* endpoint()
        {
            Endpoint* ep = nullptr;
            if (endpoint_slot_claim(nullptr, &ep) < 0)
            {
                printf("FIXTURE FAIL: endpoint pool exhausted\n");
                exit(1);
            }
            return ep;
        }

        namespace
        {
            CapEntry** row_of(Task* t)
            {
                int const slot = static_cast<int>(slot_index_of<Task>(kernel().tasks().base,
                                                                      kernel().tasks().size(), t));
                if (slot >= 0)
                {
                    return cap_directory(slot);
                }
                for (auto& [th, lone] : g_lone)
                {
                    if (&lone->task == t)
                    {
                        lone->row.assign(cap_dir_length(), nullptr);
                        return lone->row.data();
                    }
                }
                printf("FIXTURE FAIL: a table for a task of neither pool\n");
                exit(1);
            }
        }

        Task* task_of(Thread* t)
        {
            if (t->task == nullptr)
            {
                std::unique_ptr<LoneTask>& lone = g_lone[t];
                lone = std::make_unique<LoneTask>();
                lone->task.refcount = 1;
                IrqLock lock;
                task_member_join(&lone->task, t, kernel().threads.index_of(t));
            }
            return t->task;
        }

        void attach_caps(Thread* t, uint32_t width)
        {
            Task* const tk = task_of(t);
            if (tk->caps.width >= width)
            {
                return; // a sibling's case attached it
            }
            IrqLock lock;
            if (not cap_table_attach(&tk->caps, row_of(tk), width))
            {
                printf("FIXTURE FAIL: cap slab refused %u slots\n", width);
                exit(1);
            }
        }

        void seat_authority(Thread* t, uint32_t auth)
        {
            cap_seat_authority(task_of(t), auth);
        }

        void sweep(Thread* t)
        {
            cap_teardown(t, t->task);
        }

        // Match wq_block: set BLOCKED before on_remove, then unlink the ready node
        // before reusing it in the wait queue.
        void park_plain_sender(Thread* w, Endpoint* ep)
        {
            testfix::seat_blocked(w);
            detach_ready(w);
            w->wait_queue = &ep->send_waiters;
            w->wait_kind = WAIT_EP_SEND;
            w->wait_obj = ep;
            w->call_state = CALL_NONE;
            w->wait_result = WAIT_RESULT_POISON;
            ep->send_waiters.push_back(&w->link);
        }

        namespace
        {
            // Linked by hand: the record pool is private to sync.cc.
            WordRecord* record_listed(uint32_t* word, WordKind kind)
            {
                Kernel& k = kernel();
                WordRecord* m = nullptr;
                for (WordRecord& r : k.word_records())
                {
                    if (r.kind == WordKind::FREE)
                    {
                        m = &r;
                        break;
                    }
                }
                if (m == nullptr)
                {
                    printf("FIXTURE FAIL: every word record is in use\n");
                    exit(1);
                }
                *m = WordRecord{};
                m->key = static_cast<arch_phys_addr_t>(reinterpret_cast<uintptr_t>(word));
                m->kind = kind;
                m->next_active = k.word_active;
                if (k.word_active != nullptr)
                {
                    k.word_active->prev_active = m;
                }
                k.word_active = m;
                return m;
            }
        }

        // held_push is private to sync.cc.
        WordRecord* own_mutex(Thread* owner, uint32_t* word)
        {
            WordRecord* const m = record_listed(word, WordKind::PI);
            m->owner = owner;
            m->next_held = owner->held_list;
            owner->held_list = m;
            *word = owner->lock_id | KOS_WORD_WAITERS;
            return m;
        }

        WordRecord* plain_word(uint32_t* word)
        {
            *word = *word | KOS_WORD_WAITERS;
            return record_listed(word, WordKind::PLAIN);
        }

        namespace
        {
            // Declaration `decl`'s record, by the kernel's own rule, and owned by no task.
            bool record_free(int decl)
            {
                return kernel().tasks()[KICKOS_SEAM_TASKS - decl].owner == 0
                       and task_decl_state(static_cast<size_t>(decl)) == 0;
            }
        }

        Task* fixture_init()
        {
            return &kernel().tasks()[0];
        }

        Task* seat_task(Thread* t)
        {
            PoolSpan<Task> const tasks = kernel().tasks();
            if (t->task >= tasks.begin() and t->task < tasks.end())
            {
                return t->task;
            }
            int slot = KICKOS_SEAM_TASKS / 2;
            while (slot > 0 and not record_free(KICKOS_SEAM_TASKS - 1 - slot))
            {
                slot--;
            }
            join_task(t, task(slot));
            return t->task;
        }

        Task* task_held(Thread* creator, int* err, Held held)
        {
            *err = 0;
            Task* const owner = seat_task(creator);
            for (int decl = 0; decl < KICKOS_SEAM_TASKS; decl++)
            {
                if (record_free(decl))
                {
                    return task_create_declared(static_cast<size_t>(decl), 0, owner, nullptr, 0,
                                                0u, nullptr, err, held);
                }
            }
            *err = KOS_ENOMEM;
            return nullptr;
        }

        Task* task(int slot)
        {
            if (slot < 0 or slot >= KICKOS_SEAM_TASKS)
            {
                printf("FIXTURE FAIL: task slot %d out of range\n", slot);
                exit(1);
            }
            int err = 0;
            IrqLock lock;
            if (not record_free(KICKOS_SEAM_TASKS - 1 - slot))
            {
                printf("FIXTURE FAIL: task slot %d is taken\n", slot);
                exit(1);
            }
            Task* const tk = task_create_declared(static_cast<size_t>(KICKOS_SEAM_TASKS - 1 - slot),
                                                  0, fixture_init(), nullptr, 0, 0u, nullptr,
                                                  &err, lock);
            if (tk == nullptr)
            {
                printf("FIXTURE FAIL: the create refused (%d)\n", err);
                exit(1);
            }
            return tk;
        }

        void join_task(Thread* t, Task* tk)
        {
            IrqLock lock;
            int const slot = kernel().threads.index_of(t);
            Task* const before = t->task;
            task_member_leave(before, t, slot);
            task_member_join(tk, t, slot);
            task_ref(tk);
            // What a case seated on the thread alone goes to its task with it.
            auto const lone = g_lone.find(t);
            if (lone == g_lone.end() or before != &lone->second->task)
            {
                return;
            }
            if (before->authority != 0u)
            {
                cap_seat_authority(tk, before->authority);
            }
            if (before->caps.width == 0)
            {
                return;
            }
            if (tk->caps.width != 0)
            {
                // The task has its table, which a case seated through another of its threads.
                for (uint32_t i = 0; i < before->caps.width; i++)
                {
                    if (cap_slot(before->caps.chunks, i)->type != static_cast<uint8_t>(CapType::CAP_EMPTY))
                    {
                        printf("FIXTURE FAIL: capabilities in a second table for one task\n");
                        exit(1);
                    }
                }
                cap_table_detach(&before->caps);
                return;
            }
            CapEntry** const row = row_of(tk);
            for (uint32_t i = 0; i < cap_dir_length(); i++)
            {
                row[i] = before->caps.chunks[i];
            }
            tk->caps = before->caps;
            tk->caps.chunks = row;
            before->caps = CapTable{};
        }

        void park_sleeper(Thread* w, uint64_t deadline_ns)
        {
            testfix::seat_blocked(w);
            detach_ready(w);
            w->wait_queue = nullptr;
            w->wait_kind = WAIT_SLEEP;
            w->wait_obj = nullptr;
            w->wait_result = WAIT_RESULT_POISON;
            // Insert into the timer delta list so cancellation has an entry to remove.
            w->deadline_ns = deadline_ns;
            w->tnext = kernel().sleepq(queue_core_of(w));
            kernel().sleepq(queue_core_of(w)) = w;
            w->on_timer = true;
        }

        void park_mutex_waiter(Thread* w, WordRecord* m)
        {
            testfix::seat_blocked(w);
            detach_ready(w);
            w->wait_queue = &m->waiters;
            w->wait_kind = WAIT_MUTEX;
            w->wait_obj = m;
            w->wait_va = static_cast<uintptr_t>(m->key);
            w->wait_result = WAIT_RESULT_POISON;
            m->waiters.push_back(&w->link);
        }

        void park_word_waiter(Thread* w, WordRecord* m)
        {
            testfix::seat_blocked(w);
            detach_ready(w);
            w->wait_queue = &m->waiters;
            w->wait_kind = WAIT_WORD;
            w->wait_obj = m;
            w->wait_va = static_cast<uintptr_t>(m->key);
            w->wait_result = WAIT_RESULT_POISON;
            m->waiters.push_back(&w->link);
        }

        uint32_t watch_for(Thread* holder, Task* t, int obj, uint32_t bit, uint32_t events)
        {
            (void)seat_task(holder); // a watch's links name its holder by pool slot
            attach_caps(holder, KICKOS_SEAM_CAP_WIDTH);
            uint32_t cap = KCAP_INVALID;
            IrqLock lock;
            int const rc = task_watch_arm(holder, t, obj, bit, events, &cap, lock);
            if (rc != 0)
            {
                printf("FIXTURE FAIL: the watch was refused: %d\n", rc);
                exit(1);
            }
            return cap;
        }

        void park_watch_waiter(Thread* w, Task* t)
        {
            int obj = 0;
            Notification* const n = notification_for(w->task, &obj);
            t->marks = static_cast<uint8_t>(t->marks | KOS_TASK_ENDED);
            IrqLock lock;
            (void)watch_for(w, t, obj, 0u, KOS_TASK_DEAD);
            park_on_notification(w, n, 1u);
        }

        Notification* notification_for(Task const* t, int* obj)
        {
            Kernel& k = kernel();
            int const i = k.notifies.alloc(t);
            Notification* const n = k.notifies.at(i);
            KICKOS_ASSERT(n != nullptr);
            *n = Notification{};
            n->wait_holders = 1;
            k.notifies.refs()[i] = 1;
            *obj = k.notifies.handle_for(i);
            return n;
        }

        void park_on_notification(Thread* w, Notification* n, uint32_t mask)
        {
            testfix::seat_blocked(w);
            detach_ready(w);
            w->wait_queue = nullptr;
            w->wait_kind = WAIT_NOTIFY;
            w->wait_obj = n;
            w->wait_result = WAIT_RESULT_POISON;
            w->notify_on = n;
            w->notify_bits = mask;
            w->notify_listed = 1;
            w->notify_next = n->waiters;
            n->waiters = w;
        }

        uint32_t pending_on(Thread* t, uint32_t cap)
        {
            IrqLock lock;
            return kernel().notifies.resolve(cap_lookup(t, cap)->obj)->pending;
        }

        uint32_t handed_to(Thread const* w)
        {
            if (w->notify_on == nullptr or w->notify_listed != 0)
            {
                return 0;
            }
            return w->notify_bits;
        }

        void run_exit(int code)
        {
            run_exit_as(code, sched::EXIT_RETURN);
        }

        void run_exit_faulted(int code)
        {
            run_exit_as(code, sched::EXIT_FAULTED);
        }

        void run_exit_as(int code, sched::ExitCause cause)
        {
            if (setjmp(g_park_jmp) == 0)
            {
                g_park_armed = true;
                sched::exit_current(code, cause);
            }
            // Clear on both paths to prevent longjmp into an expired frame.
            g_park_armed = false;
        }

        void run_exit_in_gap(Thread* t, int code)
        {
            if (not g_in_gap_action)
            {
                printf("FIXTURE FAIL: run_exit_in_gap outside a chunk-gap action\n");
                exit(1);
            }
            jmp_buf outer;
            memcpy(&outer, &g_park_jmp, sizeof(jmp_buf));
            bool const outer_armed = g_park_armed;
            Thread* const was = kernel().current(kickos_kernel_core());
            kernel().current(kickos_kernel_core()) = t;
            run_exit(code);
            kernel().current(kickos_kernel_core()) = was;
            memcpy(&g_park_jmp, &outer, sizeof(jmp_buf));
            g_park_armed = outer_armed;
        }

        void run_noreturn(void (*fn)())
        {
            if (setjmp(g_park_jmp) == 0)
            {
                g_park_armed = true;
                fn();
                printf("FIXTURE FAIL: run_noreturn's body returned\n");
                exit(1);
            }
            g_park_armed = false;
        }

        void fold_stdout_into_stderr()
        {
            fflush(stdout);
            (void) dup2(STDERR_FILENO, STDOUT_FILENO);
        }
    }

    kos_task_decl const* image_decl(size_t i)
    {
        if (i >= testfix::g_decl_count)
        {
            return nullptr;
        }
        return &testfix::g_decls[i];
    }

    size_t image_decl_count(void)
    {
        return testfix::g_decl_count;
    }

    size_t image_count(void)
    {
        return 1;
    }

    size_t image_of_decl(size_t i)
    {
        if (i >= testfix::g_decl_count)
        {
            return 1;
        }
        return 0;
    }

    void image_thread_return_select(size_t)
    {
    }

    uintptr_t image_decl_start(size_t)
    {
        return testfix::g_decl_start;
    }

    char const* image_decl_name(kos_task_decl const* d)
    {
        return reinterpret_cast<char const*>(testfix::g_decls) + d->name;
    }

    kos_decl_grant const* image_decl_grants(kos_task_decl const* d)
    {
        return reinterpret_cast<kos_decl_grant const*>(reinterpret_cast<char const*>(testfix::g_decls)
                                                       + d->grants);
    }
}
