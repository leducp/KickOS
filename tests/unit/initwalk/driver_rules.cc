// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Drivers under the init, over the scripted kernel, which models what a create applies: `golden_xmc`
// (console and spi0, then sensor using spi0, app using sensor, and health watching spi0 and sensor),
// `program_console`, a console ahead of the arm64 golden's tasks on four cores, and `driver_restart` (drv
// with one restart, a client of it and a watcher of it).

#include "harness.h"

#include <kickos/sys/errno.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <string>
#include <vector>

namespace
{
    using harness::creates_of;
    using harness::Outcome;

    constexpr uint32_t KEPT = KOS_CAP_SIGNAL | KOS_CAP_TRANSFER | KOS_CAP_HANDOUT;

    using Driver = harness::Fixture;

    // The zero-length sends on stdout, a probe of the console.
    std::vector<fake::Call> probes()
    {
        std::vector<fake::Call> out;
        for (fake::Call const& c : fake::calls_of("kos_send"))
        {
            if (c.args[1] == 0u)
            {
                out.push_back(c);
            }
        }
        return out;
    }

    // How far past the clock at call `c` its argument `i`, a deadline, lies.
    uint64_t span_of(fake::Call const& c, size_t i)
    {
        return c.args.at(i) - c.at;
    }

    uint32_t rights_of(kos_cap_t cap)
    {
        for (fake::Cap const& c : fake::table())
        {
            if (c.handle == cap)
            {
                return c.rights;
            }
        }
        return 0u;
    }

    // The calls of the `n`-th start of the console `name`, from its hand-over up to the first read of the
    // task's state.
    std::vector<std::string> start_of(char const* name, size_t n)
    {
        std::vector<fake::Call> const& all = fake::calls();
        size_t creates = 0;
        size_t at = all.size();
        for (size_t i = 0; i < all.size() and at == all.size(); i++)
        {
            if (all[i].fn == "kos_task_create" and all[i].text == name)
            {
                if (creates == n)
                {
                    at = i;
                }
                creates++;
            }
        }
        std::vector<std::string> out;
        size_t first = at;
        while (first > 0u and all[first].fn != "kos_console_publish")
        {
            first--;
        }
        if (at == all.size())
        {
            return out;
        }
        for (size_t i = first; i < all.size(); i++)
        {
            fake::Call const& c = all[i];
            if (c.fn == "kos_thread_self")
            {
                continue;
            }
            out.push_back(c.fn);
            if (c.fn == "kos_task_state")
            {
                break;
            }
        }
        return out;
    }

    // The console handed over, its line claimed and bound to its bit, the create, what the start made closed,
    // the WAIT the hand-over seated dropped, the task watched, and waited for.
    std::vector<std::string> const CONSOLE_START = {
        "kos_console_publish", "kos_irq_claim", "kos_notify_badge", "kos_watch", "kos_handle_close",
        "kos_task_create", "kos_handle_close", "kos_cap_narrow", "kos_watch", "kos_handle_close", "kos_notify_wait",
        "kos_task_state"};
    // The same above one core, where the init pinned itself to the line's core first.
    std::vector<std::string> const PINNED_START = {
        "kos_console_publish", "kos_irq_claim", "kos_notify_badge", "kos_watch", "kos_handle_close",
        "kos_task_create", "kos_handle_close", "kos_cap_narrow", "kos_thread_affinity", "kos_watch",
        "kos_handle_close", "kos_notify_wait", "kos_task_state"};

    // The init's capability on the endpoint the console's receiver holds.
    fake::Cap const* console_endpoint()
    {
        int64_t const object = fake::stdout_object();
        for (fake::Cap const& c : fake::table())
        {
            if (static_cast<int64_t>(c.object) == object)
            {
                return &c;
            }
        }
        return nullptr;
    }

    // The line of `system`'s console driver.
    int console_line_of(systems::System const& system)
    {
        auto const tasks = reinterpret_cast<kos_table_task const*>(*system.table + 1);
        auto const grants = reinterpret_cast<kos_table_grant const*>(tasks + (*system.table)->task_count);
        kos_table_task const& t = tasks[harness::index_of(system, "console")];
        for (uint16_t k = 0; k < t.grant_count; k++)
        {
            if (grants[t.first_grant + k].kind == KOS_GRANT_LINE)
            {
                return grants[t.first_grant + k].line;
            }
        }
        return -1;
    }

    TEST_F(Driver, a_console_is_handed_over_then_created_with_what_its_composition_gives_it)
    {
        use("golden_xmc");
        fake::script({step::ready_all(), step::ready_all(), step::ready_all()});
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::IDLE) << outcome.message;

        EXPECT_EQ(start_of("console", 0), CONSOLE_START);
        fake::Thread const* const entry = fake::spawned("console").at(0);
        ASSERT_EQ(entry->caps.size(), 3u) << "its events, its line and its endpoint";
        EXPECT_EQ(fake::objects()[entry->caps[1].object].kind, fake::Kind::LINE);
        EXPECT_EQ(entry->caps[2].rights, static_cast<uint32_t>(KOS_CAP_WAIT));
        ASSERT_EQ(entry->windows.size(), 2u) << "its registers and its status block";
        EXPECT_EQ(entry->windows[0].address, reinterpret_cast<void*>(0x40030000u));
        ASSERT_FALSE(fake::tasks().empty());
        EXPECT_EQ(fake::tasks()[0].ceiling, 12u);

        // Narrowed at the end of its handover, never closed: HANDOUT stays with the init.
        fake::Cap const* const ep = console_endpoint();
        ASSERT_NE(ep, nullptr);
        EXPECT_EQ(ep->rights, KEPT);
        EXPECT_TRUE(probes().empty()) << "the handover reads the task's readiness";
    }

    TEST_F(Driver, a_driver_runs_on_its_declared_core)
    {
        harness::Patched patched{systems::find("golden_xmc")};
        patched.task("spi0").core_mask = 1u << 0;
        use(patched);
        fake::script({step::ready_all()});
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::IDLE) << outcome.message;
        EXPECT_EQ(fake::instance("spi0")->core_mask, 1u << 0) << "the task's grant narrowed to it";
        EXPECT_EQ(fake::instance("console")->core_mask, 0xFFFFFFFFu) << "the console declares none";
    }

    TEST_F(Driver, a_create_the_kernel_refuses_is_restarted_then_dead_for_good)
    {
        use("golden_xmc");
        fake::refuse_if("kos_task_create", -KOS_ENOMEM, 4,
                        [](fake::Call const& c)
                        {
                            return c.text == "spi0";
                        });
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::IDLE) << outcome.message;
        kickos::init::StatusFields const spi = status("spi0");
        EXPECT_EQ(spi.deaths, 4u);
        EXPECT_EQ(spi.restarts_left, 0u);
        EXPECT_EQ(spi.state, 0u);
        EXPECT_TRUE(fake::spawned("spi0").empty());
        EXPECT_TRUE(fake::slays().empty()) << "a refused create leaves no task to slay";
        EXPECT_EQ(fake::spawned("sensor").size(), 1u) << "its client runs without it";
        EXPECT_EQ(fake::calls_of("kos_notify").size(), 4u) << "health, which watches spi0, told of each";
        EXPECT_NE(fake::console().find("init: `spi0` failed to start: kos_task_create answered -12\n"),
                  std::string::npos)
            << fake::console();
        // The bus and its hold endpoint stay for its clients, and nobody can serve them any more.
        kickos::init::TaskRecord const& bus = harness::record(harness::index_of(*system_, "spi0"));
        for (kos_cap_t const kept : {bus.endpoint, bus.hold})
        {
            EXPECT_EQ(rights_of(kept), static_cast<uint32_t>(KOS_CAP_SIGNAL | KOS_CAP_TRANSFER));
        }
        EXPECT_EQ(fake::calls_of("kos_handle_close").size(),
                  fake::calls_of("kos_notify_badge").size() + fake::calls_of("kos_endpoint_badge").size()
                      + fake::calls_of("kos_irq_claim").size())
            << "every copy and line a refused start made goes back";
    }

    TEST_F(Driver, a_create_answered_eagain_waits_on_the_instance_watch_then_starts_at_its_bit)
    {
        use("golden_xmc");
        uint16_t const spi = harness::index_of(*system_, "spi0");
        fake::retire("spi0");
        fake::script({step::nothing(),
                      [this, spi]
                      {
                          EXPECT_EQ(harness::record(spi).phase, kickos::init::Phase::STARTWAIT);
                          EXPECT_EQ(harness::watches_held(), 1u);
                          EXPECT_TRUE(fake::spawned("spi0").empty());
                          EXPECT_EQ(status("spi0").state, kickos::init::STATUS_ALIVE);
                          EXPECT_EQ(fake::spawned("sensor").size(), 1u) << "its client waited with it";
                          fake::retired("spi0");
                      },
                      step::ready_all(), step::ready_all()});
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::IDLE) << outcome.message;
        std::vector<fake::Call> const creates = creates_of("spi0");
        ASSERT_EQ(creates.size(), 2u) << "refused, then started at the bit";
        std::vector<fake::Call> const watches = harness::instance_watches();
        ASSERT_EQ(watches.size(), 1u);
        EXPECT_EQ(watches[0].args[2], spi) << "its number in the table";
        EXPECT_EQ(fake::spawned("spi0").size(), 1u);
        EXPECT_EQ(status("spi0").deaths, 0u);
        EXPECT_EQ(harness::watches_held(), 0u);
        EXPECT_TRUE(fake::calls_of("kos_sleep_for").empty());
        EXPECT_TRUE(fake::slays().empty());
    }

    TEST_F(Driver, a_second_eagain_after_nothing_in_the_way_is_a_failed_start)
    {
        use("golden_xmc");
        fake::refuse_if("kos_task_create", -KOS_EAGAIN, 2,
                        [](fake::Call const& c)
                        {
                            return c.text == "spi0";
                        });
        fake::script({step::ready_all(), step::ready_all()});
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::IDLE) << outcome.message;
        std::vector<fake::Call> const watches = harness::instance_watches();
        ASSERT_EQ(watches.size(), 1u);
        EXPECT_EQ(watches[0].result, -KOS_EALREADY);
        EXPECT_EQ(creates_of("spi0").size(), 3u) << "the create, its one retry, then the restart's";
        EXPECT_EQ(status("spi0").deaths, 1u);
        EXPECT_EQ(fake::spawned("spi0").size(), 1u);
        EXPECT_NE(fake::console().find("init: `spi0` failed to start: kos_task_create answered -11\n"),
                  std::string::npos)
            << fake::console();
        EXPECT_TRUE(fake::calls_of("kos_sleep_for").empty());
    }

    TEST_F(Driver, a_driver_that_ends_is_restarted)
    {
        use("driver_restart");
        fake::script({step::ready_all(), step::ready_all(),
                      // A member traps: the kernel ends the task with a fault, then reports it dead.
                      step::end("drv", KOS_EXIT_FAULT), step::die("drv"), step::ready_all(),
                      step::end("drv", KOS_EXIT_FAULT), step::die("drv"), step::nothing()});
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::IDLE) << outcome.message;
        EXPECT_EQ(fake::spawned("drv").size(), 2u) << "created again from its declaration";
        EXPECT_EQ(fake::releases().size(), 2u);
        kickos::init::StatusFields const drv = status("drv");
        EXPECT_EQ(drv.deaths, 2u);
        EXPECT_EQ(drv.state, 0u);
        EXPECT_EQ(fake::calls_of("kos_notify").size(), 2u) << "the watcher told of each death";
        // The count spent, the init's HANDOUT goes, so the client's calls are refused.
        int64_t const ep = static_cast<int64_t>(fake::spawned("drv").at(0)->caps.at(0).object);
        EXPECT_FALSE(fake::handout(static_cast<size_t>(ep)));
    }

    TEST_F(Driver, each_create_of_a_task_carries_its_pins)
    {
        use("driver_restart");
        fake::script({step::ready_all(), step::ready_all(), step::end("drv", KOS_EXIT_FAULT), step::die("drv"),
                      step::ready_all(), step::nothing()});
        ASSERT_EQ(run().kind, Outcome::Kind::IDLE);
        // P5.8 is pin 88 and P5.9 pin 89 of the XMC4800.
        std::vector<std::vector<uintptr_t>> pins;
        for (fake::Call const& c : fake::calls_of("kos_task_create"))
        {
            if (c.text == "drv" or c.text == "client")
            {
                pins.push_back({c.args.at(6), c.args.at(7)});
            }
        }
        EXPECT_EQ(pins, (std::vector<std::vector<uintptr_t>>{{1u, 88u}, {1u, 89u}, {1u, 88u}}));
    }

    TEST_F(Driver, a_restart_waits_for_a_member_still_sweeping)
    {
        use("driver_restart");
        fake::script({step::ready_all(), step::ready_all(),
                      []
                      {
                          // A member traps: the group is cancelled and the entry's sweep is slow.
                          fake::stall("drv");
                          fake::cancel("drv", KOS_EXIT_FAULT);
                      },
                      []
                      {
                          EXPECT_EQ(fake::spawned("drv").size(), 1u) << "no restart while a member sweeps";
                          EXPECT_TRUE(fake::releases().empty());
                          fake::sweep("drv");
                      },
                      step::ready_all(), step::nothing()});
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::IDLE) << outcome.message;
        EXPECT_EQ(fake::spawned("drv").size(), 2u);
        EXPECT_EQ(fake::releases().size(), 1u);
        EXPECT_TRUE(fake::slays().empty()) << "an ended task is never slain";
        EXPECT_EQ(status("drv").deaths, 1u);
    }

    // A start that only waits on its instance's watch gives the console back and keeps no WAIT either.
    TEST_F(Driver, a_console_start_waiting_on_its_instance_watch_leaves_the_init_no_receiver)
    {
        use("golden_xmc");
        uint16_t const console = harness::index_of(*system_, "console");
        fake::retire("console");
        fake::script({[console]
                      {
                          EXPECT_EQ(harness::record(console).phase, kickos::init::Phase::STARTWAIT);
                          EXPECT_EQ(rights_of(harness::record(console).endpoint), KEPT);
                          fake::retired("console");
                      },
                      step::ready_all(), step::ready_all()});
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::IDLE) << outcome.message;
        ASSERT_EQ(creates_of("console").size(), 2u) << "refused, then started at the bit";
        fake::Cap const* const ep = console_endpoint();
        ASSERT_NE(ep, nullptr);
        EXPECT_EQ(ep->rights, KEPT);
    }

    // The console's rules, on one core and on four.
    class Console : public Driver, public ::testing::WithParamInterface<char const*>
    {
    };

    std::string kind_of(::testing::TestParamInfo<char const*> const& p)
    {
        if (std::string{p.param} == "program_console")
        {
            return "four_cores";
        }
        return "one_core";
    }

    INSTANTIATE_TEST_SUITE_P(Cores, Console, ::testing::Values("golden_xmc", "program_console"), kind_of);

    TEST_P(Console, a_restart_repeats_the_hand_over)
    {
        harness::Patched patched{systems::find(GetParam())};
        patched.task("console").restart_max = 1u;
        use(patched);
        fake::script({step::ready_all(), step::ready_all(), step::die("console"), step::ready_all(),
                      step::nothing()});
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::IDLE) << outcome.message;
        std::vector<std::string> expected = CONSOLE_START;
        if (std::string{GetParam()} == "program_console")
        {
            expected = PINNED_START;
        }
        EXPECT_EQ(start_of("console", 0), expected);
        EXPECT_EQ(start_of("console", 1), expected);
        EXPECT_EQ(fake::reclaims(), 1u) << "the kernel took the console back at the death";
        fake::Cap const* const ep = console_endpoint();
        ASSERT_NE(ep, nullptr);
        EXPECT_EQ(ep->rights, KEPT);
        EXPECT_EQ(fake::spawned("console").size(), 2u);
        EXPECT_EQ(status("console").deaths, 1u);
        EXPECT_EQ(status("console").state, kickos::init::STATUS_ALIVE);
    }

    // The console's own line is the kernel's until the hand-over.
    TEST_P(Console, a_line_the_kernel_holds_is_claimed_past_the_hand_over)
    {
        use(GetParam());
        fake::console_line(console_line_of(*system_));
        fake::script({step::ready_all(), step::ready_all(), step::ready_all()});
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::IDLE) << outcome.message;
        EXPECT_EQ(status("console").deaths, 0u);
        EXPECT_EQ(fake::spawned("console").size(), 1u);
    }

    // The console's registers still held by the last driver's dying thread: no failed start, but a
    // wait for what is in the way, or one more try once nothing is.
    TEST_P(Console, a_hand_over_the_last_task_is_in_the_way_of_is_no_failed_start)
    {
        use(GetParam());
        fake::refuse_if("kos_console_publish", -KOS_EBUSY, 1, [](fake::Call const&) { return true; });
        fake::script({step::ready_all(), step::ready_all(), step::ready_all()});
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::IDLE) << outcome.message;
        ASSERT_EQ(harness::instance_watches().size(), 1u);
        EXPECT_EQ(fake::calls_of("kos_console_publish").size(), 2u);
        EXPECT_EQ(status("console").deaths, 0u);
        EXPECT_EQ(fake::spawned("console").size(), 1u);
    }

    // Past the hand-over a refusal gives the console back, whichever call answers it: the init's
    // report of it reaches the kernel's console.
    TEST_P(Console, a_start_refused_past_the_hand_over_gives_the_console_back)
    {
        for (char const* const call : {"kos_task_create", "kos_irq_claim"})
        {
            harness::Patched patched{systems::find(GetParam())};
            patched.task("console").restart_max = 0u;
            use(patched);
            fake::console_line(console_line_of(*system_));
            fake::refuse_if(call, -KOS_ENOMEM, 1,
                            [this](fake::Call const& c)
                            {
                                return not fake::calls_of("kos_console_publish").empty()
                                       and (c.text == "console" or c.fn == "kos_irq_claim");
                            });
            Outcome const outcome = run();
            ASSERT_EQ(outcome.kind, Outcome::Kind::IDLE) << outcome.message;
            EXPECT_EQ(status("console").deaths, 1u) << call;
            EXPECT_NE(fake::console().find(std::string{"init: `console` failed to start: "} + call
                                           + " answered -12\n"),
                      std::string::npos)
                << fake::console();
        }
    }

    // The same on a restart: the hand-over undone leaves the console a dead task's, which the kernel took
    // back. The init's own WAIT goes before it says why, on that console.
    TEST_P(Console, a_restart_refused_past_the_hand_over_says_why_on_the_reclaimed_console)
    {
        for (char const* const call : {"kos_task_create", "kos_irq_claim"})
        {
            harness::Patched patched{systems::find(GetParam())};
            patched.task("console").restart_max = 1u;
            use(patched);
            uint64_t const line = static_cast<uint64_t>(console_line_of(*system_));
            fake::refuse_if(call, -KOS_ENOMEM, 1,
                            [line](fake::Call const& c)
                            {
                                return fake::spawned("console").size() == 1u
                                       and (c.text == "console" or (c.fn == "kos_irq_claim" and c.args[0] == line));
                            });
            fake::script({step::ready_all(), step::ready_all(), step::die("console"), step::nothing()});
            Outcome const outcome = run();
            ASSERT_EQ(outcome.kind, Outcome::Kind::IDLE) << outcome.message;
            EXPECT_EQ(fake::reclaims(), 1u) << "the restart did not begin at a reclaimed console";
            EXPECT_EQ(fake::spawned("console").size(), 1u) << call;
            std::vector<std::string> const seq = fake::sequence({"kos_cap_narrow", "kos_send"});
            ASSERT_FALSE(seq.empty());
            EXPECT_EQ(seq.back(), "kos_send") << "the failure was reported before the narrow";
            EXPECT_NE(fake::console().find(std::string{"init: `console` failed to start: "} + call
                                           + " answered -12\n"),
                      std::string::npos)
                << fake::console();
            EXPECT_EQ(status("console").deaths, 2u);
            EXPECT_EQ(status("console").state, 0u);
        }
    }

    bool every_wait_has_no_deadline()
    {
        for (fake::Call const& w : fake::calls_of("kos_notify_wait"))
        {
            if (static_cast<int64_t>(w.args[1]) != KOS_NEVER.ns)
            {
                return false;
            }
        }
        return true;
    }

    // No later start runs before the console is ready, however long its bring-up takes.
    TEST_P(Console, a_task_that_is_not_ready_holds_every_later_start_with_no_deadline)
    {
        fake::Config c = harness::config(systems::find(GetParam()));
        c.console_receives = false;
        use(GetParam(), c);
        fake::script({[] { fake::advance(std::chrono::nanoseconds(std::chrono::seconds(10)).count()); }});
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::IDLE) << outcome.message;
        EXPECT_TRUE(every_wait_has_no_deadline());
        EXPECT_TRUE(fake::slays().empty()) << "a slow bring-up was slain";
        EXPECT_EQ(fake::calls_of("kos_task_create").size(), 1u) << "a later task started before the console was ready";
        EXPECT_EQ(status("console").deaths, 0u);
        EXPECT_EQ(status("console").state, kickos::init::STATUS_ALIVE);
    }

    TEST_F(Driver, a_console_ready_late_is_handed_over)
    {
        fake::Config c = harness::config(systems::find("golden_xmc"));
        c.console_receives = false;
        use("golden_xmc", c);
        fake::script({[]
                      {
                          fake::advance(std::chrono::nanoseconds(std::chrono::seconds(10)).count());
                          fake::set_console_receives(true);
                      },
                      step::ready_all(), step::ready_all()});
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::IDLE) << outcome.message;
        EXPECT_TRUE(fake::slays().empty());
        EXPECT_EQ(creates_of("spi0").size(), 1u) << "the walk went on past the handover";
        EXPECT_EQ(status("console").deaths, 0u);
    }

    // While the console is not ready the init still serves the tasks above it, one the console may be calling
    // included, and keeps its own lines, which would wait on that console.
    TEST_F(Driver, a_server_above_the_console_is_restarted_while_the_console_is_not_ready)
    {
        fake::Config c = harness::config(systems::find("console_uses_log"));
        c.console_receives = false;
        use("console_uses_log", c);
        fake::script({step::die("log"),
                      []
                      {
                          EXPECT_EQ(fake::spawned("log").size(), 2u);
                          EXPECT_EQ(fake::calls_of("kos_task_create").size(), 3u) << "a later task started";
                          EXPECT_TRUE(fake::calls_of("kos_send").empty());
                          fake::refuse_if("kos_task_create", -KOS_ENOMEM, 1,
                                          [](fake::Call const& call) { return call.text == "log"; });
                          fake::die("log");
                      },
                      []
                      {
                          // Its failed start is tried again at the next event or 100 ms later.
                          EXPECT_EQ(fake::spawned("log").size(), 2u);
                          EXPECT_EQ(fake::calls_of("kos_task_create").size(), 4u) << "a later task started";
                          fake::set_console_receives(true);
                      },
                      step::nothing()});
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::IDLE) << outcome.message;
        EXPECT_EQ(fake::spawned("console").size(), 1u);
        EXPECT_EQ(fake::spawned("app").size(), 1u) << "the walk went on past the handover";
        EXPECT_FALSE(fake::calls_of("kos_send").empty()) << "the init never said that log died";
    }

    // No line can be sent before the console receives, and the init goes on without one.
    TEST_F(Driver, reports_past_the_queue_are_dropped_and_counted_while_the_console_is_not_ready)
    {
        constexpr uint32_t DEATHS = 11;
        harness::Patched patched{systems::find("console_uses_log")};
        patched.task("log").restart_max = KOS_RESTART_ALWAYS;
        use(patched);
        fake::set_console_receives(false);
        uint64_t const before = fake::now();
        std::vector<step::Step> steps(DEATHS, step::die("log"));
        steps.push_back([before]
                        {
                            EXPECT_EQ(fake::spawned("log").size(), DEATHS + 1u);
                            EXPECT_TRUE(fake::calls_of("kos_send").empty());
                            EXPECT_EQ(fake::now(), before) << "the init waited on the console";
                            fake::set_console_receives(true);
                        });
        steps.push_back(step::nothing());
        fake::script(steps);
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::IDLE) << outcome.message;
        std::string const all = fake::console();
        size_t lines = 0;
        for (size_t at = all.find("`log` is dead"); at != std::string::npos; at = all.find("`log` is dead", at + 1u))
        {
            lines++;
        }
        EXPECT_EQ(lines, 8u) << all;
        EXPECT_NE(all.find("init: 3 more lines lost while the console started\n"), std::string::npos) << all;
    }

    // The task `ends` names, above the console, returns before the console is ready.
    TEST_F(Driver, the_end_of_the_system_waits_for_no_console_that_is_not_ready)
    {
        harness::Patched patched{systems::find("console_uses_log")};
        patched.header().flags = KOS_TABLE_ENDS_TASK;
        patched.header().ends_task = harness::index_of(patched.system(), "log");
        use(patched);
        fake::set_console_receives(false);
        uint64_t const before = fake::now();
        fake::script({step::end("log", KOS_EXIT_FAULT), step::die("log"), step::end("log", 0)});
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::SHUTDOWN) << outcome.message;
        EXPECT_EQ(outcome.status, 0);
        EXPECT_TRUE(fake::calls_of("kos_send").empty());
        EXPECT_TRUE(fake::calls_of("kos_call").empty());
        EXPECT_EQ(fake::now(), before);
    }

    // A console that ends before it is ready at every start holds the later tasks back once, and its own
    // restarts are paced.
    TEST_P(Console, a_console_failing_every_start_always_holds_back_no_other)
    {
        constexpr uint32_t FAILURES = 5;
        harness::Patched patched{systems::find(GetParam())};
        patched.task("console").restart_max = KOS_RESTART_ALWAYS;
        use(patched);
        fake::set_console_receives(false);
        std::vector<size_t> others;
        std::vector<step::Step> steps;
        for (uint32_t k = 0; k < FAILURES; k++)
        {
            steps.push_back([&others]
                            {
                                others.push_back(fake::spawned("sensor").size());
                                if (fake::instance("console") != nullptr)
                                {
                                    fake::die("console");
                                }
                            });
            steps.push_back(step::nothing());
        }
        fake::script(steps);
        uint64_t const before = fake::now();
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::IDLE) << outcome.message;
        ASSERT_EQ(others.size(), FAILURES);
        EXPECT_EQ(others[0], 0u);
        EXPECT_EQ(others[1], 1u) << "held back past the first failed start";
        EXPECT_GE(status("console").deaths, 2u);
        EXPECT_GE(fake::now() - before, 90000000u * (status("console").deaths - 1u)) << "restarted with no pause";
        std::string const line = "init: `console` failed to start: ";
        size_t const first = fake::console().find(line);
        ASSERT_NE(first, std::string::npos) << fake::console();
        EXPECT_EQ(fake::console().find(line, first + 1u), std::string::npos) << fake::console();
    }

    TEST_P(Console, a_task_that_ends_before_it_is_ready_is_a_failed_start_reported_after_its_death)
    {
        harness::Patched patched{systems::find(GetParam())};
        patched.task("console").restart_max = 0u;
        use(patched);
        fake::set_console_receives(false);
        fake::on_spawn = [](fake::Thread const&)
        {
            if (fake::instance("console") != nullptr)
            {
                fake::stall("console");
            }
        };
        size_t died = 0;
        fake::script({
            []
            {
                fake::on_spawn = nullptr;
                fake::cancel("console", 1);
            },
            [&died]
            {
                died = fake::calls().size();
                fake::sweep("console");
            },
        });
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::IDLE) << outcome.message;
        ASSERT_NE(died, 0u) << "the handover did not wait for the death";
        std::vector<fake::Call> const& calls = fake::calls();
        for (size_t k = 0; k < died and k < calls.size(); k++)
        {
            EXPECT_NE(calls[k].fn, "kos_task_kill") << "slain before its death";
            EXPECT_FALSE(calls[k].fn == "kos_send" and calls[k].args[1] != 0u) << "reported before its death";
        }
        EXPECT_TRUE(every_wait_has_no_deadline());
        EXPECT_TRUE(probes().empty());
        EXPECT_EQ(status("console").deaths, 1u);
        EXPECT_EQ(status("console").state, 0u);
        EXPECT_NE(fake::console().find("init: `console` failed to start: it ended with status 1 before its first "
                                       "receive\n"),
                  std::string::npos)
            << fake::console();
    }

    // The console's task is the one `ends` names, and returns 0 ahead of its first receive.
    TEST_P(Console, a_clean_end_of_the_ends_task_before_it_is_ready_ends_the_system)
    {
        harness::Patched patched{systems::find(GetParam())};
        patched.task("console").restart_max = KOS_RESTART_ALWAYS;
        patched.header().flags = KOS_TABLE_ENDS_TASK;
        patched.header().ends_task = harness::index_of(patched.system(), "console");
        use(patched);
        fake::set_console_receives(false);
        fake::script({step::end("console", 0), step::die("console")});
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::SHUTDOWN) << outcome.message;
        EXPECT_EQ(outcome.status, 0);
        EXPECT_EQ(creates_of("console").size(), 1u);
    }

    // The same with no restart left: the system ends with the status of the task.
    TEST_P(Console, a_failed_end_of_the_ends_task_before_it_is_ready_ends_the_system_with_its_status)
    {
        harness::Patched patched{systems::find(GetParam())};
        patched.task("console").restart_max = 0u;
        patched.header().flags = KOS_TABLE_ENDS_TASK;
        patched.header().ends_task = harness::index_of(patched.system(), "console");
        use(patched);
        fake::set_console_receives(false);
        fake::script({step::end("console", 3), step::die("console")});
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::SHUTDOWN) << outcome.message;
        EXPECT_EQ(outcome.status, 3);
    }

    struct Ending
    {
        char const* system;
        bool receives;
    };

    class Drain : public Driver, public ::testing::WithParamInterface<Ending>
    {
    };

    TEST_P(Drain, the_ending_drains_the_console_with_one_bounded_call)
    {
        harness::Patched patched{systems::find(GetParam().system)};
        patched.header().flags = KOS_TABLE_ENDS_TASK;
        patched.header().ends_task = harness::index_of(patched.system(), "app");
        fake::Config c = harness::config(patched.system());
        system_ = &patched.system();
        fake::reset(c);
        uint64_t ended = 0;
        bool const receives = GetParam().receives;
        fake::script({step::ready_all(), step::ready_all(),
                      [&ended, receives]
                      {
                          ended = fake::now();
                          // A console that stops taking what it is sent, its receiver alive.
                          fake::set_console_receives(receives);
                          fake::end("app", 3);
                      }});
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::SHUTDOWN) << outcome.message;
        EXPECT_EQ(outcome.status, 3);
        EXPECT_TRUE(probes().empty());
        std::vector<fake::Call> const drains = fake::calls_of("kos_call");
        ASSERT_EQ(drains.size(), 1u);
        EXPECT_EQ(drains[0].args[0], KOS_CAP_STDOUT);
        uint64_t const probe_ns = static_cast<uint64_t>(std::chrono::nanoseconds(std::chrono::seconds{1}).count());
        EXPECT_EQ(span_of(drains[0], 2), probe_ns);
        EXPECT_LE(fake::now() - ended, probe_ns);
    }

    INSTANTIATE_TEST_SUITE_P(Console, Drain, ::testing::Values(Ending{"golden_xmc", true}, Ending{"golden_xmc", false},
                                                               Ending{"program_console", true}),
                             [](::testing::TestParamInfo<Ending> const& p)
                             {
                                 std::string const kind = kind_of({p.param.system, p.index});
                                 if (p.param.receives)
                                 {
                                     return kind + "_taken";
                                 }
                                 return kind + "_stalled";
                             });

    TEST_F(Driver, no_drain_without_a_console_driver)
    {
        use("default_qemu_arm64");
        fake::script({step::end("main", 0)});
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::SHUTDOWN) << outcome.message;
        EXPECT_TRUE(probes().empty());
        EXPECT_TRUE(fake::calls_of("kos_call").empty());
    }
}
