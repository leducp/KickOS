// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Capability-table manager (see cap.h): the per-task naming and rights layer over the
// global object pools, plus the object-side refcounts that own destroy-on-last-close.

#include <kickos/ampwindow.h>
#include <kickos/budget.h>
#include <kickos/cap.h>
#include <kickos/console_tx.h> // console_note_driver_death
#include <kickos/image.h>
#include <kickos/instance.h>
#include <kickos/irq.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/kruntime.h>
#include <kickos/notify.h>
#include <kickos/sched.h>
#include <kickos/start_watch.h>
#include <kickos/sync.h>
#include <kickos/task.h>

#include <kickos/sys/errno.h>
#include <kickos/sys/rights.h>

#include "syscall_internal.h"

namespace kickos
{
    namespace
    {
        // Where the whole generation of the object a kind's handle names comes from.
        enum class CapGen : uint8_t
        {
            NONE,      // CAP_EMPTY alone
            NO_OBJECT, // a kind this build has no object of
            POOL,      // the slot of the row's pool
            DOMAIN,    // the domain slot, whose space an address-space capability names
            PINNED     // the entry's own reference keeps its object: live while it exists
        };

        // A kind's generation source, the budget its objects draw on (NO_BUDGET for a kind whose
        // capability names an object no task allocates), and the pool that counts their
        // references, nullptr for a kind that holds none.
        struct CapKind
        {
            CapType type;
            CapGen gen;
            BudgetKind budget;
            SlotArrays const* pool;
        };

        // One row per CapType, in its order.
        constexpr CapKind CAP_KINDS[] = {
            {CapType::CAP_EMPTY, CapGen::NONE, NO_BUDGET, nullptr},
            {CapType::CAP_ENDPOINT, CapGen::POOL, BudgetKind::ENDPOINTS,
             &kickos_kernel_pools.endpoints.arrays},
            {CapType::CAP_IRQ, CapGen::POOL, BudgetKind::IRQ_BINDINGS,
             &kickos_kernel_pools.irq_bindings.arrays},
#if KICKOS_HAVE_ASPACE
            {CapType::CAP_FRAME, CapGen::POOL, BudgetKind::FRAME_RUNS,
             &kickos_kernel_pools.frame_runs.arrays},
#else
            {CapType::CAP_FRAME, CapGen::NO_OBJECT, BudgetKind::FRAME_RUNS, nullptr},
#endif
            {CapType::CAP_ASPACE, CapGen::DOMAIN, NO_BUDGET, nullptr},
            {CapType::CAP_NOTIFY, CapGen::POOL, BudgetKind::NOTIFICATIONS,
             &kickos_kernel_pools.notifies.arrays},
            {CapType::CAP_WATCH, CapGen::PINNED, NO_BUDGET, &kickos_kernel_pools.notifies.arrays},
        };

        constexpr BudgetKind cap_kind_budget(CapType type)
        {
            return CAP_KINDS[static_cast<uint32_t>(type)].budget;
        }

        // The kinds whose budget is a count of the objects a task holds.
        constexpr bool held_budget(BudgetKind kind)
        {
            return kind == BudgetKind::ENDPOINTS or kind == BudgetKind::NOTIFICATIONS
                   or kind == BudgetKind::IRQ_BINDINGS;
        }

        constexpr bool cap_kinds_complete()
        {
            constexpr uint32_t rows = sizeof(CAP_KINDS) / sizeof(CAP_KINDS[0]);
            if (rows != static_cast<uint32_t>(CapType::CAP_KIND_MAX))
            {
                return false;
            }
            for (uint32_t i = 0; i < rows; i++)
            {
                if (static_cast<uint32_t>(CAP_KINDS[i].type) != i)
                {
                    return false;
                }
                bool const empty = CAP_KINDS[i].type == CapType::CAP_EMPTY;
                if (empty != (CAP_KINDS[i].gen == CapGen::NONE))
                {
                    return false;
                }
                // Holdings are counted over the three charged pools alone (task_object_holds).
                bool const held = CAP_KINDS[i].type == CapType::CAP_ENDPOINT
                                  or CAP_KINDS[i].type == CapType::CAP_IRQ
                                  or CAP_KINDS[i].type == CapType::CAP_NOTIFY;
                if (held != held_budget(CAP_KINDS[i].budget))
                {
                    return false;
                }
            }
            return true;
        }
        static_assert(cap_kinds_complete(),
                      "every CapType but CAP_EMPTY needs its row in CAP_KINDS, in enum order, "
                      "naming where its object's generation comes from and the budget its objects "
                      "draw on");

        // Every .bss datum this module owns. The slab itself is one flat array in the pools'
        // storage, carved into uniform CHUNKS at boot. The free list is threaded THROUGH THE
        // FREE CHUNKS THEMSELVES, so there is no side table (CapChunkList, cap.h).
        struct CapState
        {
            CapChunkList free_chunks;
            // The system's standard output, KOS_CAP_STDOUT of every task that has none of its own: the
            // published console, or the far endpoint `stdout: /amp/N` names, or empty. Holds one reference.
            CapEntry stdout_entry;
            // What stdout_entry was before the hand-over under way, its reference kept for an undo.
            // Empty where it was, and between hand-overs.
            CapEntry stdout_before;
            // Threads inside cap_teardown right now. A count, not a flag: a dying thread can
            // be switched out mid-sweep and a second thread can then enter and finish its own
            // sweep first.
            unsigned teardown_depth;
#if KICKOS_KERNEL_CORES > 1
            // The record cap_drop_payer answers inside one locked section of a sweep, and only
            // there: another thread runs in each gap.
            Task const* sweep_payer;
#endif
        };
        // Per instance: the slab IS the capability namespace, and a second kernel's
        // cap_slab_init would hand this one's live runs back to the free list.
        constinit InstanceLocal<CapState> g_cap_all;

        CapState& cap_state()
        {
            return g_cap_all.get();
        }

#if KICKOS_HAVE_ASPACE
        // FRAME_RUNS or PAGES of the runs `t`'s record pays for: every run any incarnation of
        // it minted, until the run's last holder let it go. O(the record's runs).
        uint32_t run_usage(Task const* t, BudgetKind kind)
        {
            HeadList const* const runs = task_runs_head(t);
            if (runs == nullptr)
            {
                return 0;
            }
            uint32_t used = 0;
            for (ListNode* n = runs->head; n != nullptr; n = n->next)
            {
                if (kind == BudgetKind::FRAME_RUNS)
                {
                    used++;
                }
                else
                {
                    used = used + KICKOS_CONTAINER_OF(n, FrameRun, payer_node)->pages;
                }
            }
            return used;
        }

        // Run slot `idx` leaves its payer's list. O(1).
        void run_unpay(int idx)
        {
            Kernel& k = kernel();
            FrameRun* const f = k.frame_runs.slot(idx);
            if (f->payer == 0)
            {
                return;
            }
            task_runs_head(&k.tasks()[f->payer - 1])->unlink(&f->payer_node);
            f->payer = 0;
        }

        void frame_run_drop(int obj_handle)
        {
            Kernel& k = kernel();
            int const idx = obj_ref_last(k.frame_runs, k.frame_runs.refs(), obj_handle);
            if (idx < 0)
            {
                return;
            }
            // The frames before the slot, which holds their base and page count.
            FrameRun const* const f = k.frame_runs.slot(idx);
            if (f->pages > 0)
            {
                frame_pool_free_run(f->base, f->pages);
            }
            run_unpay(idx);
            k.frame_runs.free(obj_handle);
        }
#endif

        // The last WAIT holder leaving has emptied recv_waiters and ended the server, and the last of
        // either right send_waiters.
        void endpoint_ref_drop(int obj_handle)
        {
            Kernel& k = kernel();
            int const idx = obj_ref_last(k.endpoints, k.endpoints.refs(), obj_handle);
            if (idx < 0)
            {
                return;
            }
            Endpoint const* const ep = k.endpoints.slot(idx);
            KICKOS_ASSERT(ep->send_waiters.empty() and ep->recv_waiters.empty());
            // A slot freed with the field set would leave a chain entry pointing into a
            // reused endpoint.
            KICKOS_ASSERT(ep->server == nullptr);
            k.endpoints.free(obj_handle);
        }

        // Drop one reference to an object and free it at the last. A new type reaching the
        // default without its own arm traps in debug and leaks in release; a silent skip would
        // lose the reference with no diagnostic.
        void obj_ref_drop(CapEntry const& e, Held held)
        {
            int const obj_handle = cap_obj(e);
            switch (static_cast<CapType>(e.type))
            {
            case CapType::CAP_ENDPOINT:
            {
                endpoint_ref_drop(obj_handle);
                return;
            }
            case CapType::CAP_IRQ:
            {
                irq_ref_drop(obj_handle, held);
                return;
            }
            case CapType::CAP_NOTIFY:
            case CapType::CAP_WATCH:
            {
                notify_ref_drop(obj_handle);
                return;
            }
#if KICKOS_HAVE_ASPACE
            case CapType::CAP_FRAME:
            {
                frame_run_drop(obj_handle);
                return;
            }
            case CapType::CAP_ASPACE:
            {
                return; // holds no reference: the space retires its handles at its task's end
            }
#endif
            default:
            {
                KICKOS_ASSERT(false);
                return;
            }
            }
        }

        // `t` leaves `queue`, one of an endpoint's two, and wakes with `answer`, the highest one
        // woken in `*top` for the caller to reschedule for.
        void waiter_answer(List& queue, Thread* t, intptr_t answer, Thread** top, Held held)
        {
            queue.unlink(&t->link);
            t->clear_wait_edge();
            // A SEND_WAIT caller returns via kos_call's call_state clear.
            t->wait_result = answer;
            if (sched::wake_no_resched(t, held))
            {
                sched::keep_top(t, top, held);
            }
        }

        void waiters_refuse(List& queue, intptr_t answer, Thread** top, Held held)
        {
            while (not queue.empty())
            {
                waiter_answer(queue, thread_of(queue.head), answer, top, held);
            }
        }

        // `s`, linked on `to`'s queue now, waits there under its own deadline, its donation with it.
        void sender_seat(Thread* s, Endpoint* to, Held held)
        {
            s->wait_queue = &to->send_waiters;
            s->wait_obj = to;
            if (s->call_state == CALL_SEND_WAIT and to->server != nullptr
                and s->prio > to->server->prio)
            {
                pi_raise(to->server, s->prio, held);
            }
        }

        // `t`'s own standard output, or null where it uses the system's.
        CapEntry* own_stdout(Task const* t)
        {
            if (t == nullptr or t->caps.width == 0)
            {
                return nullptr;
            }
            CapEntry* const e = cap_slot(t->caps.chunks, KCAP_STDOUT_INDEX);
            if (e->type == static_cast<uint8_t>(CapType::CAP_EMPTY))
            {
                return nullptr;
            }
            return e;
        }

        // Every sender parked on `from` moves, in its order and ahead of those that came to `to`
        // since, but one writing to its task's own standard output; the serve that follows hands it to a
        // receiver already waiting there. No switch.
        void senders_move(Endpoint* from, Endpoint* to, Held held)
        {
            ListNode* n = from->send_waiters.tail;
            while (n != nullptr)
            {
                Thread* const s = thread_of(n);
                n = n->prev;
                if (s->sent_to_stdout != 0 and own_stdout(s->task) != nullptr)
                {
                    continue;
                }
                from->send_waiters.unlink(&s->link);
                to->send_waiters.push_front(&s->link);
                sender_seat(s, to, held);
            }
            if (from->server != nullptr)
            {
                pi_settle(from->server, held);
            }
#if KICKOS_AMP_NODE
            endpoint_far_held_move(from, to, held);
#endif
        }

        // The senders that reached `from` through the system's standard output go to `to`, the endpoint it
        // names again. Where that is null, no endpoint of this node, each wakes: a send with
        // nothing taken, which its writer offers again, and a call refused. The senders holding
        // `from` themselves stay. No switch.
        void stdout_senders_back(Endpoint* from, Endpoint* to, Thread** top, Held held)
        {
            ListNode* n = from->send_waiters.head;
            while (n != nullptr)
            {
                Thread* const s = thread_of(n);
                n = n->next;
                if (s->sent_to_stdout == 0 or own_stdout(s->task) != nullptr)
                {
                    continue;
                }
                if (to != nullptr)
                {
                    from->send_waiters.unlink(&s->link);
                    to->send_waiters.push_back(&s->link);
                    sender_seat(s, to, held);
                    continue;
                }
                intptr_t answer = 0;
                if (s->call_state == CALL_SEND_WAIT)
                {
                    answer = -KOS_ECONNREFUSED;
                }
                waiter_answer(from->send_waiters, s, answer, top, held);
            }
            if (from->server != nullptr)
            {
                pi_settle(from->server, held);
            }
        }

        // `ep` can never be served again: every sender parked there is answered. Where standard output
        // names it and the kernel has the console, standard output goes back to the kernel console, its writers
        // waking to write the same bytes there.
        void endpoint_dead(Endpoint* ep, Thread** top, Held held)
        {
            CapState& st = cap_state();
            bool const back = ep == cap_console_endpoint() and console_users_admitted() != 0;
            int const obj = st.stdout_entry.obj;
            if (back)
            {
                st.stdout_entry = CapEntry{};
                ep->console = EP_CONSOLE_NONE;
                stdout_senders_back(ep, nullptr, top, held);
            }
#if KICKOS_AMP_NODE
            endpoint_far_held_refuse(ep, held);
#endif
            waiters_refuse(ep->send_waiters, -KOS_ECONNREFUSED, top, held);
            if (back)
            {
                endpoint_ref_drop(obj);
            }
        }

        // `ep`'s server serves it no more, and gives back what its callers lent it: a dying one
        // has only the rest of its teardown left, and keeps it.
        void server_ends(Endpoint* ep, Held held)
        {
            Thread* const server = ep->server;
            endpoint_server_clear(ep);
            if (server->dying)
            {
                return;
            }
            pi_settle(server, held);
        }

        // `dropped` leaves a cap naming endpoint `obj` in the table of `closer`, by a close, a
        // sweep or a narrow. The drop that leaves no WAIT holder ends every wait to receive there
        // with -KOS_EBADF. The one that leaves no WAIT and no HANDOUT holder makes the endpoint
        // dead for good (endpoint_dead), the published console excepted until its task has ended
        // and the kernel has the device.
        void endpoint_rights_dropped(Task const* closer, int obj, uint8_t dropped,
                                     Thread** top, Held held)
        {
            Endpoint* ep = kernel().endpoints.resolve(obj);
            if (ep == nullptr)
            {
                return;
            }
            bool const servable = endpoint_servable(ep);
            if ((dropped & CAP_HANDOUT) != 0 and ep->handout_holders > 0)
            {
                ep->handout_holders--;
            }
            if ((dropped & CAP_WAIT) != 0)
            {
                if (ep->recv_holders != 0)
                {
                    ep->recv_holders--;
                }
                // A server of another task keeps serving on the cap that task holds.
                if (ep->server != nullptr
                    and (ep->recv_holders == 0 or ep->server->task == closer))
                {
                    server_ends(ep, held);
                }
                if (ep->recv_holders == 0)
                {
                    waiters_refuse(ep->recv_waiters, -KOS_EBADF, top, held);
                }
            }
            if (not servable or endpoint_servable(ep))
            {
                return;
            }
            endpoint_dead(ep, top, held);
        }

        // Per-type release protocol of `e`, a copy of an entry the table of `closer` no longer
        // holds, its reference still counted. No kind refuses a close.
        void obj_release_protocol(Task const* closer, CapEntry& e, Thread** top, Held held)
        {
            switch (static_cast<CapType>(e.type))
            {
            case CapType::CAP_ENDPOINT:
            {
                endpoint_rights_dropped(closer, cap_obj(e), e.rights, top, held);
                return;
            }
#if KICKOS_HAVE_ASPACE
            case CapType::CAP_FRAME:
            case CapType::CAP_ASPACE:
            {
                return; // neither parks a waiter, so a close strands nothing
            }
#endif
            case CapType::CAP_IRQ:
            {
                // NOTHING. A waiter parks on the NOTIFICATION and not on the line, so closing
                // a capability naming this line neither reaches that waiter nor needs to know
                // whether a WAIT-bearing alias survives in the table. The binding leaves its
                // object's signaller chain at irq_ref_drop, once its own last reference goes.
                return;
            }
            case CapType::CAP_NOTIFY:
            {
                if ((e.rights & CAP_WAIT) != 0)
                {
                    notify_wait_dropped(cap_obj(e), top, held);
                }
                return;
            }
            case CapType::CAP_WATCH:
            {
                start_watch_close(e, held);
                return;
            }
            default:
            {
                return;
            }
            }
        }
    }

    namespace
    {
        // Whether `type` is a kind of this build whose capabilities hold no reference.
        constexpr bool cap_kind_counts_nothing(CapType type)
        {
            if (type >= CapType::CAP_KIND_MAX)
            {
                return false;
            }
            CapKind const& kind = CAP_KINDS[static_cast<uint32_t>(type)];
            return kind.pool == nullptr and kind.gen != CapGen::NONE
                   and kind.gen != CapGen::NO_OBJECT;
        }

        // The live slot of its kind's pool that `obj_handle` names, or -1: for a kind that counts
        // no reference, always.
        int cap_slot_live(CapType type, int obj_handle)
        {
            Kernel& k = kernel();
            switch (type)
            {
            case CapType::CAP_ENDPOINT:
            {
                return k.endpoints.live_index(obj_handle);
            }
            case CapType::CAP_IRQ:
            {
                return k.irq_bindings.live_index(obj_handle);
            }
            case CapType::CAP_NOTIFY:
            case CapType::CAP_WATCH:
            {
                return k.notifies.live_index(obj_handle);
            }
#if KICKOS_HAVE_ASPACE
            case CapType::CAP_FRAME:
            {
                return k.frame_runs.live_index(obj_handle);
            }
#endif
            default:
            {
                KICKOS_ASSERT(cap_kind_counts_nothing(type));
                return -1;
            }
            }
        }

        // Locate every counter one cap naming `obj_handle` moves: the object-side refcount,
        // plus recv_holders for a WAIT-bearing endpoint cap, wait_holders for a WAIT-bearing
        // notification cap, and handout_holders for an endpoint cap carrying the handout right.
        // False = nothing to move (a poolless type, or a handle that no longer resolves). ONE
        // locator serves both directions, so obj_ref_inc and obj_ref_undo cannot drift apart and
        // cannot move one endpoint counter without the others.
        bool ref_counters(CapType type, int obj_handle, uint8_t rights,
                          uint8_t** refs, uint8_t** holders, uint8_t** handouts)
        {
            *refs = nullptr;
            *holders = nullptr;
            *handouts = nullptr;
            int const idx = cap_slot_live(type, obj_handle);
            if (idx < 0)
            {
                return false;
            }
            *refs = &pool_local(CAP_KINDS[static_cast<uint32_t>(type)].pool->refs)[idx];
            if (type == CapType::CAP_ENDPOINT)
            {
                // A cap COPY carrying CAP_WAIT adds a receiver holder, and one carrying the
                // handout right a holder that may seat one.
                Endpoint* const ep = kernel().endpoints.slot(idx);
                if ((rights & CAP_WAIT) != 0)
                {
                    *holders = &ep->recv_holders;
                }
                if ((rights & CAP_HANDOUT) != 0)
                {
                    *handouts = &ep->handout_holders;
                }
            }
            if (type == CapType::CAP_NOTIFY and (rights & CAP_WAIT) != 0)
            {
                *holders = &kernel().notifies.slot(idx)->wait_holders;
            }
            return true;
        }
    }

#if KICKOS_HAVE_ASPACE
    bool frame_run_ref(int obj_handle)
    {
        int const idx = kernel().frame_runs.live_index(obj_handle);
        if (idx < 0)
        {
            return false;
        }
        uint8_t& r = kernel().frame_runs.refs()[idx];
        if (r == UINT8_MAX)
        {
            return false;
        }
        r++;
        return true;
    }

    int frame_run_slot_of(int obj_handle)
    {
        return kernel().frame_runs.live_index(obj_handle);
    }

    void frame_run_release_by_slot(int slot)
    {
        // at() is the bound: a non-null answer is what makes the parallel array below and
        // handle_for() legal on this index.
        FrameRun const* const f = kernel().frame_runs.at(slot);
        if (f == nullptr or f->pages == 0 or kernel().frame_runs.refs()[slot] == 0)
        {
            return;
        }
        frame_run_drop(kernel().frame_runs.handle_for(slot));
    }

    void frame_run_release(int obj_handle)
    {
        frame_run_drop(obj_handle);
    }

    bool frame_run_sync_owed(int obj_handle)
    {
        FrameRun const* const f = kernel().frame_runs.resolve(obj_handle);
        return f != nullptr and f->sync_owed;
    }

    void frame_run_set_sync_owed(int obj_handle, bool owed)
    {
        FrameRun* const f = kernel().frame_runs.resolve(obj_handle);
        if (f != nullptr)
        {
            f->sync_owed = owed;
        }
    }

    int frame_run_create_empty(Task const* minter)
    {
        // Answers a HANDLE, FRAME_RUN_NONE when there is none: every consumer resolves it, so
        // an index must not leave here.
        Kernel& k = kernel();
        int const i = k.frame_runs.alloc(minter);
        FrameRun* const f = k.frame_runs.at(i); // total over alloc()'s refusals
        if (f == nullptr)
        {
            return FRAME_RUN_NONE;
        }
        *f = FrameRun{};
        // A run no task mints is the kernel's, which no record pays for.
        HeadList* const runs = task_runs_head(minter);
        if (runs != nullptr)
        {
            f->payer = static_cast<uint8_t>(minter - k.tasks().begin() + 1);
            runs->push(&f->payer_node);
        }
        k.frame_runs.refs()[i] = 1; // the creator's own
        return k.frame_runs.handle_for(i);
    }

    bool frame_run_fill(int obj_handle, arch_phys_addr_t base, uint32_t pages)
    {
        FrameRun* const f = kernel().frame_runs.resolve(obj_handle);
        if (f == nullptr or f->pages != 0 or pages == 0)
        {
            return false;
        }
        f->base = base;
        f->pages = pages;
        return true;
    }

#endif

    bool obj_ref_inc(CapType type, int obj_handle, uint8_t rights)
    {
        uint8_t* refs = nullptr;
        uint8_t* holders = nullptr;
        uint8_t* handouts = nullptr;
        if (not ref_counters(type, obj_handle, rights, &refs, &holders, &handouts))
        {
            return true; // nothing to bump: not a refusal
        }
        // EVERY ceiling is tested before ANY counter moves: an endpoint left with
        // endpoint_refs bumped and a holder count not (or the reverse) would leak a
        // holder into the no-receiver answer that no close could ever take back.
        if (*refs == UINT8_MAX or (holders != nullptr and *holders == UINT8_MAX)
            or (handouts != nullptr and *handouts == UINT8_MAX))
        {
            return false;
        }
        (*refs)++;
        if (holders != nullptr)
        {
            (*holders)++;
        }
        if (handouts != nullptr)
        {
            (*handouts)++;
        }
        return true;
    }

    void obj_ref_undo(CapType type, int obj_handle, uint8_t rights)
    {
        uint8_t* refs = nullptr;
        uint8_t* holders = nullptr;
        uint8_t* handouts = nullptr;
        if (not ref_counters(type, obj_handle, rights, &refs, &holders, &handouts))
        {
            return;
        }
        // Never reaches 0: every caller undoes a bump taken on an object some LIVE cap
        // already named, so that cap holds the last reference. Hence no free-at-zero arm
        // and no close protocol here.
        KICKOS_ASSERT(*refs > 1);
        if (*refs > 0)
        {
            (*refs)--;
        }
        if (holders != nullptr and *holders > 0)
        {
            (*holders)--;
        }
        if (handouts != nullptr and *handouts > 0)
        {
            (*handouts)--;
        }
    }

    namespace
    {
        // The pools the holdings count, each the pool of one held kind.
        enum HeldPool : int
        {
            HELD_ENDPOINT,
            HELD_IRQ,
            HELD_NOTIFY,
            HELD_POOLS
        };

        constexpr BudgetKind HELD_KIND[HELD_POOLS] = {
            BudgetKind::ENDPOINTS, BudgetKind::IRQ_BINDINGS, BudgetKind::NOTIFICATIONS};

        // The held pool a capability of `type` names a slot of, -1 for none: a watch names the
        // notification it holds.
        constexpr int held_of(CapType type)
        {
            if (type == CapType::CAP_ENDPOINT)
            {
                return HELD_ENDPOINT;
            }
            if (type == CapType::CAP_IRQ)
            {
                return HELD_IRQ;
            }
            if (type == CapType::CAP_NOTIFY or type == CapType::CAP_WATCH)
            {
                return HELD_NOTIFY;
            }
            return -1;
        }

        // The held pool whose holdings `kind` counts.
        constexpr int held_of_kind(BudgetKind kind)
        {
            if (kind == BudgetKind::ENDPOINTS)
            {
                return HELD_ENDPOINT;
            }
            if (kind == BudgetKind::IRQ_BINDINGS)
            {
                return HELD_IRQ;
            }
            return HELD_NOTIFY;
        }

        static_assert(HELD_KIND[held_of(CapType::CAP_ENDPOINT)]
                              == cap_kind_budget(CapType::CAP_ENDPOINT)
                          and HELD_KIND[held_of(CapType::CAP_IRQ)]
                                  == cap_kind_budget(CapType::CAP_IRQ)
                          and HELD_KIND[held_of(CapType::CAP_NOTIFY)]
                                  == cap_kind_budget(CapType::CAP_NOTIFY),
                      "each held pool counts the budget its CapType's row in CAP_KINDS names");

        constexpr CapType HELD_TYPE[HELD_POOLS] = {CapType::CAP_ENDPOINT, CapType::CAP_IRQ,
                                                   CapType::CAP_NOTIFY};

        // One task's holdings: how many distinct slots of each held pool it holds, and
        // its budget of each, which is the whole of its ceiling.
        struct TaskObjectHolds
        {
            int count[HELD_POOLS];
            uint32_t budget[HELD_POOLS];
        };

        // The holdings mark of slot `slot` of held pool `k`. A mark is meaningful only for the
        // epoch that set it.
        uint16_t& held_mark(int k, int slot)
        {
            Kernel& kn = kernel();
            if (k == HELD_ENDPOINT)
            {
                return kn.endpoints.slot(slot)->hold_mark;
            }
            if (k == HELD_IRQ)
            {
                return kn.irq_bindings.slot(slot)->hold_mark;
            }
            return kn.notifies.slot(slot)->hold_mark;
        }

        // Counts slot `slot` of held pool `k` the first time this epoch reaches it, unless the
        // count is at the budget already: false then, and nothing is counted. A slot of -1 is
        // none, and counts nothing.
        bool stage_hold(int k, int slot, uint16_t epoch, TaskObjectHolds* h)
        {
            if (slot < 0)
            {
                return true;
            }
            uint16_t& mark = held_mark(k, slot);
            if (mark == epoch)
            {
                return true;
            }
            if (static_cast<uint32_t>(h->count[k]) >= h->budget[k])
            {
                return false;
            }
            mark = epoch;
            h->count[k]++;
            return true;
        }

        // A new epoch for one derivation, no mark of which any slot carries yet. The sweep
        // index wraps at the widest held pool, so it reaches each slot of every one within
        // 65534 epochs, fewer than the epoch takes to come round. O(1).
        uint16_t hold_epoch_begin()
        {
            Kernel& k = kernel();
            k.hold_epoch++;
            if (k.hold_epoch == 0)
            {
                k.hold_epoch = 1;
            }
            int const at = k.hold_sweep;
            bool wrap = true;
            for (int p = 0; p < HELD_POOLS; p++)
            {
                int const count = CAP_KINDS[static_cast<uint32_t>(HELD_TYPE[p])].pool->count;
                if (at < count)
                {
                    uint16_t& mark = held_mark(p, at);
                    if (mark != k.hold_epoch)
                    {
                        mark = 0;
                    }
                }
                if (at + 1 < count)
                {
                    wrap = false;
                }
            }
            k.hold_sweep = static_cast<uint16_t>(at + 1);
            if (wrap)
            {
                k.hold_sweep = 0;
            }
            return k.hold_epoch;
        }

        // Return the attached notification slot, or -1 for no attachment or an invalid handle.
        // index_of may require division; keep this off hot paths.
        int binding_notify_slot(int binding_handle)
        {
            Kernel& k = kernel();
            IrqBinding const* const b = k.irq_bindings.resolve(binding_handle);
            if (b == nullptr)
            {
                return -1;
            }
            return k.notifies.index_of(b->notify);
        }

        // Stages the slot a capability of `type` on `obj_handle` names, and for an IRQ binding the
        // notification attached to it. True for a type no held pool counts.
        bool stage_object(CapType type, int obj_handle, uint16_t epoch, TaskObjectHolds* h)
        {
            int const k = held_of(type);
            if (k < 0)
            {
                return true;
            }
            bool staged = stage_hold(k, cap_slot_live(type, obj_handle), epoch, h);
            if (k == HELD_IRQ)
            {
                staged = stage_hold(HELD_NOTIFY, binding_notify_slot(obj_handle), epoch, h)
                         and staged;
            }
            return staged;
        }

        // `t`'s budget of each held kind, its counts zeroed. Out of task_object_holds, whose
        // frame would otherwise sit above the declaration lookup on every admission chain.
        // Above one kernel core, first ends the charge of each binding whose retirement is over.
        __attribute__((noinline)) void holds_begin(Task const* t, TaskObjectHolds* out)
        {
#if KICKOS_KERNEL_CORES > 1
            irq_retire_drain();
#endif
            for (int k = 0; k < HELD_POOLS; k++)
            {
                out->count[k] = 0;
                out->budget[k] = task_budget(t, HELD_KIND[k]);
            }
        }

        // Count the task's objects from its table, each pool slot once however many references
        // keep it alive: IRQ bindings retain notifications after their capabilities close. Marks
        // with `epoch`, and counts each kind up to the budgets holds_begin seated in `out`. O(t's
        // capability slots).
        void task_object_holds(Task const* t, uint16_t epoch, TaskObjectHolds* out)
        {
            if (t == nullptr)
            {
                return;
            }
            for (uint32_t e = 0; e < t->caps.width; e++)
            {
                CapEntry const* const entry = cap_slot(t->caps.chunks, e);
                (void)stage_object(static_cast<CapType>(entry->type), cap_obj(*entry), epoch, out);
            }
#if KICKOS_KERNEL_CORES > 1
            // Each binding retiring at its record's charge, and the notification it still
            // raises into until its reclamation.
            Kernel& k = kernel();
            HeadList const* const retiring = task_irq_retiring(t);
            ListNode* n = nullptr;
            if (retiring != nullptr)
            {
                n = retiring->head;
            }
            for (; n != nullptr; n = n->next)
            {
                IrqBinding const* const b = KICKOS_CONTAINER_OF(n, IrqBinding, retiring);
                (void)stage_hold(HELD_IRQ, k.irq_bindings.index_of(b), epoch, out);
                (void)stage_hold(HELD_NOTIFY, k.notifies.index_of(b->notify), epoch, out);
            }
#endif
        }

    }

    uint32_t task_object_usage(Task const* t, BudgetKind kind)
    {
#if KICKOS_HAVE_ASPACE
        if (kind == BudgetKind::FRAME_RUNS or kind == BudgetKind::PAGES)
        {
            return run_usage(t, kind);
        }
#endif
        if (not held_budget(kind) or t == nullptr)
        {
            return 0;
        }
        TaskObjectHolds holds;
        holds_begin(t, &holds);
        task_object_holds(t, hold_epoch_begin(), &holds);
        // Counted up to the budget, which is all an admission needs: a task at its budget
        // takes nothing more.
        return static_cast<uint32_t>(holds.count[held_of_kind(kind)]);
    }

    // O(t's capability slots, plus its members, plus n).
    bool task_object_admit_grants(Task const* t, Thread* spawner, kos_cap_grant const* grants, int n)
    {
        if (t == nullptr or n <= 0)
        {
            return true; // No task budget, and nothing to check.
        }
        TaskObjectHolds holds;
        holds_begin(t, &holds);
        uint16_t const epoch = hold_epoch_begin();
        task_object_holds(t, epoch, &holds);
        for (int i = 0; i < n; i++)
        {
            // An IRQ grant also adds its attached notification to the destination's holds.
            CapEntry const& e = *cap_lookup(spawner, grants[i].source_cap);
            if (not stage_object(static_cast<CapType>(e.type), cap_obj(e), epoch, &holds))
            {
                return false;
            }
        }
        return true;
    }

    // O(the capability slots of every task, plus its members).
    bool task_object_admit_binding_notify(int binding_slot, int notify_handle)
    {
        Kernel& k = kernel();
        int const notify_slot = k.notifies.live_index(notify_handle);
        if (notify_slot < 0 or binding_slot < 0)
        {
            return true;
        }
        for (Task const& t : k.tasks())
        {
            if (t.caps.width == 0)
            {
                continue; // it holds no capability to the binding
            }
            TaskObjectHolds holds;
            holds_begin(&t, &holds);
            uint16_t const epoch = hold_epoch_begin();
            task_object_holds(&t, epoch, &holds);
            if (held_mark(HELD_IRQ, binding_slot) != epoch)
            {
                continue;
            }
            if (not stage_hold(HELD_NOTIFY, notify_slot, epoch, &holds))
            {
                return false;
            }
        }
        return true;
    }

    namespace
    {
        // The task's own standard output, else the system's, which the task serving the console has
        // not: its member would send to itself. noinline: inlined, it makes every other lookup save
        // more registers.
        __attribute__((noinline)) CapEntry* stdout_entry_of(Task const* t)
        {
            CapEntry* const own = own_stdout(t);
            if (own != nullptr)
            {
                return own;
            }
            CapEntry* const e = &cap_state().stdout_entry;
            if (e->type == static_cast<uint8_t>(CapType::CAP_EMPTY) or task_serves_console(t))
            {
                return nullptr;
            }
            return e;
        }
    }

    [[gnu::hot]]
    CapEntry* cap_lookup(Thread* c, uint32_t cap_handle)
    {
        if (c == nullptr)
        {
            return nullptr;
        }
        if (cap_handle == KOS_CAP_STDOUT)
        {
            return stdout_entry_of(c->task);
        }
        CapTable const& table = c->task->caps;
        uint32_t const idx = cap_handle & KCAP_INDEX_MASK;
        // Bounded by THIS task's run, not by the codec's index field: an encodable index past
        // the run must fail to resolve, never read a neighbouring run off the end of this
        // one. This is also the test that refuses KOS_CAP_AUTHORITY, whose index field is
        // the one value the capacity rule keeps out of every run.
        if (idx >= table.width)
        {
            return nullptr; // width 0 (no run) is caught here too: nothing is in range
        }
        CapEntry& e = *cap_slot(table.chunks, idx);
        if (e.type == static_cast<uint8_t>(CapType::CAP_EMPTY))
        {
            return nullptr;
        }
        uint32_t const cgen = cap_handle >> KCAP_INDEX_BITS;
        if (static_cast<uint32_t>(e.gen) != cgen)
        {
            return nullptr;
        }
        return &e;
    }

    [[gnu::hot]]
    uint32_t cap_obj_generation(CapType type, int obj_handle)
    {
        uint32_t const k = static_cast<uint32_t>(type);
        if (k >= static_cast<uint32_t>(CapType::CAP_KIND_MAX))
        {
            return 0;
        }
        uint32_t const raw = static_cast<uint32_t>(obj_handle);
        // No default: a source added to CapGen without its arm here fails -Wswitch.
        switch (CAP_KINDS[k].gen)
        {
        case CapGen::NONE:
        case CapGen::NO_OBJECT:
        case CapGen::PINNED:
        {
            return 0;
        }
        case CapGen::POOL:
        {
            SlotArrays const* const pool = CAP_KINDS[k].pool;
            uint32_t const index = handle_index(raw);
            if (index >= static_cast<uint32_t>(pool->count))
            {
                return 0;
            }
            return pool_local(pool->gen)[index];
        }
        case CapGen::DOMAIN:
        {
#if KICKOS_HAVE_ASPACE
            Domain const* const d = domain_resolve(obj_handle);
            if (d != nullptr)
            {
                return d->generation;
            }
#endif
            return 0;
        }
        }
        return 0;
    }

    bool cap_obj_live(CapEntry const& e)
    {
        if (cap_obj_generation(static_cast<CapType>(e.type), e.obj) == e.obj_gen)
        {
            return true;
        }
        // A PINNED entry's obj_gen holds its watch-list links instead.
        return e.type < static_cast<uint8_t>(CapType::CAP_KIND_MAX)
               and CAP_KINDS[e.type].gen == CapGen::PINNED;
    }

    int cap_obj(CapEntry const& e)
    {
        if (not cap_obj_live(e))
        {
            return -1;
        }
        return e.obj;
    }

    [[gnu::hot]]
    void* cap_resolve_e(Thread* c, uint32_t cap_handle, CapType want, uint8_t need, int* err)
    {
        KICKOS_ASSERT_EXCLUSION_HELD();
        *err = KOS_EBADF; // bad index / empty / stale cap-gen / wrong type / stale object
        CapEntry* e = cap_lookup(c, cap_handle);
        if (e == nullptr)
        {
            return nullptr;
        }
        if (e->type != static_cast<uint8_t>(want))
        {
            return nullptr;
        }
        if ((e->rights & need) != need)
        {
            *err = KOS_EACCES; // named a valid cap but it lacks a required right
            return nullptr;
        }
        // The generation the install recorded refuses a slot freed or reused since. A stale
        // object (freed under a still-live cap) stays EBADF (set above).
        void* p = nullptr;
        if (want == CapType::CAP_ENDPOINT)
        {
            p = kernel().endpoints.resolve_at(e->obj, e->obj_gen);
        }
        else if (want == CapType::CAP_IRQ)
        {
            p = kernel().irq_bindings.resolve_at(e->obj, e->obj_gen);
        }
        else if (want == CapType::CAP_NOTIFY)
        {
            p = kernel().notifies.resolve_at(e->obj, e->obj_gen);
        }
#if KICKOS_HAVE_ASPACE
        else if (want == CapType::CAP_FRAME)
        {
            p = kernel().frame_runs.resolve_at(e->obj, e->obj_gen);
        }
        else if (want == CapType::CAP_ASPACE)
        {
            Domain* const d = domain_resolve(e->obj);
            if (d != nullptr and d->generation == e->obj_gen)
            {
                p = d;
            }
        }
#endif
        if (p != nullptr)
        {
            *err = 0;
        }
        return p;
    }

    bool cap_check_authority(Thread* c, uint32_t need)
    {
        if (c == nullptr or c->task == nullptr)
        {
            return false; // no caller context: refuse rather than assume the kernel
        }
        return (c->task->authority & need) == need;
    }

    void cap_seat_authority(Task* t, uint32_t auth)
    {
        // Mask to AUTH_* bits, so a caller cannot seat a bit no gate reads.
        t->authority = auth & CAP_AUTH_ALL;
    }

    int cap_narrow(Thread* c, uint32_t cap_handle, uint32_t mask, Held held)
    {
        if (cap_handle == KOS_CAP_AUTHORITY)
        {
            uint32_t const held_bits = c->task->authority;
            if (held_bits == 0)
            {
                return -KOS_EBADF; // nothing to give up
            }
            c->task->authority = held_bits & mask;
            return 0;
        }
        CapEntry* const e = cap_lookup(c, cap_handle);
        if (e == nullptr)
        {
            return -KOS_EBADF;
        }
        if ((cap_handle & KCAP_INDEX_MASK) < KICKOS_CAP_FIRST_DYNAMIC)
        {
            return -KOS_EPERM; // the kernel's seat
        }
        uint8_t const kept = static_cast<uint8_t>(e->rights & mask);
        uint8_t const dropped = static_cast<uint8_t>(e->rights & ~kept);
        e->rights = kept;
        // An endpoint counts its receivers and its handout holders by right, and a notification its
        // waiters' capabilities, so a right given up here leaves them as a close of a cap carrying
        // it would.
        Thread* top = nullptr;
        if (static_cast<CapType>(e->type) == CapType::CAP_ENDPOINT and dropped != 0)
        {
            endpoint_rights_dropped(c->task, cap_obj(*e), dropped, &top, held);
        }
        if (static_cast<CapType>(e->type) == CapType::CAP_NOTIFY and (dropped & CAP_WAIT) != 0)
        {
            notify_wait_dropped(cap_obj(*e), &top, held);
        }
        sched::resched_after_lend(top, held);
        return 0;
    }

    void cap_console_reset()
    {
        Endpoint* const ep = cap_console_endpoint();
        if (ep != nullptr)
        {
            ep->console = EP_CONSOLE_NONE;
        }
        cap_state().stdout_entry.type = static_cast<uint8_t>(CapType::CAP_EMPTY);
        cap_state().stdout_before.type = static_cast<uint8_t>(CapType::CAP_EMPTY);
    }

    CapEntry** cap_directory(int slot)
    {
        return pool_local(kickos_kernel_pools.cap_dirs)
               + static_cast<size_t>(slot) * kickos_kernel_pools.cap_dir_length;
    }

    uint32_t cap_dir_length()
    {
        return kickos_kernel_pools.cap_dir_length;
    }

    void cap_slab_init()
    {
        CapEntry* const chunks = pool_local(kickos_kernel_pools.cap_chunks);
        cap_state().free_chunks.head = nullptr;
        // Push in reverse so the list comes out in address order and a first attach is
        // deterministic across boots.
        for (uint32_t c = kickos_kernel_pools.cap_chunk_count; c > 0; c--)
        {
            cap_state().free_chunks.push(&chunks[(c - 1) * KCAP_CHUNK_SLOTS]);
        }
    }

    bool cap_table_attach(CapTable* t, CapEntry** dir, uint32_t width)
    {
        *t = CapTable{};
        uint32_t const length = cap_dir_length();
        uint32_t const chunks = kcap_chunks_for(width);
        KICKOS_ASSERT(width >= KICKOS_CAP_FIRST_DYNAMIC and width <= KCAP_WIDTH_CEILING
                      and chunks <= length);
        if (not cap_state().free_chunks.take(dir, chunks, length))
        {
            return false;
        }
        // CAP_EMPTY is 0 and so is a fresh cap-gen, so a zeroed chunk is an empty table.
        // Required, not tidiness: take() left its own free-list link in entry 0.
        for (uint32_t i = 0; i < chunks; i++)
        {
            kmemset(dir[i], 0, KCAP_CHUNK_SLOTS * sizeof(CapEntry));
        }
        // KCAP_INVALID is this slot at generation 0.
        cap_slot(dir, KCAP_STDOUT_INDEX)->gen = 1;
        t->chunks = dir;
        // The list stops at the width, so the chunk-rounded tail stays out of it: an index the
        // tail could hand out is one cap_install would refuse.
        t->free_head = cap_run_free_build(dir, width);
        t->width = static_cast<uint8_t>(width);
        return true;
    }

    void cap_table_detach(CapTable* t)
    {
        if (t->chunks != nullptr)
        {
            cap_state().free_chunks.give(t->chunks, cap_dir_length());
        }
        *t = CapTable{};
    }

    [[gnu::hot]]
    bool cap_slot_vacant(CapTable const& t, int index)
    {
        if (index < 0 or index >= static_cast<int>(t.width))
        {
            return false;
        }
        return cap_slot(t.chunks, static_cast<uint32_t>(index))->type
               == static_cast<uint8_t>(CapType::CAP_EMPTY);
    }

    [[gnu::hot]]
    CapEntry* cap_install_at(CapTable* t, int index, int obj_handle, CapType type, uint8_t rights,
                             uint32_t badge)
    {
        // A live entry is not in the free list, so overwriting one would strand its reference
        // AND unlink a slot the list never held.
        KICKOS_ASSERT(cap_slot_vacant(*t, index));
        CapEntry& e = *cap_slot(t->chunks, static_cast<uint32_t>(index));
        cap_run_free_unlink(t->chunks, static_cast<uint32_t>(index), &t->free_head);
        e.obj = obj_handle;
        e.obj_gen = cap_obj_generation(type, obj_handle);
        e.type = static_cast<uint8_t>(type);
        e.rights = rights;
        // A released entry keeps the badge its last occupant left, so it is SEATED here and never
        // inherited: an unbadged install has to say so.
        cap_badge_seat(&e, badge);
        if (type == CapType::CAP_IRQ)
        {
            t->irq_live++;
        }
        return &e;
    }

    int cap_install(Thread* c, int obj_handle, CapType type, uint8_t rights, uint32_t* out_cap)
    {
        *out_cap = KCAP_INVALID;
        CapTable* const t = &c->task->caps;
        uint32_t const index = cap_run_peek_free(t->free_head);
        if (index == KCAP_NO_SLOT)
        {
            return -KOS_EMFILE;
        }
        CapEntry const* const e =
            cap_install_at(t, static_cast<int>(index), obj_handle, type, rights,
                           KCAP_BADGE_NONE);
        *out_cap = (static_cast<uint32_t>(e->gen) << KCAP_INDEX_BITS) | index;
        return 0;
    }

    int cap_install_copy(Thread* c, int obj_handle, CapType type, uint8_t rights, uint32_t badge,
                         uint32_t* out_cap)
    {
        // The reference comes BEFORE the slot: a refused bump must leave no capability.
        if (not obj_ref_inc(type, obj_handle, rights))
        {
            return -KOS_EOVERFLOW;
        }
        int const rc = cap_install(c, obj_handle, type, rights, out_cap);
        if (rc != 0)
        {
            obj_ref_undo(type, obj_handle, rights);
            return rc;
        }
        cap_badge_seat(cap_slot(c->task->caps.chunks, *out_cap & KCAP_INDEX_MASK), badge);
        return 0;
    }

    [[gnu::hot]]
    void cap_slot_vacate(CapTable* t, uint32_t index, CapEntry* e)
    {
        if (e->type == static_cast<uint8_t>(CapType::CAP_IRQ))
        {
            KICKOS_DEBUG_ASSERT(t->irq_live > 0);
            t->irq_live--;
        }
        e->gen++;
        e->type = static_cast<uint8_t>(CapType::CAP_EMPTY);
        e->rights = 0;
        cap_run_free_release(t->chunks, index, e, &t->free_head);
    }

    namespace
    {
        // Release ONE live entry of `t`'s table, emptied first, the handle stale from there on. No
        // switch: the highest thread readied, or null, for the caller's sched::resched_after_lend.
        [[nodiscard]] Thread* entry_drop(Task* t, uint32_t index, CapEntry* e, Held held)
        {
            CapEntry detached = *e;
            cap_slot_vacate(&t->caps, index, e);
            Thread* top = nullptr;
            obj_release_protocol(t, detached, &top, held);
            obj_ref_drop(detached, held);
            return top;
        }

        // entry_drop, and the switch last: a sibling that runs meanwhile finds the slot free, and a
        // caller slain there leaves nothing undone.
        void entry_release(Task* t, uint32_t index, CapEntry* e, Held held)
        {
            sched::resched_after_lend(entry_drop(t, index, e, held), held);
        }
    }

    int handle_close(Thread* c, uint32_t cap_handle, Held held)
    {
        CapEntry* e = cap_lookup(c, cap_handle);
        if (e == nullptr)
        {
            return -KOS_EBADF;
        }
        if ((cap_handle & KCAP_INDEX_MASK) < KICKOS_CAP_FIRST_DYNAMIC)
        {
            return -KOS_EPERM; // the kernel's seat
        }
        entry_release(c->task, cap_handle & KCAP_INDEX_MASK, e, held);
        return 0;
    }

    bool cap_teardown_active()
    {
        return cap_state().teardown_depth > 0;
    }

    namespace
    {
        // Dying `c` leaves up to a chunk of the endpoints it serves: false where it serves none any
        // more. The callers still queued there wait for the next thread to receive. Caller holds
        // IrqLock.
        bool served_leave_chunk(Thread* c)
        {
            for (int n = 0; n < KCAP_TEARDOWN_CHUNK; n++)
            {
                Endpoint* const ep = kernel().endpoints.at(ep_served_index(c->served_head));
                if (ep == nullptr)
                {
                    return false;
                }
                endpoint_server_clear(ep);
            }
            return true;
        }

        // Answers one of the callers dying server `c` still owes a reply: -KOS_EPIPE, or to one in
        // ANOTHER kernel the empty reply, the wire carrying no errno. False where none is left. `c`
        // takes no recompute, having only the rest of its own sweep left.
        bool reply_orphan_one(Thread* c, Held held)
        {
            Thread* const caller = thread_of(c->reply_waiters.head);
            if (caller != nullptr)
            {
                reply_donor_unpark(caller);
                caller->call_state = CALL_NONE;
                caller->wait_result = -KOS_EPIPE;
                sched::wake(caller, held);
                return true;
            }
#if KICKOS_AMP_NODE
            uint32_t const record = amp::inbound_owed_by(reply_who(c->call_id));
            if (record != amp::FAR_RECORD_NONE)
            {
                amp::inbound_reply(record, nullptr, 0u);
                return true;
            }
#endif
            return false;
        }
    }

#if KICKOS_KERNEL_CORES > 1
    Task const* cap_drop_payer()
    {
        if (cap_state().sweep_payer != nullptr)
        {
            return cap_state().sweep_payer;
        }
        Thread const* const c = sched::current();
        if (c == nullptr)
        {
            return nullptr;
        }
        return c->task;
    }

    namespace
    {
        // Seats `payer` as cap_drop_payer's answer for one locked section of a sweep, and
        // puts back what it found at the section's end.
        struct SweepPayer
        {
            Task const* outer;

            explicit SweepPayer(Task const* payer) : outer(cap_state().sweep_payer)
            {
                cap_state().sweep_payer = payer;
            }
            ~SweepPayer()
            {
                cap_state().sweep_payer = outer;
            }
        };
    }
#endif

    void cap_teardown(Thread* c, Task* emptied)
    {
        KICKOS_ASSERT(c->dying);
#if KICKOS_KERNEL_CORES > 1 && KICKOS_DEBUG
        KICKOS_DEBUG_ASSERT(klock_depth() == 0);
#endif
        uint32_t cap_end = 0;
        if (emptied != nullptr)
        {
            cap_end = emptied->caps.width;
        }
        bool serving = false;
        {
            IrqLock lock;
#if KICKOS_KERNEL_CORES > 1
            SweepPayer const paying(emptied);
#endif
            cap_state().teardown_depth++;
#if KICKOS_AMP_NODE
            // Every exit, the slay exit included, reaches here and never the landing.
            if (c->far_hold != 0u)
            {
                amp::hold_release(c->far_hold - 1u);
                c->far_hold = 0u;
            }
            // A thread a far slot wake readied may die before it publishes into that slot.
            endpoint_far_send_relay(lock);
#endif
            // Release IRQ lines before the first teardown gap so supervisors can
            // claim them after an EPIPE wake. Keep this pass under one lock; both
            // console reclaim paths rely on it, so no scheduler pass here: a line's release
            // readies nobody. irq_live skips scanning non-IRQ tables.
            if (cap_end != 0 and emptied->caps.irq_live != 0)
            {
                for (uint32_t k = 0; k < cap_end; k++)
                {
                    CapEntry* const e = cap_slot(emptied->caps.chunks, k);
                    if (e->type == static_cast<uint8_t>(CapType::CAP_IRQ))
                    {
                        (void)entry_drop(emptied, k, e, lock);
                    }
                }
            }
#if KICKOS_DEBUG
            // The other direction, and the only one the count cannot catch itself: an install
            // site that forgot to count leaves a line held past the first gap.
            for (uint32_t k = 0; k < cap_end; k++)
            {
                KICKOS_DEBUG_ASSERT(cap_slot(emptied->caps.chunks, k)->type
                                    != static_cast<uint8_t>(CapType::CAP_IRQ));
            }
#endif
            serving = served_leave_chunk(c);
        }
        // Ahead of the table, so no release there meets an endpoint that names `c`.
        while (serving)
        {
            IrqLock lock;
            serving = served_leave_chunk(c);
        }
        uint32_t i = 0;
        while (i < cap_end)
        {
            IrqLock lock; // released at the bottom of every chunk: that is the point
            Thread* top = nullptr;
            {
#if KICKOS_KERNEL_CORES > 1
                SweepPayer const paying(emptied);
#endif
                for (int n = 0; n < KCAP_TEARDOWN_CHUNK and i < cap_end; n++, i++)
                {
                    CapEntry* const e = cap_slot(emptied->caps.chunks, i);
                    if (e->type == static_cast<uint8_t>(CapType::CAP_EMPTY))
                    {
                        continue;
                    }
                    Thread* const readied = entry_drop(emptied, i, e, lock);
                    if (readied != nullptr)
                    {
                        sched::keep_top(readied, &top, lock);
                    }
                }
            }
            // Past the payer: what runs meanwhile pays for its own releases.
            sched::resched_after_lend(top, lock);
        }
        while (true)
        {
            IrqLock lock;
            int answered = 0;
            while (answered < KCAP_TEARDOWN_CHUNK and reply_orphan_one(c, lock))
            {
                answered++;
            }
            if (answered == KCAP_TEARDOWN_CHUNK)
            {
                continue;
            }
            if (cap_end != 0)
            {
#if KICKOS_DEBUG
                for (uint32_t k = 0; k < cap_end; k++)
                {
                    KICKOS_DEBUG_ASSERT(cap_slot(emptied->caps.chunks, k)->type
                                        == static_cast<uint8_t>(CapType::CAP_EMPTY));
                }
#endif
                KICKOS_ASSERT(emptied->caps.irq_live == 0);
                cap_table_detach(&emptied->caps);
            }
            KICKOS_ASSERT(c->reply_waiters.empty());
            KICKOS_ASSERT(c->served_head == EP_SERVED_NONE);
            cap_state().teardown_depth--;
            return;
        }
    }

    namespace
    {
        // Every task's standard output on endpoint `obj`, the entry's reference already taken.
        void stdout_entry_seat(int obj)
        {
            CapEntry& e = cap_state().stdout_entry;
            e.obj = obj;
            e.obj_gen = cap_obj_generation(CapType::CAP_ENDPOINT, obj);
            e.type = static_cast<uint8_t>(CapType::CAP_ENDPOINT);
            e.rights = CAP_SIGNAL;
            cap_badge_seat(&e, KOS_RIGHT_WRITE);
        }

        bool entry_empty(CapEntry const& e)
        {
            return e.type == static_cast<uint8_t>(CapType::CAP_EMPTY);
        }

        // The endpoint of this node `e` names, or null.
        Endpoint* entry_endpoint(CapEntry const& e)
        {
            if (entry_empty(e))
            {
                return nullptr;
            }
            Endpoint* const ep = kernel().endpoints.resolve(e.obj);
            if (endpoint_is_far(ep))
            {
                return nullptr;
            }
            return ep;
        }

        // What waits on `ep` handed over, the highest thread readied kept in `*top`.
        void pair_waiting(Endpoint* ep, Thread** top, Held held)
        {
            Thread* const t = endpoint_pair_waiting(ep, held);
            if (t != nullptr)
            {
                sched::keep_top(t, top, held);
            }
        }
    }

    bool cap_stdout_far_seat(int obj, Held)
    {
        if (not obj_ref_inc(CapType::CAP_ENDPOINT, obj, 0))
        {
            return false;
        }
        stdout_entry_seat(obj);
        return true;
    }

    bool cap_console_publish(int obj_handle, Held)
    {
        if (not obj_ref_inc(CapType::CAP_ENDPOINT, obj_handle, 0))
        {
            return false;
        }
        CapState& st = cap_state();
        st.stdout_before = st.stdout_entry;
        Endpoint* const old = entry_endpoint(st.stdout_before);
        if (old != nullptr and old->console == EP_CONSOLE_ENDED)
        {
            old->console = EP_CONSOLE_HELD;
        }
        stdout_entry_seat(obj_handle);
        // No task serves it until a create starts one.
        Endpoint* const ep = cap_console_endpoint();
        if (ep != nullptr)
        {
            ep->console = EP_CONSOLE_ENDED;
        }
        return true;
    }

    int cap_console_publish_through(CapEntry* e, Held held)
    {
        Endpoint* const ep = kernel().endpoints.resolve(cap_obj(*e));
        if (ep == nullptr)
        {
            return -KOS_EBADF;
        }
        if ((e->rights & CAP_HANDOUT) == 0)
        {
            return -KOS_EACCES;
        }
        if (console_handover_refused() != 0 or console_window_held())
        {
            return -KOS_EBUSY;
        }
        bool const seat = (e->rights & CAP_WAIT) == 0;
        if (seat and ep->recv_holders == UINT8_MAX)
        {
            return -KOS_EOVERFLOW;
        }
        if (not cap_console_publish(e->obj, held))
        {
            return -KOS_EOVERFLOW;
        }
        if (seat)
        {
            e->rights = static_cast<uint8_t>(e->rights | CAP_WAIT);
            ep->recv_holders++;
        }
        return 0;
    }

    bool cap_console_is(int obj_handle)
    {
        CapEntry const& e = cap_state().stdout_entry;
        return not entry_empty(e) and e.obj == obj_handle;
    }

    Thread* cap_stdout_restore(bool served, Held held)
    {
        CapState& st = cap_state();
        CapEntry const left = st.stdout_entry;
        st.stdout_entry = st.stdout_before;
        st.stdout_before = CapEntry{};
        Endpoint* const from = entry_endpoint(left);
        Endpoint* const to = cap_console_endpoint();
        Thread* top = nullptr;
        if (from != nullptr and from != to)
        {
            from->console = EP_CONSOLE_NONE;
            stdout_senders_back(from, to, &top, held);
            pair_waiting(from, &top, held);
        }
        if (to != nullptr)
        {
            to->console = EP_CONSOLE_HELD;
            if (served)
            {
                to->console = EP_CONSOLE_SERVED;
                pair_waiting(to, &top, held);
            }
        }
        obj_ref_drop(left, held);
        Thread* const back = cap_console_back(held);
        if (back != nullptr)
        {
            sched::keep_top(back, &top, held);
        }
        return top;
    }

    Thread* cap_console_taken(Held held)
    {
        CapEntry const prior = cap_state().stdout_before;
        cap_state().stdout_before = CapEntry{};
        Endpoint* const old = entry_endpoint(prior);
        Endpoint* const ep = cap_console_endpoint();
        Thread* top = nullptr;
        if (old != nullptr and ep != nullptr and old != ep)
        {
            old->console = EP_CONSOLE_NONE;
            senders_move(old, ep, held);
            if (not endpoint_servable(old))
            {
                endpoint_dead(old, &top, held);
            }
            pair_waiting(old, &top, held);
        }
        if (not entry_empty(prior))
        {
            obj_ref_drop(prior, held);
        }
        return top;
    }

    Thread* cap_console_serve(Held held)
    {
        Endpoint* const ep = cap_console_endpoint();
        if (ep == nullptr)
        {
            return nullptr;
        }
        ep->console = EP_CONSOLE_SERVED;
        return endpoint_pair_waiting(ep, held);
    }

    Thread* cap_console_task_ended(Held held)
    {
        Endpoint* ep = cap_console_endpoint();
        // During a hand-over the task served what standard output named before it.
        CapEntry const& before = cap_state().stdout_before;
        if (not entry_empty(before))
        {
            ep = entry_endpoint(before);
        }
        if (ep != nullptr)
        {
            ep->console = EP_CONSOLE_HELD;
        }
        console_note_driver_death();
        console_on_driver_death();
        return cap_console_back(held);
    }

    Thread* cap_console_back(Held held)
    {
        Endpoint* const ep = cap_console_endpoint();
        if (ep == nullptr or ep->console != EP_CONSOLE_HELD or console_users_admitted() == 0)
        {
            return nullptr;
        }
        ep->console = EP_CONSOLE_ENDED;
        Thread* top = nullptr;
        if (not endpoint_servable(ep))
        {
            endpoint_dead(ep, &top, held);
        }
        return top;
    }

    Endpoint* cap_console_endpoint()
    {
        return entry_endpoint(cap_state().stdout_entry);
    }
}
