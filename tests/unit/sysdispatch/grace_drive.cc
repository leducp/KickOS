// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A driver at two kernel cores over the real dispatch. Its death is reported once core one has
// left the dispatch it was in as the driver let go of its line, and a create then starts the driver
// at once. A line another holder released while core one's dispatch holds the grace period open holds
// back an INSTANCE watch until the reclamation, and a user task's line, which its creator claims, does
// the same. A hand-over of the console,
// which retires the kernel console's own line, waits that grace out before it returns, and so does
// a claim of the line, or of another line whose budget the release still holds.
// Single-threaded: core one's dispatch runs the arm as core zero from inside its handler, or
// stands on a context of its own while the arm runs.

#include <kickos/console_tx.h>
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
                     KOS_DECL_ON_REQUEST, MAIN_PRIO, MAIN_PRIO, 0u,
                     KICKOS_SEAM_DECL_BUDGETS},
                },
                {
                    {KOS_DECL_LINE, 0u, LINE, 0u, 0u, 0u, 0u},
                },
                "drv",
            };

            // A user task the creator claims its line for, which its create does not claim.
            DriverDecls const USER = {
                {
                    {static_cast<uint32_t>(offsetof(DriverDecls, names)),
                     static_cast<uint32_t>(offsetof(DriverDecls, grant)), 1u, 0u, 1024u, 1u,
                     KOS_DECL_ON_REQUEST, MAIN_PRIO, MAIN_PRIO, 0u, KICKOS_SEAM_DECL_BUDGETS},
                },
                {
                    {KOS_DECL_LINE, 0u, LINE, 0u, 0u, 0u, 0u},
                },
                "usr",
            };

            constexpr uint32_t WATCH_BIT = 4;

            struct Seen
            {
                bool ran = false;
                uint32_t pending = 0;
                int32_t create = 1;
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
                    testfix::seat_authority(main_, AUTH_MEMORY | AUTH_TASKS | AUTH_IRQ);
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

                // Main claims drv's line, creates drv with it and closes its own copy: the claim's
                // refusal, or the create's answer.
                int32_t create_drv(kos_task_t* out)
                {
                    *out = KOS_TASK_NONE;
                    uint32_t line = KCAP_INVALID;
                    int const claimed = irq_claim(main_, LINE, 0, &line);
                    if (claimed != 0)
                    {
                        return claimed;
                    }
                    kos_task_params* const p = task_params(MAIN_PARAMS, 0, 0, 0);
                    *host<kos_cap_grant>(uva(MAIN_PARAMS, CAPS_AT)) = {
                        line, KOS_CAP_WAIT | KOS_CAP_SIGNAL | KOS_CAP_TRANSFER};
                    p->caps = reinterpret_cast<kos_cap_grant const*>(uva(MAIN_PARAMS, CAPS_AT));
                    p->cap_count = 1;
                    uint32_t* const o = host<uint32_t>(uva(MAIN_OUT));
                    *o = KOS_TASK_NONE;
                    int32_t const rc = err(create_call(main_, free_decl(), uva(MAIN_PARAMS, TASK_PARAMS_AT),
                                                       uva(MAIN_OUT)));
                    *out = static_cast<kos_task_t>(*o);
                    IrqLock lock;
                    EXPECT_EQ(handle_close(main_, line, lock), 0);
                    return rc;
                }

                // Main's INSTANCE watch on drv, raising WATCH_BIT of its watch notification: its
                // handle, or the refusal.
                int64_t watch_drv()
                {
                    return watch_named("drv");
                }

                // The same on the instance `instance` names.
                int64_t watch_named(char const* instance)
                {
                    uint32_t cap = KCAP_INVALID;
                    int32_t const rc =
                        value(call_as(main_, KOS_SYS_WATCH,
                                      watch_spec(KOS_WATCH_INSTANCE, KOS_INSTANCE_STARTABLE),
                                      decl_named(instance), watch_copy_),
                              &cap);
                    if (rc != 0)
                    {
                        return rc;
                    }
                    return cap;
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
            EXPECT_EQ(g_seen.create, IRQ_CLAIM_RETIRING);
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
            EXPECT_EQ(g_seen.claim, IRQ_CLAIM_RETIRING) << "fixture: the line does not retire";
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
            int g_waited_line = -1;

            // Core one leaves at the first interrupt window of core zero's wait for it.
            void peer_leaves_at_window(uint32_t)
            {
                if (g_core == 0 and irq_line_retiring(g_waited_line))
                {
                    g_waited_open = true;
                    peer_leaves();
                }
            }

            // Ends a wait that opens no window, so a case fails and does not hang.
            constexpr uint32_t GAPS_ENOUGH = 200u;

            uint32_t g_ep = KCAP_INVALID;

            // The creator slain at that window, no driver of its built yet.
            void slay_the_waiter(uint32_t)
            {
                if (g_core == 0 and irq_line_retiring(g_waited_line))
                {
                    g_waited_open = true;
                    (void)thread_cancel_escalate(running(), CANCEL_SLAY);
                    kickos_thread_slay_exit(nullptr);
                }
            }

            // A creator with an endpoint for the console, whose transmit line the kernel holds.
            class SysConsoleGrace : public SysGraceDrive
            {
              protected:
                void SetUp() override
                {
                    SysGraceDrive::SetUp();
                    testfix::seat_authority(main_, AUTH_MEMORY | AUTH_TASKS | AUTH_IRQ | AUTH_CONSOLE);
                    {
                        IrqLock lock;
                        Endpoint* const ep = endpoint();
                        int const obj = kernel().endpoints.handle_for(kernel().endpoints.index_of(ep));
                        ASSERT_EQ(cap_install(main_, obj, CapType::CAP_ENDPOINT, CAP_RIGHTS_ALL, &ep_),
                                  0);
                        ASSERT_TRUE(obj_ref_inc(CapType::CAP_ENDPOINT, obj, CAP_RIGHTS_ALL));
                        g_ep = ep_;
                    }
                    g_console_line = CONSOLE_LINE;
                    g_waited_line = CONSOLE_LINE;
                    ASSERT_TRUE(irq_attach(CONSOLE_LINE, console_isr, nullptr));
                }

                void TearDown() override
                {
                    g_console_line = -1;
                    SysGraceDrive::TearDown();
                }

                uint32_t ep_ = KCAP_INVALID;
            };
        }

        // Core one is inside a dispatch when the hand-over detaches the console's line, as it is
        // whenever it waits there for the lock the call holds.
        TEST_F(SysConsoleGrace, a_hand_over_returns_with_the_console_s_line_free_to_claim)
        {
            ASSERT_TRUE(irq_attach(LINE_CARRIER, stand_in_the_handler, nullptr));
            g_waited_open = false;
            on_window(peer_leaves_at_window);
            peer_enters();
            ASSERT_TRUE(g_peer_inside);
            int32_t const rc = err(call_as(main_, KOS_SYS_CONSOLE_PUBLISH, ep_));
            on_window(nullptr);
            bool const waited = not g_peer_inside;
            peer_leaves();
            EXPECT_EQ(rc, 0);
            EXPECT_TRUE(waited) << "back while the kernel's handler may still run";
            EXPECT_TRUE(g_waited_open) << "the caller's core took no interrupt while it waited";
            uint32_t line = KCAP_INVALID;
            running() = main_;
            EXPECT_EQ(irq_claim(main_, CONSOLE_LINE, 0, &line), 0);
        }

        TEST_F(SysConsoleGrace, a_creator_slain_waiting_for_a_peer_hands_nothing_over)
        {
            // Outlives the creator, whose space it keeps.
            Thread* const other = member(4, 1, task_);
            testfix::seat_authority(main_, AUTH_MEMORY | AUTH_TASKS | AUTH_CONSOLE | AUTH_IRQ);
            ASSERT_TRUE(irq_attach(LINE_CARRIER, stand_in_the_handler, nullptr));
            g_waited_open = false;
            on_window(slay_the_waiter);
            peer_enters();
            ASSERT_TRUE(g_peer_inside);
            run_noreturn([]() { (void)call_as(running(), KOS_SYS_CONSOLE_PUBLISH, g_ep); });
            on_window(nullptr);
            EXPECT_TRUE(g_waited_open) << "fixture: the call opened no window";
            peer_leaves();
            dispatch_as(1);
            EXPECT_EQ(console_handover_refused(), 0) << "the dead creator's hand-over still stands";
            other->affinity = 1u;
            running() = other;
            uint32_t line = KCAP_INVALID;
            EXPECT_EQ(irq_claim(other, CONSOLE_LINE, 0, &line), 0) << "the line is nobody's";
            running() = main_;
        }

        namespace
        {
            // How many times core zero looks before core one leaves its handler.
            constexpr uint32_t LOOKS = 3u;
            uint32_t g_looks = 0;
            int g_state_at_a_look = 0;
            uint32_t g_raised_at_a_look = 0;

            // drv's entry, holding the line, ends while core one stands in a handler.
            class SysDeathGrace : public SysGraceDrive
            {
              protected:
                void SetUp() override
                {
                    SysGraceDrive::SetUp();
                    g_looks = 0;
                    g_state_at_a_look = 0;
                    g_raised_at_a_look = 0;
                    drv_running();
                    ASSERT_TRUE(irq_attach(LINE_CARRIER, stand_in_the_handler, nullptr));
                }

                void TearDown() override
                {
                    on_window(nullptr);
                    peer_leaves();
                    SysGraceDrive::TearDown();
                }

                int state() const
                {
                    Thread* const was = running();
                    running() = main_;
                    int32_t status = 0;
                    int const now = task_state_call(drv_, &status);
                    running() = was;
                    return now;
                }

                static void look(uint32_t)
                {
                    SysDeathGrace const* const c = static_cast<SysDeathGrace*>(g_case);
                    if (g_core != 0 or not irq_line_retiring(LINE))
                    {
                        return;
                    }
                    g_looks++;
                    EXPECT_FALSE(klock_held()) << "a handler that raises a bit would wait for ever";
                    g_state_at_a_look = g_state_at_a_look | c->state();
                    g_raised_at_a_look = g_raised_at_a_look | c->pending();
                    if (g_looks == LOOKS)
                    {
                        peer_leaves();
                    }
                }

                void drv_ends_under_the_peer()
                {
                    peer_enters();
                    ASSERT_TRUE(g_peer_inside);
                    on_window(look);
                    running() = entry_;
                    run_exit(0);
                    on_window(nullptr);
                    running() = main_;
                }
            };
        }

        TEST_F(SysDeathGrace, a_death_is_reported_once_no_core_is_in_a_handler_of_its_lines)
        {
            ASSERT_EQ(err(call_as(main_, KOS_SYS_WATCH, watch_spec(KOS_WATCH_TASK, KOS_TASK_DEAD), drv_,
                                  watch_copy_)),
                      0);
            drv_ends_under_the_peer();
            EXPECT_NE(state() & KOS_TASK_DEAD, 0);
            EXPECT_FALSE(g_peer_inside) << "dead while core one may still be in the handler of its line";
            EXPECT_EQ(g_looks, LOOKS) << "core zero took no interrupt while it waited";
            EXPECT_EQ(g_state_at_a_look & KOS_TASK_DEAD, 0);
            EXPECT_EQ(g_raised_at_a_look, 0u);
            EXPECT_EQ(pending(), 1u << WATCH_BIT);
            {
                IrqLock lock;
                EXPECT_EQ(task_usage(task_decl_record(0), BudgetKind::IRQ_BINDINGS), 0u);
            }
            kos_task_t t = KOS_TASK_NONE;
            EXPECT_EQ(create_drv(&t), 0) << "the first create after the event";
            EXPECT_NE(t, KOS_TASK_NONE);
        }

        // Its own line is out of the way at the death, so the watch comes with it.
        TEST_F(SysDeathGrace, an_instance_watch_is_raised_with_the_death)
        {
            int64_t const w = watch_drv();
            ASSERT_GE(w, 0) << "a live drv is in the way";
            drv_ends_under_the_peer();
            EXPECT_EQ(g_raised_at_a_look, 0u);
            EXPECT_EQ(pending(), 1u << WATCH_BIT);
            kos_task_t t = KOS_TASK_NONE;
            EXPECT_EQ(create_drv(&t), 0) << "the first create after the event";
        }

        // Released by a live thread, and still in core one's hands when the task ends.
        TEST_F(SysDeathGrace, a_death_waits_for_a_line_its_task_closed_before_it_ended)
        {
            peer_enters();
            ASSERT_TRUE(g_peer_inside);
            running() = entry_;
            CapTable const& caps = entry_->task->caps;
            uint32_t closed = 0;
            for (uint32_t i = 0; i < caps.width; i++)
            {
                CapEntry const* const e = cap_slot(caps.chunks, i);
                if (e->type == static_cast<uint8_t>(CapType::CAP_IRQ))
                {
                    IrqLock lock;
                    ASSERT_EQ(handle_close(entry_, (static_cast<uint32_t>(e->gen) << KCAP_INDEX_BITS) | i, lock), 0);
                    closed++;
                }
            }
            ASSERT_EQ(closed, 1u) << "fixture: drv held no line";
            on_window(look);
            run_exit(0);
            on_window(nullptr);
            running() = main_;
            EXPECT_FALSE(g_peer_inside);
            EXPECT_GE(g_looks, LOOKS);
            EXPECT_EQ(g_state_at_a_look & KOS_TASK_DEAD, 0);
            EXPECT_NE(state() & KOS_TASK_DEAD, 0);
            kos_task_t t = KOS_TASK_NONE;
            EXPECT_EQ(create_drv(&t), 0);
        }

        // Main holds a copy of the line: the release is main's, and no death waits for it.
        TEST_F(SysDeathGrace, a_line_another_task_still_holds_keeps_no_death_back)
        {
            {
                IrqLock lock;
                int const obj = kernel().irq_bindings.handle_for(0);
                ASSERT_TRUE(obj_ref_inc(CapType::CAP_IRQ, obj, CAP_WAIT));
                ASSERT_EQ(cap_install(main_, obj, CapType::CAP_IRQ, CAP_WAIT, &line_), 0);
            }
            drv_ends_under_the_peer();
            EXPECT_TRUE(g_peer_inside);
            EXPECT_EQ(g_looks, 0u);
            EXPECT_NE(state() & KOS_TASK_DEAD, 0);
            {
                IrqLock lock;
                ASSERT_EQ(handle_close(main_, line_, lock), 0);
            }
            ASSERT_TRUE(irq_line_retiring(LINE)) << "fixture: core one holds no grace";
            g_waited_open = false;
            g_waited_line = LINE;
            on_window(peer_leaves_at_window);
            EXPECT_EQ(err(call_as(main_, KOS_SYS_IRQ_CLAIM, LINE, KOS_IRQ_EDGE)), 0);
            EXPECT_TRUE(g_waited_open);
        }

        namespace
        {
            // Main's task holds LINE, released while core one stands in a handler.
            class SysClaimGrace : public SysGraceDrive
            {
              protected:
                void release_under_the_peer()
                {
                    ASSERT_EQ(irq_claim(main_, LINE, 0, &line_), 0) << "fixture: the last holder";
                    ASSERT_TRUE(irq_attach(LINE_CARRIER, stand_in_the_handler, nullptr));
                    g_waited_open = false;
                    g_waited_line = LINE;
                    peer_enters();
                    ASSERT_TRUE(g_peer_inside);
                    IrqLock lock;
                    ASSERT_EQ(handle_close(main_, line_, lock), 0);
                    ASSERT_TRUE(irq_line_retiring(LINE)) << "fixture: core one holds no grace";
                }

                // A claim of `line` by main, which core one lets go of at its first window.
                int32_t claim_under_the_peer(int line)
                {
                    on_window(peer_leaves_at_window);
                    int32_t const rc = err(call_as(main_, KOS_SYS_IRQ_CLAIM, line, KOS_IRQ_EDGE));
                    on_window(nullptr);
                    peer_leaves();
                    return rc;
                }

                void TearDown() override
                {
                    on_window(nullptr);
                    peer_leaves();
                    SysGraceDrive::TearDown();
                }
            };
        }

        TEST_F(SysClaimGrace, a_claim_waits_for_the_line_a_peer_s_handler_still_holds)
        {
            release_under_the_peer();
            EXPECT_EQ(claim_under_the_peer(LINE), 0);
            EXPECT_TRUE(g_waited_open) << "the caller's core took no interrupt while it waited";
        }

        TEST_F(SysClaimGrace, a_line_whose_create_was_refused_is_claimed_again_and_created_with)
        {
            ASSERT_TRUE(irq_attach(LINE_CARRIER, stand_in_the_handler, nullptr));
            g_waited_open = false;
            g_waited_line = LINE;
            peer_enters();
            ASSERT_TRUE(g_peer_inside);
            // Past the read of its arguments, which are on the same page: its last step.
            refuse_acquire(uva(MAIN_OUT), 1, 1);
            kos_task_t t = KOS_TASK_NONE;
            EXPECT_EQ(create_drv(&t), -KOS_EFAULT);
            {
                IrqLock lock;
                EXPECT_EQ(task_decl_state(0), 0);
                EXPECT_EQ(task_irq_retiring(task_decl_record(0))->head, nullptr) << "the line is charged to it";
            }
            EXPECT_EQ(claim_under_the_peer(LINE), 0);
            EXPECT_TRUE(g_waited_open) << "fixture: no grace held the line";
        }

        // The released binding holds its slot and its charge until the grace ends.
        TEST_F(SysClaimGrace, a_claim_of_another_line_waits_for_the_budget_a_release_still_holds)
        {
            for (int line = OTHER_CORE_LINE; task_admit(task_, BudgetKind::IRQ_BINDINGS, 2); line++)
            {
                uint32_t cap = KCAP_INVALID;
                ASSERT_EQ(irq_claim(main_, line, 0, &cap), 0);
            }
            release_under_the_peer();
            EXPECT_EQ(claim_under_the_peer(CONSOLE_LINE), 0);
            EXPECT_TRUE(g_waited_open);
        }

        TEST_F(SysClaimGrace, a_claim_past_the_budget_is_refused_and_opens_no_window)
        {
            uint32_t cap = KCAP_INVALID;
            for (int line = OTHER_CORE_LINE; task_admit(task_, BudgetKind::IRQ_BINDINGS, 1); line++)
            {
                ASSERT_EQ(irq_claim(main_, line, 0, &cap), 0);
            }
            g_windows = 0;
            EXPECT_EQ(err(call_as(main_, KOS_SYS_IRQ_CLAIM, LINE, KOS_IRQ_EDGE)), -KOS_EAGAIN);
            EXPECT_EQ(g_windows, 0u);
        }

        TEST_F(SysClaimGrace, a_full_budget_is_refused_at_once_whatever_another_task_releases)
        {
            uint32_t cap = KCAP_INVALID;
            int line = OTHER_CORE_LINE;
            for (; task_admit(task_, BudgetKind::IRQ_BINDINGS, 1); line++)
            {
                ASSERT_EQ(irq_claim(main_, line, 0, &cap), 0);
            }
            Thread* const other = entry_of(new_task(main_, 0, 0, 0));
            ASSERT_NE(other, nullptr);
            testfix::seat_authority(other, AUTH_IRQ);
            other->affinity = 1u;
            running() = other;
            uint32_t theirs = KCAP_INVALID;
            ASSERT_EQ(irq_claim(other, LINE, 0, &theirs), 0);
            ASSERT_TRUE(irq_attach(LINE_CARRIER, stand_in_the_handler, nullptr));
            peer_enters();
            ASSERT_TRUE(g_peer_inside);
            {
                IrqLock lock;
                ASSERT_EQ(handle_close(other, theirs, lock), 0);
            }
            ASSERT_TRUE(irq_line_retiring(LINE)) << "fixture: no release under way";
            running() = main_;
            g_windows = 0;
            EXPECT_EQ(err(call_as(main_, KOS_SYS_IRQ_CLAIM, line, KOS_IRQ_EDGE)), -KOS_EAGAIN);
            EXPECT_EQ(g_windows, 0u) << "waited for a release that gives this task nothing";
        }

        TEST_F(SysClaimGrace, a_claimer_slain_waiting_leaves_the_line_free)
        {
            // Outlives the claimer, whose space it keeps.
            Thread* const other = member(4, 1, task_);
            testfix::seat_authority(main_, AUTH_MEMORY | AUTH_TASKS | AUTH_IRQ);
            release_under_the_peer();
            on_window(slay_the_waiter);
            run_noreturn([]() { (void)call_as(running(), KOS_SYS_IRQ_CLAIM, LINE, KOS_IRQ_EDGE); });
            on_window(nullptr);
            EXPECT_TRUE(g_waited_open) << "fixture: the call opened no window";
            peer_leaves();
            other->affinity = 1u;
            uint32_t line = KCAP_INVALID;
            EXPECT_EQ(irq_claim(other, LINE, 0, &line), 0);
            running() = main_;
        }
    }
}
