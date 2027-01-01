// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// kos_task_create over a driver's declaration and kos_console_publish ahead of a console driver's:
// the driver holds the lines and windows its creator passes, the declaration says which authority
// that asks, a console driver starts only for the thread that handed the console over, and a
// refusal at each step leaves what the step before it left.

#include "../common/seam_pools.h"
#include "../common/watch_lists.h"

#include <kickos/cap.h>
#include <kickos/instance.h>
#include <kickos/irq.h>
#include <kickos/irqlock.h>
#include <kickos/kernel.h>
#include <kickos/notify.h>
#include <kickos/sched.h>
#include <kickos/task.h>
#include <kickos/thread.h>
#include <kickos/watch.h>

#include <kickos/sys/image.h>

#include <stddef.h>
#include <string.h>

#include "kseam_test.h"
#include "region_seam.h"
#include "create_args.h"
#include "stub_seam.h"
#include "syscall_internal.h"

namespace
{
    uint32_t watch_spec(uint32_t kind, uint32_t events)
    {
        return (kind << KOS_WATCH_KIND_SHIFT) | events;
    }

    constexpr uint8_t PRIO_ROOT = 8;
    constexpr uint8_t PRIO_DRIVER = 6;
    constexpr uint16_t LINE = 5;

    // The declarations, their grants and their names, one object as the composer emits it.
    struct Decls
    {
        kos_task_decl decl[3];
        kos_decl_grant grant[2];
        char names[16];
    };

    constexpr uint32_t name_at(uint32_t at)
    {
        return static_cast<uint32_t>(offsetof(Decls, names)) + at;
    }

    constexpr uint32_t grant_at(uint32_t k)
    {
        return static_cast<uint32_t>(offsetof(Decls, grant) + k * sizeof(kos_decl_grant));
    }

    // drv, a driver the init starts, declaring one line; peer, an on-request task declaring a line;
    // con, an on-request console driver served through its first delegated capability.
    Decls const CONTROL = {
        {
            {name_at(0), grant_at(0), 0u, 0u, 0u, 1u, 0u, PRIO_DRIVER, PRIO_DRIVER, 0u, KICKOS_SEAM_DECL_BUDGETS},
            {name_at(4), grant_at(1), 0u, 0u, 1024u, 1u, KOS_DECL_ON_REQUEST, PRIO_DRIVER, PRIO_DRIVER, 0u, KICKOS_SEAM_DECL_BUDGETS},
            {name_at(9), grant_at(2), 0u, 0u, 1024u, 0u, KOS_DECL_ON_REQUEST | KOS_DECL_CONSOLE,
             PRIO_DRIVER, PRIO_DRIVER, 1u, KICKOS_SEAM_DECL_BUDGETS},
        },
        {
            {KOS_DECL_LINE, 0u, LINE, 0u, 0u, 0u, 0u},
            {KOS_DECL_LINE, 0u, LINE + 1u, 0u, 0u, 0u, 0u},
        },
        "drv\0peer\0con",
    };
    Decls g_decls;

    void decl_entry(void*) {}

    // What a create names, in a region its caller holds.
    struct alignas(kickos::testfix::REGION_MIN) Block
    {
        kos_task_params p;
        kos_cap_grant caps[2];
        kos_window window;
        uintptr_t args[8];
        uint32_t out;
    };
    Block g_block;
}

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            // What the creator's first switch saw: whether there was one, and the console task's
            // entry thread not yet started.
            bool g_switched = false;
            bool g_saw_pending = false;
            Thread* g_creator = nullptr;

            bool console_entry_pending()
            {
                IrqLock lock;
                for (Thread const& th : kernel().threads.all())
                {
                    if (th.task_role == TASK_ROLE_ENTRY and th.task != nullptr
                        and task_decl_of(th.task) == 2 and th.state == ThreadState::INACTIVE)
                    {
                        return true;
                    }
                }
                return false;
            }

            int handle_close_now(Thread* c, uint32_t cap)
            {
                IrqLock lock;
                return handle_close(c, cap, lock);
            }

            // The creator's resume is claimed by a slay, as a switch into it redirects it.
            void slay_the_creator()
            {
                g_switched = true;
                g_saw_pending = console_entry_pending();
                kernel().current(kickos_kernel_core()) = g_creator;
                (void)thread_cancel_escalate(g_creator, CANCEL_SLAY);
                kickos_thread_slay_exit(nullptr);
            }

            // The create g_block states, with an empty argv.
            int create_block(uint32_t decl)
            {
                char const* const none[] = {nullptr};
                uint32_t const lens = pack_argv(none, g_block.args);
                return task_create_call(decl, reinterpret_cast<uintptr_t>(&g_block.p),
                                        reinterpret_cast<uintptr_t>(&g_block.out),
                                        reinterpret_cast<uintptr_t>(g_block.args), lens);
            }

            // Slain at its first switch, into a thread that waits on the console.
            void create_con()
            {
                run_at_next_switch(slay_the_creator);
                (void)create_block(decl_named("con"));
            }

            class DriverCreate : public KSeam
            {
              protected:
                void SetUp() override
                {
                    KSeam::SetUp();
                    g_arena_used = 0;
                    g_decls = CONTROL;
                    declare(g_decls.decl, 3);
                    decl_start(reinterpret_cast<uintptr_t>(&decl_entry));
                    g_block = {};
                    g_switched = false;
                    g_saw_pending = false;
                }

                // The init, root's thread, holding `authority` and a notification.
                void root(uint32_t authority)
                {
                    Kernel& k = kernel();
                    Thread* const c = creator(0, authority);
                    ASSERT_TRUE(k.threads.is_root(c));
                    k.current(kickos_kernel_core()) = c;
                    ASSERT_EQ(notify_create(c, &note_), 0);
                    g_block.caps[0] = {note_, KOS_CAP_WAIT | KOS_CAP_SIGNAL | KOS_CAP_TRANSFER};
                    g_block.p.caps = g_block.caps;
                    g_block.p.cap_count = 1;
                }

                // A thread of root's task in pool slot `slot`, holding `authority` and g_block.
                Thread* creator(int slot, uint32_t authority)
                {
                    Thread* const c = seat_pool(slot, PRIO_ROOT);
                    if (task_ == nullptr)
                    {
                        task_ = task(0);
                    }
                    join_task(c, task_);
                    attach_caps(c, KICKOS_SEAM_CAP_WIDTH);
                    testfix::seat_authority(c, authority);
                    EXPECT_TRUE(c->task->set.add(reinterpret_cast<uintptr_t>(&g_block), sizeof(g_block),
                                           ARCH_MPU_R | ARCH_MPU_W));
                    return c;
                }

                int create(char const* instance, kos_task_t* out)
                {
                    g_block.out = KOS_TASK_NONE;
                    int const rc = create_block(decl_named(instance));
                    *out = g_block.out;
                    return rc;
                }

                Thread* entry_of(kos_task_t h)
                {
                    IrqLock lock;
                    Task* const t = task_resolve(h);
                    for (Thread& th : kernel().threads.all())
                    {
                        if (t != nullptr and th.task == t and th.task_role == kickos::TASK_ROLE_ENTRY)
                        {
                            return &th;
                        }
                    }
                    return nullptr;
                }

                void refused(char const* instance, int rc, char const* what)
                {
                    uint32_t const holds = kernel().task_holds;
                    kos_task_t h = KOS_TASK_NONE;
                    EXPECT_EQ(create(instance, &h), rc) << what;
                    EXPECT_EQ(h, KOS_TASK_NONE) << what;
                    EXPECT_EQ(kernel().task_holds, holds) << what << ": a refused create spent a task";
                }

                // The endpoint the console declaration names ready, seated with `rights` as the
                // creator's capability at the first delegated position.
                void console_endpoint(uint8_t rights)
                {
                    Kernel& k = kernel();
                    Thread* const c = sched::current();
                    Endpoint* const ep = endpoint();
                    int const handle = k.endpoints.handle_for(k.endpoints.index_of(ep));
                    // A closed slot's index names it no more.
                    uint32_t const at = KICKOS_CAP_FIRST_DYNAMIC + 4u + endpoints_;
                    endpoints_++;
                    ASSERT_NE(cap_install_at(&c->task->caps, at, handle, CapType::CAP_ENDPOINT, rights, KCAP_BADGE_NONE),
                              nullptr);
                    ASSERT_TRUE(obj_ref_inc(CapType::CAP_ENDPOINT, handle, rights));
                    g_block.caps[0] = {at, rights};
                }

                // That capability again, holding `rights`.
                void console_endpoint_again(uint8_t rights)
                {
                    ASSERT_EQ(handle_close_now(sched::current(), g_block.caps[0].source_cap), 0);
                    console_endpoint(rights);
                }

                // The console endpoint, its slot taken and freed until the top bit of its
                // generation is set, so its handle is negative.
                void console_endpoint_negative(uint8_t rights)
                {
                    Kernel& k = kernel();
                    Endpoint* const ep = endpoint();
                    int const slot = k.endpoints.index_of(ep);
                    int others[KICKOS_SEAM_ENDPOINTS];
                    int n = 0;
                    while (true)
                    {
                        int const i = k.endpoints.alloc(nullptr);
                        if (i < 0)
                        {
                            break;
                        }
                        others[n++] = i;
                    }
                    k.endpoints.free(k.endpoints.handle_for(slot));
                    for (uint32_t i = 1; i < 0x8000u; i++)
                    {
                        ASSERT_EQ(k.endpoints.alloc(nullptr), slot);
                        k.endpoints.free(k.endpoints.handle_for(slot));
                    }
                    console_endpoint(rights);
                    for (int i = 0; i < n; i++)
                    {
                        k.endpoints.free(k.endpoints.handle_for(others[i]));
                    }
                    ASSERT_LT(cap_lookup(sched::current(), g_block.caps[0].source_cap)->obj, 0)
                        << "fixture: the handle is not negative";
                }

                // The entry thread a refused create left behind, slain, and none other.
                Thread* slain_entry()
                {
                    Thread* found = nullptr;
                    for (Thread& th : kernel().threads.all())
                    {
                        if (th.task_role == kickos::TASK_ROLE_ENTRY and th.task != nullptr
                            and th.cancel_kind == CANCEL_SLAY)
                        {
                            EXPECT_EQ(found, nullptr) << "two slain entry threads";
                            found = &th;
                        }
                    }
                    return found;
                }

                // Runs `t` to its exit, the creator current again after.
                void end(Thread* t)
                {
                    Thread* const c = sched::current();
                    kernel().current(kickos_kernel_core()) = t;
                    run_exit(0);
                    kernel().current(kickos_kernel_core()) = c;
                }

                // A thread above the creator, parked on the console.
                void console_waiter()
                {
                    g_creator = sched::current();
                    Thread* const w = seat_pool(4, PRIO_ROOT + 1);
                    join_task(w, task(1));
                    detach_ready(w);
                    seat_blocked(w);
                    w->wait_kind = WAIT_CONSOLE;
                }

                int publish()
                {
                    return console_publish_call(g_block.caps[0].source_cap);
                }

                uint32_t note_ = KCAP_INVALID;
                Task* task_ = nullptr;
                uint32_t endpoints_ = 0;
            };
        }

        // A driver is any program to the kernel: its lines and windows are what its creator passes.
        TEST_F(DriverCreate, a_driver_holds_the_line_and_the_window_its_creator_passes)
        {
            root(AUTH_TASKS | AUTH_IRQ | AUTH_MEMORY);
            Thread* const c = sched::current();
            uint32_t line = KCAP_INVALID;
            ASSERT_EQ(irq_claim(c, LINE, 0, &line), 0);
            uint32_t bit = KCAP_INVALID;
            ASSERT_EQ(notify_badge(c, note_, 0u, &bit), 0);
            ASSERT_EQ(watch_call(c, watch_spec(KOS_WATCH_IRQ, KOS_IRQ_FIRED), line, bit, nullptr), 0);
            g_block.caps[1] = {line, KOS_CAP_WAIT | KOS_CAP_SIGNAL | KOS_CAP_TRANSFER};
            g_block.p.cap_count = 2;
            g_block.window = {reinterpret_cast<void*>(STUB_DEVICE_BASE), 0x100u, 0u, KOS_WINDOW_DEVICE, 0u};
            g_block.p.windows = &g_block.window;
            g_block.p.window_count = 1;
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("drv", &h), 0);
            ASSERT_EQ(handle_close_now(c, line), 0);
            Thread* const e = entry_of(h);
            ASSERT_NE(e, nullptr);
            IrqLock lock;
            CapEntry const* const held = cap_lookup(e, KOS_SPAWN_DELEGATED_CAP0 + 1u);
            ASSERT_NE(held, nullptr);
            ASSERT_EQ(static_cast<CapType>(held->type), CapType::CAP_IRQ);
            IrqBinding const* const b = kernel().irq_bindings.resolve(static_cast<int>(held->obj));
            ASSERT_NE(b, nullptr);
            EXPECT_EQ(b->line, LINE);
            EXPECT_NE(b->notify, nullptr);
            EXPECT_TRUE(dev_window_held_by(STUB_DEVICE_BASE, 0x100u, e->task));
        }

        // The declaration still says which authority its creator needs.
        TEST_F(DriverCreate, a_declared_line_asks_its_creator_for_the_line_authority)
        {
            root(AUTH_TASKS);
            refused("drv", -KOS_EPERM, "a declared line");
        }

        // The gate is the declaration's flag: no argument of the call names a console.
        TEST_F(DriverCreate, the_console_authority_is_asked_of_the_hand_over_and_of_the_create)
        {
            root(AUTH_TASKS);
            console_endpoint(CAP_SIGNAL | CAP_TRANSFER | CAP_HANDOUT);
            EXPECT_EQ(publish(), -KOS_EPERM);
            EXPECT_EQ(console_publish_call(KOS_CAP_NONE), -KOS_EPERM);
            refused("con", -KOS_EPERM, "a console driver");
            EXPECT_EQ(g_handovers_begun, 0u) << "a handover began";
            EXPECT_EQ(cap_console_endpoint(), nullptr) << "a console was published";
        }

        TEST_F(DriverCreate, a_console_driver_starts_once_its_creator_handed_the_console_over)
        {
            root(AUTH_TASKS | AUTH_CONSOLE);
            console_endpoint(CAP_SIGNAL | CAP_TRANSFER | CAP_HANDOUT);
            refused("con", -KOS_EBUSY, "the kernel's console");
            ASSERT_EQ(publish(), 0);
            Endpoint const* const ep = cap_console_endpoint();
            ASSERT_NE(ep, nullptr);
            EXPECT_EQ(ep->console, EP_CONSOLE_ENDED) << "served before any task serves it";
            EXPECT_EQ(g_handovers_done, 0u);
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("con", &h), 0);
            EXPECT_EQ(g_handovers_done, 1u);
            EXPECT_EQ(ep->console, EP_CONSOLE_SERVED);
            IrqLock lock;
            EXPECT_TRUE(task_serves_console(task_resolve(h)));
        }

        // Every incarnation of the driver takes the console, not the first alone.
        TEST_F(DriverCreate, a_restarted_console_driver_serves_the_console_as_the_first_did)
        {
            root(AUTH_TASKS | AUTH_CONSOLE);
            console_endpoint(CAP_SIGNAL | CAP_TRANSFER | CAP_HANDOUT);
            for (uint32_t started = 1; started <= 2u; started++)
            {
                ASSERT_EQ(publish(), 0);
                kos_task_t h = KOS_TASK_NONE;
                ASSERT_EQ(create("con", &h), 0);
                EXPECT_EQ(g_handovers_done, started);
                EXPECT_EQ(cap_console_endpoint()->console, EP_CONSOLE_SERVED);
                EXPECT_TRUE(task_serves_console(task_resolve(h)));
                Thread* const e = entry_of(h);
                ASSERT_NE(e, nullptr);
                end(e);
                EXPECT_EQ(cap_console_endpoint()->console, EP_CONSOLE_ENDED);
            }
        }

        TEST_F(DriverCreate, a_hand_over_s_refusals_answer_in_order_and_change_nothing)
        {
            root(AUTH_TASKS | AUTH_CONSOLE);
            EXPECT_EQ(console_publish_call(note_), -KOS_EBADF) << "no endpoint";
            console_endpoint(CAP_SIGNAL | CAP_WAIT | CAP_TRANSFER);
            g_console_window_held = true;
            EXPECT_EQ(publish(), -KOS_EACCES) << "no HANDOUT, ahead of the busy device";
            console_endpoint_again(CAP_SIGNAL | CAP_TRANSFER | CAP_HANDOUT);
            EXPECT_EQ(publish(), -KOS_EBUSY) << "the dying driver still holds the registers";
            g_console_window_held = false;
            g_handover_refused = 1;
            EXPECT_EQ(publish(), -KOS_EBUSY) << "a panic, or another hand-over";
            g_handover_refused = 0;
            EXPECT_EQ(console_publish_call(KOS_CAP_NONE), -KOS_EPERM) << "nothing to undo";
            EXPECT_EQ(g_handovers_begun, 0u);
            EXPECT_EQ(cap_console_endpoint(), nullptr);
            EXPECT_EQ(publish(), 0);
        }

        // Of two tasks, the one that did not hand the console over neither starts the driver nor
        // undoes it, on any core.
        TEST_F(DriverCreate, only_the_task_that_handed_the_console_over_starts_its_driver)
        {
            root(AUTH_TASKS | AUTH_CONSOLE);
            console_endpoint(CAP_SIGNAL | CAP_TRANSFER | CAP_HANDOUT);
            Thread* const c = sched::current();
            task_ = task(1);
            Thread* const other = creator(3, AUTH_TASKS | AUTH_CONSOLE);
            ASSERT_EQ(publish(), 0);
            kernel().current(kickos_kernel_core()) = other;
            refused("con", -KOS_EBUSY, "a console another task handed over");
            EXPECT_EQ(console_publish_call(KOS_CAP_NONE), -KOS_EPERM);
            kernel().current(kickos_kernel_core()) = c;
            kos_task_t h = KOS_TASK_NONE;
            EXPECT_EQ(create("con", &h), 0);
        }

        // Its creator would wait on its own next line, standard output having nobody to serve it.
        TEST_F(DriverCreate, a_refused_create_of_the_driver_undoes_the_hand_over)
        {
            root(AUTH_TASKS | AUTH_CONSOLE);
            console_endpoint(CAP_SIGNAL | CAP_TRANSFER | CAP_HANDOUT);
            ASSERT_EQ(publish(), 0);
            g_block.window = {reinterpret_cast<void*>(STUB_DEVICE_BASE), 0x100u, 0u, KOS_WINDOW_DEVICE, 0u};
            g_block.p.windows = &g_block.window;
            g_block.p.window_count = 1;
            refused("con", -KOS_EPERM, "a window without the memory authority");
            EXPECT_EQ(g_handovers_done, 0u);
            EXPECT_EQ(console_publish_call(KOS_CAP_NONE), -KOS_EPERM) << "the hand-over outlived the refusal";
            g_block.p.window_count = 0;
            refused("con", -KOS_EBUSY, "the kernel's console again");
            ASSERT_EQ(publish(), 0);
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("con", &h), 0);
            EXPECT_EQ(cap_console_endpoint()->console, EP_CONSOLE_SERVED);
        }

        TEST_F(DriverCreate, a_refused_create_of_another_task_leaves_the_hand_over)
        {
            root(AUTH_TASKS | AUTH_CONSOLE);
            console_endpoint(CAP_SIGNAL | CAP_TRANSFER | CAP_HANDOUT);
            ASSERT_EQ(publish(), 0);
            g_block.window = {reinterpret_cast<void*>(STUB_DEVICE_BASE), 0x100u, 0u, KOS_WINDOW_DEVICE, 0u};
            g_block.p.windows = &g_block.window;
            g_block.p.window_count = 1;
            refused("peer", -KOS_EPERM, "a window without the memory authority");
            EXPECT_EQ(console_publish_call(KOS_CAP_NONE), 0) << "it was undone";
        }

        TEST_F(DriverCreate, an_undone_hand_over_starts_no_driver)
        {
            root(AUTH_TASKS | AUTH_CONSOLE);
            console_endpoint(CAP_SIGNAL | CAP_TRANSFER | CAP_HANDOUT);
            ASSERT_EQ(publish(), 0);
            EXPECT_EQ(console_publish_call(KOS_CAP_NONE), 0);
            EXPECT_EQ(console_publish_call(KOS_CAP_NONE), -KOS_EPERM) << "undone once";
            refused("con", -KOS_EBUSY, "the kernel's console again");
        }

        // A handle whose generation has its top bit set reads as a negative int.
        TEST_F(DriverCreate, a_ready_endpoint_with_a_negative_handle_is_seated)
        {
            root(AUTH_TASKS | AUTH_CONSOLE);
            console_endpoint_negative(CAP_SIGNAL | CAP_TRANSFER | CAP_HANDOUT);
            ASSERT_EQ(publish(), 0);
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("con", &h), 0);
            IrqLock lock;
            Task const* const t = task_resolve(h);
            ASSERT_NE(t, nullptr);
            Endpoint* const ep = cap_console_endpoint();
            ASSERT_NE(ep, nullptr);
            Kernel& k = kernel();
            EXPECT_EQ(t->watch_ep, notify_ref_store(k.endpoints.handle_for(k.endpoints.index_of(ep))))
                << "the task's ready endpoint was not seated";
        }

        // The last step lets the console's waiters run, and one of them slays the creator: the
        // entry thread is ready by then, or nothing ever starts it.
        TEST_F(DriverCreate, a_creator_slain_at_its_first_switch_has_started_its_console_driver)
        {
            root(AUTH_TASKS | AUTH_CONSOLE);
            console_endpoint(CAP_SIGNAL | CAP_TRANSFER | CAP_HANDOUT);
            // A sibling that keeps the owner alive.
            (void)creator(3, AUTH_TASKS | AUTH_CONSOLE);
            ASSERT_EQ(publish(), 0);
            kernel().live = 3;
            console_waiter();
            run_noreturn(create_con);
            ASSERT_TRUE(g_switched) << "fixture: the create never switched";
            EXPECT_FALSE(g_saw_pending) << "the entry thread was not ready at the first switch";
            EXPECT_FALSE(console_entry_pending());
            EXPECT_EQ(slain_entry(), nullptr) << "the creator's end ended the driver";
            EXPECT_EQ(cap_console_endpoint()->console, EP_CONSOLE_SERVED);
        }

        // The same end with another console before it: standard output is the new endpoint's alone by
        // then, or the task's end would close the first one and leave the second open to writers.
        TEST_F(DriverCreate, a_creator_slain_at_the_last_step_leaves_one_console)
        {
            root(AUTH_TASKS | AUTH_CONSOLE);
            console_endpoint(CAP_SIGNAL | CAP_TRANSFER | CAP_HANDOUT);
            ASSERT_EQ(publish(), 0);
            kos_task_t h = KOS_TASK_NONE;
            ASSERT_EQ(create("con", &h), 0);
            Endpoint const* const first = cap_console_endpoint();
            end(entry_of(h));
            console_endpoint(CAP_SIGNAL | CAP_TRANSFER | CAP_HANDOUT);
            ASSERT_EQ(publish(), 0);
            Endpoint const* const second = cap_console_endpoint();
            ASSERT_NE(first, second);
            ASSERT_EQ(first->console, EP_CONSOLE_HELD) << "fixture: no hand-over from another console";
            kernel().live = 2;
            console_waiter();
            run_noreturn(create_con);
            ASSERT_TRUE(g_switched) << "fixture: the create never switched";
            Thread* const e = slain_entry();
            ASSERT_NE(e, nullptr);
            end(e);
            EXPECT_EQ(first->console, EP_CONSOLE_NONE) << "the first endpoint is still a console";
            EXPECT_NE(second->console, EP_CONSOLE_SERVED);
        }
    }
}
