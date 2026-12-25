// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A packaged driver at two kernel cores over the real dispatch, its line released while core
// one's dispatch holds the grace period open: the create answers the retry with no park, the
// INSTANCE watch on the driver is raised only by the reclamation, strictly after the grace, which
// completes with or without a watcher, and the create then starts the driver at once. A user
// task's line, which its creator claims, holds its watch the same way. A console driver's create,
// whose publish retires the kernel console's own line, waits that grace out and never refuses.
// Single-threaded: core one's dispatch runs the arm as core zero from inside its handler, or
// stands on a context of its own while the arm runs.

#include <kickos/irq.h>
#include <kickos/notify.h>
#include <kickos/sync.h>
#include <kickos/task.h>
#include <kickos/watch.h>

#include <ucontext.h>

#include <new>

#include "stub_seam.h"
#include "sys_fixture.h"

#if not KICKOS_HAVE_ASPACE or KICKOS_KERNEL_CORES != 2
#error "this gate's posture stages a create's copy outside the lock, at two kernel cores"
#endif

extern "C" void kickos_thread_slay_exit(void* arg);

extern "C"
{
    alignas(4096) unsigned char g_sys_image[SYS_IMAGE_BYTES];
}

namespace kickos
{
    namespace testfix
    {
        namespace
        {
            uint32_t watch_spec(uint32_t kind, uint32_t events)
            {
                return (kind << KOS_WATCH_KIND_SHIFT) | events;
            }

            constexpr uint16_t LINE = 5;
            constexpr int LINE_CARRIER = 7;
            constexpr uint16_t LINE_SLOT = KOS_SPAWN_DELEGATED_CAP0 + 1u;

            struct DriverDecls
            {
                kos_task_decl decl[1];
                kos_decl_grant grant[1];
                char names[4];
            };

            DriverDecls const DRIVER = {
                {
                    {static_cast<uint32_t>(offsetof(DriverDecls, names)),
                     static_cast<uint32_t>(offsetof(DriverDecls, grant)), 1u, 0u, 1024u, 1u,
                     KOS_DECL_DRIVER | KOS_DECL_ON_REQUEST, MAIN_PRIO, MAIN_PRIO, 0u, 1u,
                     KICKOS_SEAM_DECL_BUDGETS},
                },
                {
                    {KOS_DECL_LINE, KOS_IRQ_EDGE, LINE, 0u, LINE_SLOT, 0u, 0u},
                },
                "drv",
            };

            // A user task the creator claims its line for, which its create does not claim.
            DriverDecls const USER = {
                {
                    {static_cast<uint32_t>(offsetof(DriverDecls, names)),
                     static_cast<uint32_t>(offsetof(DriverDecls, grant)), 1u, 0u, 1024u, 1u,
                     KOS_DECL_ON_REQUEST, MAIN_PRIO, MAIN_PRIO, 0u, 0u, KICKOS_SEAM_DECL_BUDGETS},
                },
                {
                    {KOS_DECL_LINE, KOS_IRQ_EDGE, LINE, 0u, 0u, 0u, 0u},
                },
                "usr",
            };

            constexpr uint32_t WATCH_BIT = 4;

            struct Seen
            {
                bool ran = false;
                int state = 0;
                uint32_t pending = 0;
                int32_t create = 1;
                bool record_retiring = false;
                int64_t armed = 1;
                int claim = 1;
            };

            class SysGraceDrive;
            SysGraceDrive* g_case = nullptr;
            Seen g_seen;

            class SysGraceDrive : public SysFixture
            {
              protected:
                void SetUp() override
                {
                    g_case = this;
                    g_seen = Seen{};
                    SysFixture::SetUp();
                    declare(DRIVER.decl, 1);
                    cap_seat_authority(main_, AUTH_MEMORY | AUTH_TASKS | AUTH_IRQ);
                    // Core one runs a thread of its own over an idle of its own.
                    alignas(Thread) static unsigned char idle_store[sizeof(Thread)];
                    Thread* const peer_idle = new (idle_store) Thread{};
                    peer_idle->base_prio = KICKOS_PRIO_IDLE;
                    peer_idle->prio = KICKOS_PRIO_IDLE;
                    sched::add_idle(peer_idle, core_at(1));
                    Thread* const peer = seat_pool(3, MAIN_PRIO);
                    peer->affinity = 1u << 1;
                    seat_running_on(peer, core_at(1));
                    main_->affinity = 1u;
                    main_note_ = note_of(main_);
                    ASSERT_NE(main_note_, KCAP_INVALID);
                    watch_note_ = note_of(main_);
                    ASSERT_NE(watch_note_, KCAP_INVALID);
                    {
                        IrqLock lock;
                        ASSERT_EQ(notify_badge(main_, watch_note_, WATCH_BIT, &watch_copy_), 0);
                    }
                }

                void TearDown() override
                {
                    {
                        IrqLock lock;
                        for (Domain& d : kernel().domains())
                        {
                            if (d.space != nullptr)
                            {
                                aspace_release(d.space, &d.ranges);
                                d.space = nullptr;
                            }
                        }
                    }
                    SysFixture::TearDown();
                }

                // A create of drv by main, handing over its lines' notification.
                int32_t create_drv(kos_task_t* out)
                {
                    kos_task_params* const p = task_params(MAIN_PARAMS, 0, 0, 0);
                    *host<kos_cap_grant>(uva(MAIN_PARAMS, CAPS_AT)) = {
                        main_note_, KOS_CAP_WAIT | KOS_CAP_SIGNAL | KOS_CAP_TRANSFER};
                    p->caps = reinterpret_cast<kos_cap_grant const*>(uva(MAIN_PARAMS, CAPS_AT));
                    p->cap_count = 1;
                    uint32_t* const o = host<uint32_t>(uva(MAIN_OUT));
                    *o = KOS_TASK_NONE;
                    int32_t const rc = err(call_as(main_, KOS_SYS_TASK_CREATE, program_for(main_),
                                                   uva(MAIN_PARAMS, TASK_PARAMS_AT), uva(MAIN_OUT)));
                    *out = static_cast<kos_task_t>(*o);
                    return rc;
                }

                // Main's INSTANCE watch on drv, raising WATCH_BIT of its watch notification: its
                // handle, or the refusal.
                int64_t watch_drv()
                {
                    return watch_named("drv");
                }

                // The same on the instance `instance` names, of at most three characters.
                int64_t watch_named(char const* instance)
                {
                    char* const name = host<char>(uva(EDIT_PARAMS, PROGRAM_AT));
                    memcpy(name, instance, strlen(instance) + 1u);
                    uint32_t* const o = host<uint32_t>(uva(EDIT_PARAMS, PROGRAM_AT + 8));
                    *o = KCAP_INVALID;
                    int32_t const rc =
                        err(call_as(main_, KOS_SYS_WATCH,
                                    watch_spec(KOS_WATCH_INSTANCE, KOS_INSTANCE_STARTABLE),
                                    program_for(main_), watch_copy_, uva(EDIT_PARAMS, PROGRAM_AT),
                                    uva(EDIT_PARAMS, PROGRAM_AT + 8)));
                    if (rc != 0)
                    {
                        return rc;
                    }
                    return *o;
                }

                uint32_t pending() const
                {
                    IrqLock lock;
                    int e = 0;
                    Notification const* const n = static_cast<Notification*>(
                        cap_resolve_e(main_, watch_note_, CapType::CAP_NOTIFY, 0, &e));
                    return n->pending;
                }

                static uint32_t note_of(Thread* t)
                {
                    uint32_t note = KCAP_INVALID;
                    if (notify_create(t, &note) != 0)
                    {
                        return KCAP_INVALID;
                    }
                    return note;
                }

                // Inside core one's dispatch, as core zero: drv's entry dies holding its line, and
                // what the death leaves is read.
                static void drv_dies(void*)
                {
                    g_core = 0;
                    SysGraceDrive* const c = g_case;
                    running() = c->entry_;
                    run_exit(0);
                    running() = c->main_;
                    int32_t status = 0;
                    g_seen.state = task_state_call(c->drv_, &status);
                    g_seen.pending = c->pending();
                    {
                        IrqLock lock;
                        g_seen.record_retiring = task_irq_retiring(task_decl_record(0))->head != nullptr;
                    }
                    kos_task_t t = KOS_TASK_NONE;
                    g_seen.create = c->create_drv(&t);
                    g_seen.ran = true;
                    g_core = 1;
                }

                // Inside core one's dispatch, as core zero: main lets go of the line drv declares,
                // never having started drv, and arms its watch on drv.
                static void line_released(void*)
                {
                    g_core = 0;
                    SysGraceDrive* const c = g_case;
                    {
                        IrqLock lock;
                        (void)handle_close(c->main_, c->line_, lock);
                    }
                    g_seen.armed = c->watch_drv();
                    g_seen.pending = c->pending();
                    kos_task_t t = KOS_TASK_NONE;
                    g_seen.create = c->create_drv(&t);
                    g_seen.ran = true;
                    g_core = 1;
                }

                // Inside core one's dispatch, as core zero: main lets go of the line usr declares,
                // arms its watch on usr, and claims the line again.
                static void user_line_released(void*)
                {
                    g_core = 0;
                    SysGraceDrive* const c = g_case;
                    {
                        IrqLock lock;
                        (void)handle_close(c->main_, c->line_, lock);
                    }
                    g_seen.armed = c->watch_named("usr");
                    g_seen.pending = c->pending();
                    uint32_t again = KCAP_INVALID;
                    g_seen.claim = irq_claim(c->main_, LINE, 0, &again);
                    g_seen.ran = true;
                    g_core = 1;
                }

                // drv started, its entry holding the line.
                void drv_running()
                {
                    ASSERT_EQ(create_drv(&drv_), 0);
                    entry_ = entry_of(drv_);
                    ASSERT_NE(entry_, nullptr);
                    running() = main_;
                }

                Thread* entry_ = nullptr;
                kos_task_t drv_ = KOS_TASK_NONE;
                uint32_t line_ = KCAP_INVALID;
                uint32_t main_note_ = KCAP_INVALID;
                uint32_t watch_note_ = KCAP_INVALID;
                uint32_t watch_copy_ = KCAP_INVALID;
            };
        }

        // The red arm: the death alone does not make drv startable while its line's binding
        // retires, and the watch is raised by the reclamation's own pass.
        TEST_F(SysGraceDrive, an_instance_watch_is_raised_by_the_reclamation_after_the_grace_and_not_at_the_death)
        {
            drv_running();
            int64_t const w = watch_drv();
            ASSERT_GE(w, 0) << "a live drv is in the way";
            ASSERT_TRUE(irq_attach(LINE_CARRIER, drv_dies, nullptr));
            g_core = 1;
            kickos_isr_irq(LINE_CARRIER);
            g_core = 0;
            ASSERT_TRUE(g_seen.ran) << "fixture: the handler never ran in core one's dispatch";
            EXPECT_NE(g_seen.state & KOS_TASK_DEAD, 0) << "fixture: drv is not dead";
            EXPECT_TRUE(g_seen.record_retiring) << "fixture: drv's binding is not retiring";
            EXPECT_EQ(g_seen.pending, 0u) << "raised at the death, the grace still open";
            EXPECT_EQ(g_seen.create, -KOS_EAGAIN) << "a create inside the grace";
            EXPECT_EQ(main_->wait_kind, WAIT_NONE) << "the create parked";
            EXPECT_EQ(pending(), 0u) << "raised by core one leaving its dispatch, before any pass";
            dispatch_as(1);
            EXPECT_EQ(pending(), 1u << WATCH_BIT) << "the reclaiming pass did not raise the watch";
            {
                IrqLock lock;
                EXPECT_EQ(task_irq_retiring(task_decl_record(0))->head, nullptr);
            }
            kos_task_t t = KOS_TASK_NONE;
            EXPECT_EQ(create_drv(&t), 0) << "the first create after the event";
            EXPECT_NE(t, KOS_TASK_NONE);
            IrqLock lock;
            EXPECT_EQ(handle_close(main_, static_cast<uint32_t>(w), lock), 0);
        }

        // Nothing watches and nothing waits: the batch still completes.
        TEST_F(SysGraceDrive, the_grace_completes_with_no_watcher)
        {
            drv_running();
            ASSERT_TRUE(irq_attach(LINE_CARRIER, drv_dies, nullptr));
            g_core = 1;
            kickos_isr_irq(LINE_CARRIER);
            g_core = 0;
            ASSERT_TRUE(g_seen.ran);
            ASSERT_TRUE(g_seen.record_retiring) << "fixture: drv's binding is not retiring";
            EXPECT_EQ(g_seen.create, -KOS_EAGAIN);
            dispatch_as(1);
            {
                IrqLock lock;
                EXPECT_EQ(task_irq_retiring(task_decl_record(0))->head, nullptr)
                    << "the batch waited on a watcher";
            }
            kos_task_t t = KOS_TASK_NONE;
            EXPECT_EQ(create_drv(&t), 0);
        }

        // A line drv declares, released by another holder while drv's record is free: the watch
        // waits for that line's reclamation alone.
        TEST_F(SysGraceDrive, a_declared_line_another_holder_released_raises_the_watch_at_its_reclamation)
        {
            ASSERT_EQ(irq_claim(main_, LINE, 0, &line_), 0) << "fixture: the line's last holder";
            ASSERT_TRUE(irq_attach(LINE_CARRIER, line_released, nullptr));
            g_core = 1;
            kickos_isr_irq(LINE_CARRIER);
            g_core = 0;
            ASSERT_TRUE(g_seen.ran);
            EXPECT_GE(g_seen.armed, 0) << "the retiring line was not in drv's way";
            EXPECT_EQ(g_seen.pending, 0u);
            EXPECT_EQ(g_seen.create, -KOS_EAGAIN);
            dispatch_as(1);
            EXPECT_EQ(pending(), 1u << WATCH_BIT) << "the line's reclamation did not raise the watch";
            kos_task_t t = KOS_TASK_NONE;
            EXPECT_EQ(create_drv(&t), 0);
        }

        // A user task's line, which its creator claims and not its create: released by the
        // creator inside core one's dispatch, it retires at the creator's own charge, and the
        // watch on usr still waits for it, raised only once a claim of it can succeed.
        TEST_F(SysGraceDrive, a_user_task_s_line_its_creator_released_holds_the_watch_until_its_reclamation)
        {
            declare(USER.decl, 1);
            ASSERT_EQ(irq_claim(main_, LINE, 0, &line_), 0) << "fixture: the line's last holder";
            ASSERT_TRUE(irq_attach(LINE_CARRIER, user_line_released, nullptr));
            g_core = 1;
            kickos_isr_irq(LINE_CARRIER);
            g_core = 0;
            ASSERT_TRUE(g_seen.ran);
            EXPECT_GE(g_seen.armed, 0) << "answered nothing in the way while its line retires";
            EXPECT_EQ(g_seen.pending, 0u);
            EXPECT_EQ(g_seen.claim, -KOS_EAGAIN) << "fixture: the line does not retire";
            dispatch_as(1);
            EXPECT_EQ(pending(), 1u << WATCH_BIT) << "the line's reclamation did not raise the watch";
            uint32_t again = KCAP_INVALID;
            EXPECT_EQ(irq_claim(main_, LINE, 0, &again), 0) << "raised before the claim can succeed";
        }

        namespace
        {
            constexpr int CONSOLE_LINE = 6;
            constexpr int OTHER_CORE_LINE = 9;

            ucontext_t g_arm_ctx;
            ucontext_t g_peer_ctx;
            alignas(16) char g_peer_stack[256u * 1024u];
            bool g_peer_inside = false;

            void console_isr(void*) {}

            void detach_the_console_line()
            {
                irq_detach(CONSOLE_LINE);
            }

            void stand_in_the_handler(void*)
            {
                swapcontext(&g_peer_ctx, &g_arm_ctx);
            }

            void peer_dispatch()
            {
                g_peer_inside = true;
                kickos_isr_irq(LINE_CARRIER);
                g_peer_inside = false;
            }

            void switch_to_the_peer()
            {
                g_core = 1;
                swapcontext(&g_arm_ctx, &g_peer_ctx);
                g_core = 0;
            }

            // Core one inside a dispatch, where it stays until peer_leaves.
            void peer_enters()
            {
                getcontext(&g_peer_ctx);
                g_peer_ctx.uc_stack.ss_sp = g_peer_stack;
                g_peer_ctx.uc_stack.ss_size = sizeof(g_peer_stack);
                g_peer_ctx.uc_link = &g_arm_ctx;
                makecontext(&g_peer_ctx, peer_dispatch, 0);
                switch_to_the_peer();
            }

            void peer_leaves()
            {
                if (g_peer_inside)
                {
                    switch_to_the_peer();
                }
            }

            bool g_waited_open = false;

            // Core one leaves at the first interrupt window of core zero's wait for it.
            void peer_leaves_at_window(uint32_t)
            {
                if (g_core == 0 and irq_line_retiring(CONSOLE_LINE))
                {
                    g_waited_open = true;
                    peer_leaves();
                }
            }

            // Ends a wait that opens no window, so a case fails and does not hang.
            constexpr uint32_t GAPS_ENOUGH = 200u;

            uintptr_t g_create[3] = {};

            Thread* g_built_entry = nullptr;

            // The creator slain at that window, its driver's entry thread not yet started.
            void slay_the_waiter(uint32_t)
            {
                if (g_core == 0 and irq_line_retiring(CONSOLE_LINE))
                {
                    g_waited_open = true;
                    for (Thread& t : kernel().threads.all())
                    {
                        if (t.task_role == TASK_ROLE_ENTRY and t.state == ThreadState::INACTIVE)
                        {
                            g_built_entry = &t;
                        }
                    }
                    (void)thread_cancel_escalate(running(), CANCEL_SLAY);
                    kickos_thread_slay_exit(nullptr);
                }
            }

            // drv, declaring the console and the kernel console's own transmit line.
            class SysConsoleGrace : public SysGraceDrive
            {
              protected:
                void SetUp() override
                {
                    SysGraceDrive::SetUp();
                    decls_ = DRIVER;
                    kos_task_decl& d = decls_.decl[0];
                    d.flags = KOS_DECL_DRIVER | KOS_DECL_ON_REQUEST | KOS_DECL_CONSOLE;
                    d.ready = 1u;
                    d.notify = 2u;
                    d.cap_width = 8u;
                    decls_.grant[0].line = CONSOLE_LINE;
                    decls_.grant[0].slot = LINE_SLOT + 1u;
                    declare(decls_.decl, 1);
                    cap_seat_authority(main_, AUTH_MEMORY | AUTH_TASKS | AUTH_IRQ | AUTH_CONSOLE);
                    {
                        IrqLock lock;
                        Endpoint* const ep = endpoint();
                        int const obj = kernel().endpoints.handle_for(kernel().endpoints.index_of(ep));
                        ASSERT_EQ(cap_install(main_, obj, CapType::CAP_ENDPOINT, CAP_RIGHTS_ALL, &ep_),
                                  0);
                        ASSERT_TRUE(obj_ref_inc(CapType::CAP_ENDPOINT, obj, CAP_RIGHTS_ALL));
                    }
                    g_console_line = CONSOLE_LINE;
                    ASSERT_TRUE(irq_attach(CONSOLE_LINE, console_isr, nullptr));
                    g_handover_begin_probe = detach_the_console_line;
                    begun_ = g_handovers_begun;
                }

                void TearDown() override
                {
                    g_console_line = -1;
                    g_handover_begin_probe = nullptr;
                    SysGraceDrive::TearDown();
                }

                // The create's arguments, on main's pages.
                void stage_create()
                {
                    kos_task_params* const p = task_params(MAIN_PARAMS, 0, 0, 0);
                    kos_cap_grant* const caps = host<kos_cap_grant>(uva(MAIN_PARAMS, CAPS_AT));
                    caps[0] = {ep_, KOS_CAP_WAIT | KOS_CAP_SIGNAL | KOS_CAP_TRANSFER};
                    caps[1] = {main_note_, KOS_CAP_WAIT | KOS_CAP_SIGNAL | KOS_CAP_TRANSFER};
                    p->caps = reinterpret_cast<kos_cap_grant const*>(uva(MAIN_PARAMS, CAPS_AT));
                    p->cap_count = 2;
                    *host<uint32_t>(uva(MAIN_OUT)) = KOS_TASK_NONE;
                    g_create[0] = program_for(main_);
                    g_create[1] = uva(MAIN_PARAMS, TASK_PARAMS_AT);
                    g_create[2] = uva(MAIN_OUT);
                }

                int32_t create_console_drv(kos_task_t* out)
                {
                    stage_create();
                    int32_t const rc = err(call_as(main_, KOS_SYS_TASK_CREATE, g_create[0],
                                                   g_create[1], g_create[2]));
                    *out = static_cast<kos_task_t>(*host<uint32_t>(uva(MAIN_OUT)));
                    return rc;
                }

                DriverDecls decls_;
                uint32_t ep_ = KCAP_INVALID;
                uint32_t begun_ = 0;
            };
        }

        // Core one is inside a dispatch when the publish detaches the console's line, as it is
        // whenever it waits there for the lock the create holds.
        TEST_F(SysConsoleGrace, a_console_driver_s_create_waits_out_a_peer_s_dispatch)
        {
            ASSERT_TRUE(irq_attach(LINE_CARRIER, stand_in_the_handler, nullptr));
            g_handover_begin_probe = []() {
                detach_the_console_line();
                EXPECT_TRUE(irq_line_retiring(CONSOLE_LINE)) << "fixture: no dispatch holds the grace";
                run_in_chunk_gap(peer_leaves, GAPS_ENOUGH);
            };
            g_waited_open = false;
            on_window(peer_leaves_at_window);
            peer_enters();
            ASSERT_TRUE(g_peer_inside);
            kos_task_t t = KOS_TASK_NONE;
            int32_t const rc = create_console_drv(&t);
            on_window(nullptr);
            bool const waited = not g_peer_inside;
            peer_leaves();
            EXPECT_EQ(rc, 0) << "refused past the publish: the console is lost";
            EXPECT_TRUE(waited) << "the driver starts while the kernel's handler may still run";
            EXPECT_TRUE(g_waited_open) << "the creator's core took no interrupt while it waited";
            EXPECT_EQ(g_handovers_begun, begun_ + 1u);
            Thread* const e = entry_of(t);
            ASSERT_NE(e, nullptr);
            IrqLock lock;
            CapEntry const* const line = cap_lookup(e, LINE_SLOT + 1u);
            ASSERT_NE(line, nullptr);
            IrqBinding const* const b = kernel().irq_bindings.resolve(static_cast<int>(line->obj));
            ASSERT_NE(b, nullptr);
            EXPECT_FALSE(irq_line_retiring(CONSOLE_LINE));
            kickos_isr_irq(CONSOLE_LINE);
            EXPECT_TRUE(b->fired) << "the driver was not given its line";
        }

        // The create is slain with its driver built and named, and the console's line promised.
        TEST_F(SysConsoleGrace, a_creator_slain_waiting_for_a_peer_leaves_the_line_free)
        {
            // Outlives the creator, whose space it keeps.
            (void)member(4, 1, task_);
            ASSERT_TRUE(irq_attach(LINE_CARRIER, stand_in_the_handler, nullptr));
            stage_create();
            g_waited_open = false;
            g_built_entry = nullptr;
            on_window(slay_the_waiter);
            peer_enters();
            ASSERT_TRUE(g_peer_inside);
            run_noreturn([]() {
                (void)call_as(running(), KOS_SYS_TASK_CREATE, g_create[0], g_create[1], g_create[2]);
            });
            on_window(nullptr);
            EXPECT_TRUE(g_waited_open) << "fixture: the create opened no window";
            Thread* const e = g_built_entry;
            ASSERT_NE(e, nullptr);
            EXPECT_EQ(e->cancel_kind, CANCEL_SLAY) << "the driver nobody starts was left to run";
            running() = e;
            run_exit(KOS_EXIT_CANCELLED);
            running() = main_;
            peer_leaves();
            dispatch_as(1);
            IrqLock lock;
            EXPECT_EQ(kernel().irq_unseated, nullptr);
            EXPECT_EQ(irq_declared_admit(CONSOLE_LINE, KOS_IRQ_EDGE, nullptr, false), 0)
                << "the dead driver keeps the console's line";
        }

        // One notification takes lines of one core alone.
        TEST_F(SysConsoleGrace, a_notification_of_another_core_is_refused_ahead_of_the_publish)
        {
            uint32_t other = KCAP_INVALID;
            main_->affinity = 1u << 1;
            g_core = 1;
            int const claimed = irq_claim(main_, OTHER_CORE_LINE, 0, &other);
            int64_t const watched = watch_call(main_, watch_spec(KOS_WATCH_IRQ, KOS_IRQ_FIRED),
                                               other, main_note_, 0, 0);
            g_core = 0;
            main_->affinity = 1u;
            running() = main_;
            ASSERT_EQ(claimed, 0);
            ASSERT_EQ(watched, 0);
            kos_task_t t = KOS_TASK_NONE;
            EXPECT_EQ(create_console_drv(&t), -KOS_EPERM);
            EXPECT_EQ(g_handovers_begun, begun_) << "the console was handed over";
        }
    }
}
