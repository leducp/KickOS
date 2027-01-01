// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The init's walk against the scripted kernel, rule by rule.
// The systems are emitted by the tool: the goldens, the board defaults, `alarm` (the
// arm64 golden whose sensor takes the RTC's alarm line on core 1), `init_priority` (the arm64
// golden stating `init: { priority: 7 }`), and `chain` and `chain_ends` (sensor and slow serve,
// mid uses sensor and serves, late uses both servers, top uses mid, and watcher watches sensor,
// mid, top and late, in that order).

#include "harness.h"

#include <kickos/sys/errno.h>
#include <kickos/sys/rights.h>
#include <kickos/sys/init_status.h>

#include <gtest/gtest.h>

#include <chrono>
#include <string>
#include <vector>

namespace
{
    using harness::creates_of;
    using harness::Outcome;
    using kickos::init::StatusFields;
    using Steps = std::vector<std::function<void()>>;

    constexpr kos_cap_t CAP0 = KOS_SPAWN_DELEGATED_CAP0;

    struct TableView
    {
        kos_table_header const* header;
        kos_table_task const* tasks;
        kos_table_grant const* grants;
        kos_table_region const* regions;
    };

    TableView view(systems::System const& system)
    {
        TableView v;
        v.header = *system.table;
        v.tasks = reinterpret_cast<kos_table_task const*>(v.header + 1);
        v.grants = reinterpret_cast<kos_table_grant const*>(v.tasks + v.header->task_count);
        auto const refs = reinterpret_cast<kos_table_ref const*>(v.grants + v.header->grant_count);
        v.regions = reinterpret_cast<kos_table_region const*>(refs + v.header->ref_count);
        return v;
    }

    // The names of the entry threads spawned so far, in order.
    std::vector<std::string> spawned()
    {
        std::vector<std::string> names;
        for (fake::Thread const& t : fake::threads())
        {
            names.push_back(t.name);
        }
        return names;
    }

    size_t starts(char const* name)
    {
        return fake::spawned(name).size();
    }

    // The init's served endpoint object for the task spawned as `name`, from its first spawn.
    size_t served_object(char const* name, uint16_t slot)
    {
        return fake::spawned(name).at(0)->caps.at(slot).object;
    }

    using Walk = harness::Fixture;

    void expect_idle(Outcome const& outcome)
    {
        EXPECT_EQ(outcome.kind, Outcome::Kind::IDLE) << outcome.message;
    }

    // --- boot --------------------------------------------------------------------------------

    TEST_F(Walk, boot_holds_what_the_table_needs_in_order)
    {
        use("golden_arm64");
        expect_idle(run());
        std::vector<std::string> const boot = fake::sequence(
            {"kos_notify_create", "kos_ram_alloc", "kos_mem_self_grant", "kos_endpoint_create",
             "kos_cap_narrow", "kos_task_create"});
        std::vector<std::string> const expected = {
            "kos_notify_create", "kos_ram_alloc", "kos_mem_self_grant", "kos_ram_alloc",
            "kos_mem_self_grant", "kos_ram_alloc", "kos_ram_alloc", "kos_ram_alloc", "kos_ram_alloc",
            "kos_endpoint_create", "kos_cap_narrow", "kos_notify_create"};
        ASSERT_GE(boot.size(), expected.size());
        EXPECT_EQ(std::vector<std::string>(boot.begin(), boot.begin() + static_cast<ptrdiff_t>(expected.size())),
                  expected);

        // The private block with one record per task and per region, health's status block with
        // one record per task it watches, the region, then each task's stack.
        TableView const v = view(*system_);
        std::vector<fake::Block> const& r = fake::reservations();
        ASSERT_EQ(r.size(), 6u);
        EXPECT_EQ(r[0].size, 4u * KICKOS_INIT_PRIVATE_RECORD_SIZE);
        EXPECT_EQ(r[1].size, 1u * KICKOS_INIT_STATUS_RECORD_SIZE);
        EXPECT_EQ(r[2].size, v.regions[0].size);
        EXPECT_EQ((std::vector<size_t>{r[3].size, r[4].size, r[5].size}), (std::vector<size_t>{4096u, 8192u, 4096u}));
        ASSERT_EQ(fake::self_grants().size(), 2u);
        EXPECT_EQ(fake::self_grants()[0].base, r[0].base);
        EXPECT_EQ(fake::self_grants()[1].base, r[1].base);

        // The served endpoint kept with HANDOUT and without WAIT.
        std::vector<fake::Call> const narrow = fake::calls_of("kos_cap_narrow");
        ASSERT_EQ(narrow.size(), 1u);
        EXPECT_EQ(narrow[0].args[1], static_cast<uint64_t>(KOS_CAP_SIGNAL | KOS_CAP_TRANSFER | KOS_CAP_HANDOUT));
        EXPECT_TRUE(fake::handout(served_object("sensor", 0)));

        // Every record written, alive with its restarts.
        StatusFields const sensor = status("sensor");
        EXPECT_EQ(sensor.deaths, 0u);
        EXPECT_EQ(sensor.restarts_left, 3u);
        EXPECT_EQ(sensor.state, kickos::init::STATUS_ALIVE);
        EXPECT_EQ(status("app").state, kickos::init::STATUS_ALIVE);
    }

    TEST_F(Walk, the_init_lowers_itself_to_2_before_any_other_call_where_init_states_none)
    {
        use("golden_arm64");
        expect_idle(run());
        ASSERT_GE(fake::calls().size(), 2u);
        EXPECT_EQ(fake::calls()[0].fn, "kos_thread_self");
        EXPECT_EQ(fake::calls()[1].fn, "kos_thread_set_priority");
        EXPECT_EQ(fake::calls()[1].args.at(1), 2u);
        EXPECT_EQ(fake::calls_of("kos_thread_set_priority").size(), 1u);
    }

    TEST_F(Walk, the_init_lowers_itself_to_the_priority_its_table_states)
    {
        use("init_priority");
        expect_idle(run());
        ASSERT_EQ(fake::calls_of("kos_thread_set_priority").size(), 1u);
        EXPECT_EQ(fake::calls_of("kos_thread_set_priority")[0].args.at(1), 7u);

        harness::Patched patched(systems::find("golden_arm64"));
        patched.header().init_priority = 9u;
        use(patched);
        expect_idle(run());
        ASSERT_EQ(fake::calls_of("kos_thread_set_priority").size(), 1u);
        EXPECT_EQ(fake::calls_of("kos_thread_set_priority")[0].args.at(1), 9u);
    }

    TEST_F(Walk, a_refused_lowering_panics_holding_nothing)
    {
        use("golden_arm64");
        fake::refuse("kos_thread_set_priority", -KOS_EPERM);
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::PANIC);
        EXPECT_NE(outcome.message.find("kos_thread_set_priority"), std::string::npos) << outcome.message;
        ASSERT_EQ(fake::calls().size(), 3u);
        EXPECT_EQ(fake::calls()[2].fn, "kos_panic");
    }

    // --- the scan ----------------------------------------------------------------------------

    TEST_F(Walk, tasks_start_in_file_order)
    {
        use("chain");
        fake::script({step::ready_all(), step::ready_all(), step::ready_all()});
        expect_idle(run());
        EXPECT_EQ(spawned(), (std::vector<std::string>{"sensor", "slow", "watcher", "mid", "late", "top"}));
    }

    TEST_F(Walk, a_task_whose_server_is_not_ready_is_skipped_and_started_on_readiness)
    {
        use("chain");
        fake::script({
            []
            {
                EXPECT_EQ(spawned(), (std::vector<std::string>{"sensor", "slow", "watcher"}));
                fake::ready("sensor");
            },
            []
            {
                EXPECT_EQ(spawned(), (std::vector<std::string>{"sensor", "slow", "watcher", "mid"}));
                fake::ready("slow");
            },
            []
            {
                EXPECT_EQ(spawned(), (std::vector<std::string>{"sensor", "slow", "watcher", "mid", "late"}));
                fake::ready("mid");
            },
        });
        expect_idle(run());
        EXPECT_EQ(spawned(), (std::vector<std::string>{"sensor", "slow", "watcher", "mid", "late", "top"}));
    }

    // --- the wait ----------------------------------------------------------------------------

    TEST_F(Walk, a_death_and_a_readiness_in_one_wake_both_take_effect)
    {
        use("chain");
        fake::script({
            step::ready("sensor"),
            []
            {
                // The sensor's death and the slow server's readiness in one wake: late, using both,
                // starts once the sensor's next instance is ready.
                fake::die("sensor");
                fake::ready("slow");
            },
            []
            {
                EXPECT_EQ(starts("sensor"), 2u);
                EXPECT_EQ(starts("late"), 0u);
                fake::ready("sensor");
            },
        });
        expect_idle(run());
        EXPECT_EQ(starts("late"), 1u);
        EXPECT_EQ(starts("mid"), 1u);
    }

    TEST_F(Walk, a_ready_report_of_an_ended_instance_is_ignored)
    {
        use("chain");
        fake::script({
            []
            {
                fake::ready("sensor");
                fake::end("sensor", 0);
            },
            []
            {
                EXPECT_EQ(starts("mid"), 0u);
                fake::die("sensor");
            },
            []
            {
                // Its clients wait for the instance it runs now, the endpoint kept for them.
                EXPECT_EQ(starts("sensor"), 2u);
                EXPECT_EQ(starts("mid"), 0u);
                EXPECT_TRUE(fake::handout(served_object("sensor", 0)));
                fake::ready("sensor");
            },
        });
        expect_idle(run());
        EXPECT_EQ(starts("mid"), 1u);
    }

    TEST_F(Walk, a_restarted_server_is_ready_only_once_its_new_instance_is)
    {
        use("chain");
        fake::script({
            step::ready("sensor"),
            step::die("sensor"),
            step::ready("slow"),
            []
            {
                EXPECT_EQ(starts("late"), 0u) << "the readiness was the dead instance's";
                fake::ready("sensor");
            },
        });
        expect_idle(run());
        EXPECT_EQ(starts("late"), 1u);
    }

    TEST_F(Walk, a_server_that_has_ended_serves_no_new_client)
    {
        use("chain");
        fake::script({
            step::ready("sensor"),
            []
            {
                // Ready before, ended now and not yet dead: late, which also waited on slow, waits on.
                fake::end("sensor", 0);
                fake::ready("slow");
            },
            []
            {
                EXPECT_EQ(starts("late"), 0u);
                fake::die("sensor");
            },
            step::ready("sensor"),
        });
        expect_idle(run());
        EXPECT_EQ(starts("late"), 1u);
        EXPECT_EQ(fake::spawned("late").at(0)->task, fake::tasks().back().handle);
    }

    TEST_F(Walk, a_task_without_a_live_handle_is_skipped_by_the_wait)
    {
        use("chain");
        fake::script({
            step::die("sensor"),
            step::die("sensor"),
            step::die("sensor"),
            // Bit 0 again, with sensor dead for good and no handle held.
            step::raise(0),
        });
        expect_idle(run());
        std::vector<fake::Call> const states = fake::calls_of("kos_task_state");
        EXPECT_EQ(states.size(), 3u);
        for (fake::Call const& c : states)
        {
            EXPECT_NE(c.args[0], static_cast<uint64_t>(KOS_TASK_NONE));
        }
    }

    // --- a death -----------------------------------------------------------------------------

    TEST_F(Walk, a_dead_task_restarts_with_the_same_grants_until_its_count_is_spent)
    {
        use("golden_arm64");
        Steps steps = {step::ready("sensor")};
        for (int death = 0; death < 4; death++)
        {
            steps.push_back(step::die("sensor"));
            steps.push_back(step::ready_all());
        }
        fake::script(steps);
        expect_idle(run());

        std::vector<fake::Thread const*> const sensor = fake::spawned("sensor");
        ASSERT_EQ(sensor.size(), 4u) << "the first start and three restarts";
        for (fake::Thread const* t : sensor)
        {
            ASSERT_EQ(t->windows.size(), sensor[0]->windows.size());
            for (size_t w = 0; w < t->windows.size(); w++)
            {
                EXPECT_EQ(t->windows[w].address, sensor[0]->windows[w].address);
                EXPECT_EQ(t->windows[w].size, sensor[0]->windows[w].size);
            }
            ASSERT_EQ(t->caps.size(), sensor[0]->caps.size());
            for (size_t c = 0; c < t->caps.size(); c++)
            {
                EXPECT_EQ(t->caps[c].object, sensor[0]->caps[c].object);
                EXPECT_EQ(t->caps[c].rights, sensor[0]->caps[c].rights);
            }
            EXPECT_EQ(t->params.stack_base, sensor[0]->params.stack_base);
            EXPECT_EQ(t->params.stack_size, sensor[0]->params.stack_size);
        }
        // Each instance a new task, the dead one released first.
        EXPECT_EQ(fake::releases().size(), 4u);
        StatusFields const s = status("sensor");
        EXPECT_EQ(s.deaths, 4u);
        EXPECT_EQ(s.restarts_left, 0u);
        EXPECT_EQ(s.state, 0u);
    }

    TEST_F(Walk, watchers_are_told_after_the_counter_with_the_record_written)
    {
        use("golden_arm64");
        uint16_t const sensor = index("sensor");
        std::vector<StatusFields> told;
        fake::on_call = [&told, sensor](fake::Call const& c)
        {
            if (c.fn == "kos_notify")
            {
                told.push_back(harness::status(sensor));
            }
        };
        fake::script({step::ready_all(), step::die("sensor")});
        expect_idle(run());

        ASSERT_EQ(told.size(), 1u);
        EXPECT_EQ(told[0].deaths, 1u);
        EXPECT_EQ(told[0].restarts_left, 2u);
        EXPECT_EQ(told[0].state, kickos::init::STATUS_ALIVE);
        // The raise is bit 0 of health's notification, the one /self/events delegates it.
        size_t const events = fake::spawned("health").at(0)->caps.at(0).object;
        EXPECT_EQ(fake::objects()[events].pending, 1u << 0);
    }

    TEST_F(Walk, a_server_is_handed_a_signal_on_the_bit_of_each_task_that_watches_its_endpoint)
    {
        use("watched_paths");
        fake::script({step::ready_all()});
        expect_idle(run());

        size_t const events = fake::spawned("health").at(0)->caps.at(0).object;
        fake::Cap const& signal = fake::spawned("sensor").at(0)->caps.back();
        EXPECT_EQ(signal.object, events);
        EXPECT_EQ(signal.badge, 1) << "`/svc/sensor` is the second thing health watches";
        EXPECT_EQ(signal.rights, static_cast<uint32_t>(KOS_CAP_SIGNAL));
        EXPECT_EQ(fake::spawned("health").at(0)->caps.at(0).rights, static_cast<uint32_t>(KOS_CAP_WAIT));
    }

    TEST_F(Walk, a_restarted_server_is_handed_its_watchers_signals_again)
    {
        use("watched_paths");
        fake::script({step::ready_all(), step::die("sensor"), step::ready_all()});
        expect_idle(run());

        ASSERT_EQ(fake::spawned("sensor").size(), 2u);
        size_t const events = fake::spawned("health").at(0)->caps.at(0).object;
        EXPECT_EQ(fake::spawned("sensor").at(1)->caps.back().object, events);
        EXPECT_EQ(fake::objects()[events].pending, 3u) << "the death reaches it under the name and under the path";
        for (fake::Cap const& cap : fake::spawned("sensor").at(1)->caps)
        {
            if ((cap.rights & KOS_CAP_WAIT) != 0u and fake::objects()[cap.object].kind == fake::Kind::NOTIFY)
            {
                EXPECT_EQ(fake::objects()[cap.object].pending, 0u) << "its own death is no event of the UART it drives";
            }
        }
    }

    TEST_F(Walk, a_line_of_a_device_its_holder_watches_raises_the_holder_s_events)
    {
        use("watched_paths");
        // The bit of the copy each line is watched through.
        std::vector<uint64_t> bits;
        uint64_t minted = 0u;
        fake::on_call = [&bits, &minted](fake::Call const& c)
        {
            if (c.fn == "kos_notify_badge")
            {
                minted = c.args.at(1);
            }
            if (c.fn == "kos_watch" and c.args.at(0) == KOS_WATCH_IRQ)
            {
                bits.push_back(minted);
            }
        };
        fake::script({step::ready_all()});
        expect_idle(run());

        int64_t bound = -1;
        int64_t events = -2;
        for (fake::Cap const& cap : fake::spawned("sensor").at(0)->caps)
        {
            if (fake::objects()[cap.object].kind == fake::Kind::LINE)
            {
                bound = fake::objects()[cap.object].binding;
            }
            if ((cap.rights & KOS_CAP_WAIT) != 0u and fake::objects()[cap.object].kind == fake::Kind::NOTIFY)
            {
                events = static_cast<int64_t>(cap.object);
                EXPECT_EQ(cap.rights, static_cast<uint32_t>(KOS_CAP_WAIT | KOS_CAP_SIGNAL))
                    << "the engine it runs raises the bit too";
            }
        }
        EXPECT_EQ(bound, events);
        EXPECT_EQ(bits, std::vector<uint64_t>{0u});
    }

    TEST_F(Walk, a_watched_node_that_stops_raises_the_bit_of_its_place)
    {
        use("node_watch");
        uint32_t told = 0;
        fake::script({[&told]
                      {
                          size_t const events = fake::spawned("guard").at(0)->caps.at(0).object;
                          EXPECT_EQ(fake::take_bits(events), 0u) << "raised before the node stopped";
                          fake::stop_node();
                          told = fake::take_bits(events);
                      }});
        expect_idle(run());
        EXPECT_EQ(told, 1u << 1);
        EXPECT_EQ(fake::calls_of("kos_watch").at(1).args.at(0), static_cast<uint64_t>(KOS_WATCH_NODE));
        EXPECT_EQ(fake::calls_of("kos_watch").at(1).args.at(2), 1u) << "the node watched";
    }

    TEST_F(Walk, a_node_that_stopped_first_is_told_to_each_incarnation_ahead_of_its_start)
    {
        use("node_watch");
        std::vector<uint32_t> told;
        fake::on_spawn = [&told](fake::Thread const& t)
        {
            if (t.name == "worker")
            {
                fake::stop_node();
            }
            if (t.name == "guard")
            {
                told.push_back(fake::take_bits(t.caps.at(0).object));
            }
        };
        fake::script({step::die("guard")});
        expect_idle(run());
        EXPECT_EQ(told, (std::vector<uint32_t>{1u << 1, 1u << 1}));
    }

    TEST_F(Walk, a_refused_node_watch_is_a_failed_start)
    {
        use("node_watch");
        fake::refuse_if("kos_watch", -KOS_EACCES, 1,
                        [](fake::Call const& c) { return c.args.at(0) == KOS_WATCH_NODE; });
        expect_idle(run());
        EXPECT_NE(fake::console().find("init: `guard` failed to start: kos_watch answered -13\n"),
                  std::string::npos);
        EXPECT_EQ(starts("guard"), 1u) << "its one restart";
    }

    TEST_F(Walk, a_task_dead_for_good_drops_the_last_handout)
    {
        use("golden_arm64");
        Steps steps = {step::ready_all()};
        for (int death = 0; death < 4; death++)
        {
            steps.push_back(step::die("sensor"));
            steps.push_back(step::ready_all());
        }
        fake::script(steps);
        expect_idle(run());
        size_t const endpoint = served_object("sensor", 0);
        EXPECT_FALSE(fake::handout(endpoint));
        EXPECT_EQ(fake::objects()[endpoint].refs, 1u) << "app's SIGNAL copy alone";
    }

    TEST_F(Walk, dependency_down_reaches_every_pending_dependant_in_turn_and_their_watchers)
    {
        use("chain");
        uint32_t told = 0;
        fake::script({step::die("sensor"), step::die("sensor"), step::die("sensor"),
                      [&told]
                      {
                          size_t const events = fake::spawned("watcher").at(0)->caps.at(0).object;
                          told = fake::objects()[events].pending;
                      }});
        expect_idle(run());

        // watcher watches sensor, mid, top and late, bits 0 to 3.
        EXPECT_EQ(told, 0xFu);
        for (char const* name : {"mid", "top", "late"})
        {
            StatusFields const s = status(name);
            EXPECT_EQ(s.state, kickos::init::STATUS_DEPENDENCY_DOWN) << name;
            EXPECT_EQ(starts(name), 0u) << name;
        }
        EXPECT_EQ(status("sensor").state, 0u);
        EXPECT_EQ(status("slow").state, kickos::init::STATUS_ALIVE);
        // mid's endpoint goes with it, so top's callers would be refused.
        size_t mid_endpoints = 0;
        for (fake::Cap const& c : fake::table())
        {
            if (fake::objects()[c.object].kind == fake::Kind::ENDPOINT)
            {
                mid_endpoints++;
            }
        }
        EXPECT_EQ(mid_endpoints, 1u) << "slow's alone";
    }

    TEST_F(Walk, a_running_client_of_a_dead_server_goes_down_at_its_restart)
    {
        use("chain");
        fake::script({step::ready("sensor"),
                      step::die("sensor"),
                      step::die("sensor"),
                      step::die("sensor"),
                      [this]
                      {
                          // mid runs on, and top, waiting on mid rather than on the sensor, with it.
                          EXPECT_EQ(status("mid").state, kickos::init::STATUS_ALIVE);
                          EXPECT_EQ(status("top").state, kickos::init::STATUS_ALIVE);
                          EXPECT_EQ(status("late").state, kickos::init::STATUS_DEPENDENCY_DOWN);
                          fake::die("mid");
                      }});
        expect_idle(run());
        StatusFields const mid = status("mid");
        EXPECT_EQ(mid.state, kickos::init::STATUS_DEPENDENCY_DOWN);
        EXPECT_EQ(mid.deaths, 1u);
        EXPECT_EQ(mid.restarts_left, 0u);
        EXPECT_EQ(starts("mid"), 1u);
        EXPECT_EQ(status("top").state, kickos::init::STATUS_DEPENDENCY_DOWN);
    }

    // --- an end before its death -------------------------------------------------------------

    // The kernel has stopped every member at the end, so the init waits on the DEAD bit alone.
    TEST_F(Walk, an_ended_task_is_released_at_its_dead_bit_and_never_slain)
    {
        use("golden_arm64");
        fake::script({step::ready_all(),
                      step::end("sensor", 0),
                      []
                      {
                          EXPECT_EQ(starts("sensor"), 1u) << "held until its DEAD bit";
                          EXPECT_TRUE(fake::releases().empty());
                          EXPECT_EQ(fake::console(), "");
                          fake::advance(10000000000ull);
                          fake::die("sensor");
                      }});
        expect_idle(run());
        EXPECT_TRUE(fake::slays().empty());
        EXPECT_EQ(fake::releases().size(), 1u);
        EXPECT_EQ(starts("sensor"), 2u);
        EXPECT_EQ(status("sensor").deaths, 1u);
        for (fake::Call const& wait : fake::calls_of("kos_notify_wait"))
        {
            EXPECT_EQ(wait.args[1], static_cast<uint64_t>(KOS_NEVER.ns)) << "the wait is never bounded";
        }
        EXPECT_EQ(fake::console(), "init: `sensor` is dead and released\n");
    }

    // --- the ending --------------------------------------------------------------------------

    TEST_F(Walk, the_ends_task_ends_the_system_at_its_ended_bit_with_its_status)
    {
        for (int code : {3, -3, 0})
        {
            use("default_qemu_arm64");
            fake::script({step::end("main", code)});
            Outcome const outcome = run();
            ASSERT_EQ(outcome.kind, Outcome::Kind::SHUTDOWN) << outcome.message;
            EXPECT_EQ(outcome.status, code);
            // The init waits for no DEAD bit and kills nothing.
            EXPECT_TRUE(fake::releases().empty());
            EXPECT_TRUE(fake::slays().empty());
            EXPECT_NE(fake::instance("main")->state & KOS_TASK_LIVE, 0u);
        }
    }

    TEST_F(Walk, an_ends_task_dependency_down_ends_the_system_cancelled)
    {
        use("chain_ends");
        fake::script({step::die("sensor"), step::die("sensor"), step::die("sensor")});
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::SHUTDOWN) << outcome.message;
        EXPECT_EQ(outcome.status, KOS_EXIT_CANCELLED);
        EXPECT_EQ(starts("top"), 0u);
    }

    TEST_F(Walk, an_ends_task_whose_start_fails_ends_the_system_cancelled)
    {
        use("default_xmc4800_relax");
        fake::refuse("kos_task_create", -KOS_ENOMEM);
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::SHUTDOWN) << outcome.message;
        EXPECT_EQ(outcome.status, KOS_EXIT_CANCELLED);
    }

    // The task `ends` names with a restart: a clean end is the system's, any other starts it again.
    TEST_F(Walk, an_ends_task_that_faults_is_started_again_until_it_returns_0)
    {
        for (uint8_t max : {uint8_t{2}, uint8_t{KOS_RESTART_ALWAYS}})
        {
            harness::Patched patched{systems::find("default_qemu_arm64")};
            patched.task("main").restart_max = max;
            use(patched);
            fake::script({step::end("main", KOS_EXIT_FAULT),
                          []
                          {
                              EXPECT_EQ(starts("main"), 1u) << "held until its DEAD bit";
                              fake::die("main");
                          },
                          step::end("main", 3), step::die("main"), step::end("main", 0)});
            Outcome const outcome = run();
            ASSERT_EQ(outcome.kind, Outcome::Kind::SHUTDOWN) << outcome.message;
            EXPECT_EQ(outcome.status, 0);
            EXPECT_EQ(starts("main"), 3u);
        }
    }

    TEST_F(Walk, an_ends_task_that_returns_0_is_not_started_again)
    {
        harness::Patched patched{systems::find("default_qemu_arm64")};
        patched.task("main").restart_max = KOS_RESTART_ALWAYS;
        use(patched);
        fake::script({step::end("main", 0)});
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::SHUTDOWN) << outcome.message;
        EXPECT_EQ(outcome.status, 0);
        EXPECT_EQ(starts("main"), 1u);
        EXPECT_TRUE(fake::releases().empty()) << "the system ends at the ENDED bit";
    }

    TEST_F(Walk, an_ends_task_out_of_restarts_ends_the_system_with_its_last_status)
    {
        harness::Patched patched{systems::find("default_qemu_arm64")};
        patched.task("main").restart_max = 1u;
        use(patched);
        fake::script({step::end("main", 3), step::die("main"), step::end("main", 4)});
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::SHUTDOWN) << outcome.message;
        EXPECT_EQ(outcome.status, 4);
        EXPECT_EQ(starts("main"), 2u);
    }

    TEST_F(Walk, an_ends_task_failing_a_start_is_started_again_while_its_count_lasts)
    {
        harness::Patched patched{systems::find("default_xmc4800_relax")};
        patched.task("main").restart_max = 1u;
        use(patched);
        fake::refuse("kos_task_create", -KOS_ENOMEM);
        fake::script({[] {}, step::end("main", 0)}); // nothing happens in the pause before the retry
        Outcome outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::SHUTDOWN) << outcome.message;
        EXPECT_EQ(outcome.status, 0);
        EXPECT_EQ(starts("main"), 1u);

        use(patched);
        fake::refuse("kos_task_create", -KOS_ENOMEM, 2);
        outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::SHUTDOWN) << outcome.message;
        EXPECT_EQ(outcome.status, KOS_EXIT_CANCELLED);
    }

    // --- a restart without a count -----------------------------------------------------------

    TEST_F(Walk, a_task_restarted_always_is_never_out_of_restarts)
    {
        constexpr uint32_t DEATHS = 600;
        harness::Patched patched{systems::find("golden_arm64")};
        patched.task("sensor").restart_max = KOS_RESTART_ALWAYS;
        use(patched);
        Steps steps{step::ready_all()};
        for (uint32_t k = 0; k < DEATHS; k++)
        {
            steps.push_back(step::die("sensor"));
            steps.push_back(step::ready_all());
        }
        fake::script(steps);
        expect_idle(run());
        EXPECT_EQ(starts("sensor"), DEATHS + 1u);
        StatusFields const s = status("sensor");
        EXPECT_EQ(s.deaths, DEATHS);
        EXPECT_EQ(s.restarts_left, KOS_RESTART_ALWAYS);
        EXPECT_EQ(s.state, kickos::init::STATUS_ALIVE);
    }

    TEST_F(Walk, the_deaths_of_a_task_stop_at_the_width_of_their_count)
    {
        harness::Patched patched{systems::find("golden_arm64")};
        patched.task("sensor").restart_max = KOS_RESTART_ALWAYS;
        use(patched);
        fake::script({step::ready_all(),
                      [this]
                      {
                          const_cast<kickos::init::TaskRecord&>(harness::record(index("sensor"))).deaths =
                              UINT32_MAX - 1u;
                          fake::die("sensor");
                      },
                      step::die("sensor")});
        expect_idle(run());
        EXPECT_EQ(starts("sensor"), 3u);
        EXPECT_EQ(status("sensor").deaths, UINT32_MAX);
    }

    // The init's other work goes on beside a task whose starts all fail.
    TEST_F(Walk, a_task_failing_every_start_always_holds_back_no_other)
    {
        harness::Patched patched{systems::find("golden_arm64")};
        patched.task("sensor").restart_max = KOS_RESTART_ALWAYS;
        use(patched);
        bool died = false;
        uint32_t refused = 0; // past health's death
        fake::refuse_if("kos_task_create", -KOS_ENOMEM, 1000,
                        [&died, &refused](fake::Call const& c)
                        {
                            if (c.text != "sensor")
                            {
                                return false;
                            }
                            if (not died and starts("health") == 1u)
                            {
                                died = true;
                                fake::die("health");
                            }
                            if (not fake::releases().empty())
                            {
                                return false;
                            }
                            if (died)
                            {
                                refused++;
                            }
                            return true;
                        });
        expect_idle(run());
        EXPECT_TRUE(died);
        EXPECT_EQ(fake::releases().size(), 1u);
        EXPECT_LE(refused, 1u) << "health's death waited for the sensor's starts";
        EXPECT_EQ(starts("sensor"), 1u);
    }

    // The tasks below the init run between two tries, and the console is not flooded.
    TEST_F(Walk, a_start_that_fails_again_and_again_is_paced_and_reported_once)
    {
        constexpr uint32_t REFUSALS = 20;
        harness::Patched patched{systems::find("golden_arm64")};
        patched.task("sensor").restart_max = KOS_RESTART_ALWAYS;
        use(patched);
        fake::refuse_if("kos_task_create", -KOS_ENOMEM, REFUSALS,
                        [](fake::Call const& c) { return c.text == "sensor"; });
        uint64_t const before = fake::now();
        expect_idle(run());
        EXPECT_EQ(starts("sensor"), 1u);
        EXPECT_EQ(status("sensor").deaths, REFUSALS);
        // Another task's event may bring one of the tries forward.
        EXPECT_GE(fake::now() - before, 90000000u * REFUSALS);
        std::string const console = fake::console();
        std::string const line = "init: `sensor` failed to start: ";
        size_t const first = console.find(line);
        ASSERT_NE(first, std::string::npos) << console;
        EXPECT_EQ(console.find(line, first + 1u), std::string::npos) << console;
    }

    // --- failures ----------------------------------------------------------------------------

    struct FailedStep
    {
        char const* fn;
        int result;
        // The start's calls, in order, from its first.
        std::vector<std::string> unwind;
    };

    class FailedStart : public Walk, public ::testing::WithParamInterface<FailedStep>
    {
    };

    TEST_P(FailedStart, unwinds_its_step_and_is_counted_as_a_death)
    {
        FailedStep const& step = GetParam();
        use("alarm");
        fake::refuse(step.fn, step.result);
        expect_idle(run());

        std::vector<std::string> const relevant = {
            "kos_task_create", "kos_watch", "kos_thread_affinity", "kos_irq_claim", "kos_handle_close",
            "kos_task_kill"};
        std::vector<std::string> const seen = fake::sequence(relevant);
        // The sensor is the first task the walk starts.
        ASSERT_GE(seen.size(), step.unwind.size());
        EXPECT_EQ(std::vector<std::string>(seen.begin(), seen.begin() + static_cast<ptrdiff_t>(step.unwind.size())),
                  step.unwind);
        EXPECT_TRUE(fake::slays().empty()) << "a start refused before its task exists slays nothing";

        // The restart that follows starts it.
        StatusFields const s = status("sensor");
        EXPECT_EQ(s.deaths, 1u);
        EXPECT_EQ(s.restarts_left, 2u);
        EXPECT_EQ(fake::instance("sensor")->state & KOS_TASK_LIVE, static_cast<uint32_t>(KOS_TASK_LIVE));

        // Reported, naming its step and the answer.
        std::string const line = std::string{"init: `sensor` failed to start: "} + step.fn + " answered "
                                 + std::to_string(step.result) + "\n";
        EXPECT_NE(fake::console().find(line), std::string::npos) << fake::console();
    }

    INSTANTIATE_TEST_SUITE_P(
        Step, FailedStart,
        ::testing::Values(
            FailedStep{"kos_thread_affinity", -KOS_EPERM, {"kos_thread_affinity", "kos_handle_close"}},
            FailedStep{"kos_irq_claim", -KOS_EPERM,
                       {"kos_thread_affinity", "kos_irq_claim", "kos_thread_affinity", "kos_handle_close"}},
            FailedStep{"kos_task_create", -KOS_ENOMEM,
                       {"kos_thread_affinity", "kos_irq_claim", "kos_task_create", "kos_handle_close",
                        "kos_thread_affinity", "kos_handle_close"}}),
        [](::testing::TestParamInfo<FailedStep> const& p)
        {
            return std::string{p.param.fn};
        });

    TEST_F(Walk, a_task_failing_every_start_is_restarted_while_its_count_lasts_then_dead_for_good)
    {
        use("golden_arm64");
        fake::refuse_if("kos_task_create", -KOS_ENOMEM, 4,
                        [](fake::Call const& c)
                        {
                            return c.text == "sensor";
                        });
        expect_idle(run());
        StatusFields const s = status("sensor");
        EXPECT_EQ(s.deaths, 4u);
        EXPECT_EQ(s.restarts_left, 0u);
        EXPECT_EQ(s.state, 0u);
        EXPECT_EQ(starts("sensor"), 0u);
        EXPECT_EQ(fake::calls_of("kos_notify").size(), 4u) << "health told each time";
        // app uses it, so it goes down; health runs.
        EXPECT_EQ(status("app").state, kickos::init::STATUS_DEPENDENCY_DOWN);
        EXPECT_EQ(starts("health"), 1u);
    }

    // --- a past incarnation in the way of a start --------------------------------------------

    TEST_F(Walk, a_create_answered_eagain_waits_on_its_instance_watch_then_starts_at_its_bit)
    {
        use("golden_arm64");
        uint16_t const sensor = index("sensor");
        fake::retire("sensor");
        fake::script({[this, sensor]
                      {
                          kickos::init::TaskRecord const& r = harness::record(sensor);
                          EXPECT_EQ(r.phase, kickos::init::Phase::STARTWAIT);
                          EXPECT_NE(r.startwait, static_cast<kos_cap_t>(KOS_CAP_NONE));
                          EXPECT_EQ(harness::watches_held(), 1u);
                          for (fake::Object const& o : fake::objects())
                          {
                              if (o.kind == fake::Kind::WATCH)
                              {
                                  EXPECT_EQ(o.bit, static_cast<int>(sensor % 32u)) << "the task's own bit";
                                  EXPECT_EQ(o.binding, static_cast<int64_t>(fake::init_notification()));
                              }
                          }
                          EXPECT_EQ(starts("sensor"), 0u);
                          StatusFields const s = status("sensor");
                          EXPECT_EQ(s.state, kickos::init::STATUS_ALIVE) << "not dead for good";
                          EXPECT_EQ(s.deaths, 0u);
                          EXPECT_EQ(status("app").state, kickos::init::STATUS_ALIVE) << "its user is not down";
                          fake::retired("sensor");
                      },
                      step::ready_all()});
        expect_idle(run());

        std::vector<fake::Call> const watches = harness::instance_watches();
        ASSERT_EQ(watches.size(), 1u);
        EXPECT_EQ(watches[0].args[0], KOS_WATCH_INSTANCE);
        EXPECT_EQ(watches[0].args[1], KOS_INSTANCE_STARTABLE);
        EXPECT_EQ(watches[0].args[2], index("sensor")) << "its number in the table";
        EXPECT_EQ(watches[0].result, 0);
        EXPECT_NE(watches[0].args[5], KOS_CAP_NONE);
        EXPECT_EQ(starts("sensor"), 1u);
        EXPECT_EQ(starts("app"), 1u);
        StatusFields const s = status("sensor");
        EXPECT_EQ(s.deaths, 0u);
        EXPECT_EQ(s.restarts_left, 3u) << "no restart spent on the wait";
        EXPECT_EQ(harness::watches_held(), 0u) << "the watch closed once its bit came";
        EXPECT_EQ(fake::console(), "");
        EXPECT_TRUE(fake::calls_of("kos_sleep_for").empty());
    }

    TEST_F(Walk, a_create_answered_eagain_with_nothing_in_the_way_is_tried_once_more)
    {
        use("golden_arm64");
        fake::refuse_if("kos_task_create", -KOS_EAGAIN, 1,
                        [](fake::Call const& c)
                        {
                            return c.text == "sensor";
                        });
        fake::script({step::ready_all()});
        expect_idle(run());
        std::vector<fake::Call> const watches = harness::instance_watches();
        ASSERT_EQ(watches.size(), 1u);
        EXPECT_EQ(watches[0].result, -KOS_EALREADY);
        EXPECT_EQ(starts("sensor"), 1u);
        EXPECT_EQ(status("sensor").deaths, 0u);
        EXPECT_EQ(harness::watches_held(), 0u);
        EXPECT_TRUE(fake::calls_of("kos_sleep_for").empty());
    }

    TEST_F(Walk, a_second_eagain_after_nothing_in_the_way_is_a_failed_start)
    {
        use("golden_arm64");
        fake::refuse_if("kos_task_create", -KOS_EAGAIN, 2,
                        [](fake::Call const& c)
                        {
                            return c.text == "sensor";
                        });
        fake::script({step::ready_all()});
        expect_idle(run());
        EXPECT_EQ(harness::instance_watches().size(), 1u) << "no watch for the retry's answer";
        EXPECT_EQ(creates_of("sensor").size(), 3u) << "the create, its one retry, then the restart's";
        StatusFields const s = status("sensor");
        EXPECT_EQ(s.deaths, 1u);
        EXPECT_EQ(s.restarts_left, 2u);
        EXPECT_EQ(starts("sensor"), 1u);
        EXPECT_NE(fake::console().find("init: `sensor` failed to start: kos_task_create answered -11\n"),
                  std::string::npos)
            << fake::console();
        EXPECT_TRUE(fake::calls_of("kos_sleep_for").empty());
    }

    TEST_F(Walk, a_start_waiting_on_its_instance_watch_keeps_no_line)
    {
        use("alarm");
        fake::retire("sensor");
        fake::script({[this]
                      {
                          EXPECT_EQ(harness::record(index("sensor")).phase, kickos::init::Phase::STARTWAIT);
                          EXPECT_EQ(creates_of("sensor").size(), 1u) << "its line claimed, its create refused";
                          EXPECT_EQ(harness::watches_held(), 1u);
                          for (fake::Cap const& c : fake::table())
                          {
                              EXPECT_NE(fake::objects()[c.object].kind, fake::Kind::LINE) << "nothing kept";
                          }
                          std::vector<fake::Call> const pins = fake::calls_of("kos_thread_affinity");
                          ASSERT_FALSE(pins.empty());
                          EXPECT_EQ(pins.back().args[1], 0u) << "unpinned";
                          fake::retired("sensor");
                      }});
        expect_idle(run());
        EXPECT_EQ(fake::calls_of("kos_irq_claim").size(), 2u);
        std::vector<fake::Call> const watches = harness::instance_watches();
        ASSERT_EQ(watches.size(), 1u);
        EXPECT_EQ(watches[0].args[2], index("sensor"));
        EXPECT_EQ(starts("sensor"), 1u);
        EXPECT_EQ(status("sensor").deaths, 0u);
        EXPECT_TRUE(fake::slays().empty());
        EXPECT_EQ(harness::watches_held(), 0u);
        EXPECT_TRUE(fake::calls_of("kos_sleep_for").empty());
    }

    TEST_F(Walk, a_claim_answered_eagain_twice_with_nothing_in_the_way_is_a_failed_start)
    {
        use("alarm");
        fake::refuse("kos_irq_claim", -KOS_EAGAIN, 2);
        expect_idle(run());
        EXPECT_EQ(harness::instance_watches().size(), 1u);
        EXPECT_EQ(harness::instance_watches()[0].result, -KOS_EALREADY);
        EXPECT_EQ(fake::calls_of("kos_irq_claim").size(), 3u) << "the claim, its one retry, then the restart's";
        EXPECT_TRUE(fake::slays().empty()) << "the claim comes before the task";
        EXPECT_EQ(status("sensor").deaths, 1u);
        EXPECT_EQ(starts("sensor"), 1u);
        EXPECT_NE(fake::console().find("init: `sensor` failed to start: kos_irq_claim answered -11\n"),
                  std::string::npos)
            << fake::console();
        EXPECT_TRUE(fake::calls_of("kos_sleep_for").empty());
    }

    TEST_F(Walk, a_start_failing_after_its_bit_leaves_no_watch_behind)
    {
        use("golden_arm64");
        fake::retire("sensor");
        fake::script({[]
                      {
                          fake::refuse_if("kos_task_create", -KOS_ENOMEM, 1,
                                          [](fake::Call const& c)
                                          {
                                              return c.text == "sensor";
                                          });
                          fake::retired("sensor");
                      },
                      step::ready_all()});
        expect_idle(run());
        std::vector<fake::Call> const watches = harness::instance_watches();
        ASSERT_EQ(watches.size(), 1u);
        size_t closed = 0;
        for (fake::Call const& c : fake::calls_of("kos_handle_close"))
        {
            if (c.args[0] == watches[0].args[5])
            {
                closed++;
            }
        }
        EXPECT_EQ(closed, 1u);
        EXPECT_EQ(harness::watches_held(), 0u);
        StatusFields const s = status("sensor");
        EXPECT_EQ(s.deaths, 1u) << "the failed start alone";
        EXPECT_EQ(s.restarts_left, 2u);
        EXPECT_EQ(starts("sensor"), 1u);
    }

    TEST_F(Walk, a_refused_instance_watch_is_a_failed_start)
    {
        use("golden_arm64");
        fake::retire("sensor");
        fake::refuse_if("kos_watch", -KOS_EMFILE, 1,
                        [](fake::Call const& c)
                        {
                            return c.args[0] == KOS_WATCH_INSTANCE;
                        });
        fake::script({[]
                      {
                          fake::retired("sensor");
                      },
                      step::ready_all()});
        expect_idle(run());
        EXPECT_NE(fake::console().find("init: `sensor` failed to start: kos_watch answered -24\n"),
                  std::string::npos)
            << fake::console();
        EXPECT_EQ(status("sensor").deaths, 1u);
        EXPECT_EQ(starts("sensor"), 1u);
        EXPECT_EQ(harness::watches_held(), 0u);
    }

    TEST_F(Walk, a_bit_another_source_raises_costs_one_more_attempt_which_arms_again)
    {
        use("golden_arm64");
        uint16_t const sensor = index("sensor");
        fake::retire("sensor");
        fake::script({[sensor]
                      {
                          fake::raise_bit(sensor % 32u);
                      },
                      [this]
                      {
                          EXPECT_EQ(harness::record(index("sensor")).phase, kickos::init::Phase::STARTWAIT);
                          EXPECT_EQ(harness::watches_held(), 1u) << "the first closed, the second held";
                          fake::retired("sensor");
                      },
                      step::ready_all()});
        expect_idle(run());
        std::vector<fake::Call> const watches = harness::instance_watches();
        ASSERT_EQ(watches.size(), 2u);
        EXPECT_EQ(watches[0].result, 0);
        EXPECT_EQ(watches[1].result, 0);
        EXPECT_EQ(starts("sensor"), 1u);
        EXPECT_EQ(status("sensor").deaths, 0u);
        EXPECT_EQ(harness::watches_held(), 0u);
    }

    TEST_F(Walk, a_start_waiting_on_its_watch_goes_down_with_its_server_and_closes_it)
    {
        harness::Patched patched{systems::find("golden_arm64")};
        patched.task("sensor").restart_max = 0u;
        use(patched);
        fake::retire("app");
        fake::script({step::ready_all(),
                      [this]
                      {
                          EXPECT_EQ(harness::record(index("app")).phase, kickos::init::Phase::STARTWAIT);
                          fake::die("sensor");
                      }});
        expect_idle(run());
        EXPECT_EQ(status("app").state, kickos::init::STATUS_DEPENDENCY_DOWN);
        EXPECT_EQ(status("app").deaths, 0u);
        EXPECT_EQ(harness::watches_held(), 0u);
        EXPECT_EQ(starts("app"), 0u);
    }

    TEST_F(Walk, a_task_that_ends_the_system_waits_out_its_last_incarnation)
    {
        use("chain_ends");
        fake::retire("top");
        // late's death runs the end check while top, the task that ends the system, waits.
        fake::script({step::ready_all(), step::ready_all(), step::ready_all(), step::die("late")});
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::IDLE) << outcome.message;
        EXPECT_EQ(harness::record(index("top")).phase, kickos::init::Phase::STARTWAIT);
        EXPECT_EQ(status("top").state, kickos::init::STATUS_ALIVE);
        EXPECT_EQ(status("late").state, 0u);
        std::vector<fake::Call> const watches = harness::instance_watches();
        ASSERT_EQ(watches.size(), 1u);
        ASSERT_EQ(creates_of("top").size(), 1u);
        EXPECT_EQ(watches[0].args[2], index("top"));
        EXPECT_EQ(harness::watches_held(), 1u);
    }

    struct Refusal
    {
        char const* fn;
        int result;
        uint32_t skip;
        char const* message;
    };

    class Refused : public Walk, public ::testing::WithParamInterface<Refusal>
    {
    };

    TEST_P(Refused, any_other_refusal_panics_naming_the_step_and_the_task)
    {
        Refusal const& r = GetParam();
        use("golden_arm64");
        fake::refuse(r.fn, r.result, 1, r.skip);
        fake::script({step::ready_all(), step::die("sensor")});
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::PANIC);
        EXPECT_EQ(outcome.message, r.message);
    }

    INSTANTIATE_TEST_SUITE_P(
        Step, Refused,
        ::testing::Values(
            Refusal{"kos_notify_create", -KOS_ENOMEM, 0, "init: kos_notify_create answered -12"},
            Refusal{"kos_ram_alloc", 0, 4, "init: kos_ram_alloc of the stack for `app` answered null"},
            Refusal{"kos_endpoint_create", -KOS_ENOMEM, 0, "init: kos_endpoint_create for `sensor` answered -12"},
            Refusal{"kos_notify_create", -KOS_EAGAIN, 1, "init: kos_notify_create for `health` answered -11"},
            Refusal{"kos_notify_badge", -KOS_EMFILE, 0, "init: kos_notify_badge for `sensor` answered -24"},
            Refusal{"kos_watch", -KOS_EACCES, 0, "init: kos_watch for `sensor` answered -13"},
            Refusal{"kos_handle_close", -KOS_EBADF, 0, "init: kos_handle_close of the badged copy for `sensor` answered -9"},
            Refusal{"kos_notify_wait", -KOS_EINVAL, 0, "init: kos_notify_wait answered -22"},
            Refusal{"kos_task_state", -KOS_EBADF, 0, "init: kos_task_state for `sensor` answered -9"},
            Refusal{"kos_task_kill", -KOS_EPERM, 0, "init: kos_task_kill for `sensor` answered -1"},
            Refusal{"kos_notify", -KOS_EBADF, 0, "init: kos_notify for `health` answered -9"}),
        [](::testing::TestParamInfo<Refusal> const& p)
        {
            return std::string{p.param.fn} + "_" + std::to_string(p.index);
        });

    // --- the spawn ---------------------------------------------------------------------------

    // Each window-kind grant of `task` at its place, and each capability at its slot.
    void expect_spawned_as_the_table_says(systems::System const& system, char const* task)
    {
        TableView const v = view(system);
        uint16_t const i = harness::index_of(system, task);
        kos_table_task const& t = v.tasks[i];
        fake::Thread const* const thread = fake::spawned(task).at(0);
        EXPECT_EQ(thread->params.prio, t.priority);
        if (t.core_mask != 0u)
        {
            EXPECT_EQ(fake::instance(task)->core_mask, t.core_mask);
        }
        EXPECT_EQ(thread->params.authority, t.authority);
        EXPECT_EQ(thread->task, fake::instance(task)->handle);
        EXPECT_EQ(thread->caps.size(), t.cap_grant_count);
        uint16_t windows = 0;
        for (uint16_t k = 0; k < t.grant_count; k++)
        {
            kos_table_grant const& g = v.grants[t.first_grant + k];
            if (g.window != KOS_TABLE_NONE)
            {
                windows++;
                ASSERT_LT(g.window, thread->windows.size());
                kos_window const& w = thread->windows[g.window];
                EXPECT_EQ(w.flags, g.flags) << task << " window " << g.window;
                if (g.kind == KOS_GRANT_STATUS)
                {
                    EXPECT_EQ(w.kind, KOS_WINDOW_MEMORY);
                    EXPECT_EQ(w.address, harness::record(harness::index_of(system, task)).status);
                    EXPECT_EQ(w.size, g.size);
                }
                else if (g.kind == KOS_GRANT_REGION)
                {
                    EXPECT_EQ(w.kind, KOS_WINDOW_MEMORY);
                    auto const kept = static_cast<kickos::init::PrivateRecord const*>(fake::reservations()[0].base);
                    EXPECT_EQ(w.address, kept[v.header->task_count + g.target].region);
                    EXPECT_EQ(w.size, v.regions[g.target].size);
                }
                else if (g.kind == KOS_GRANT_PORTS)
                {
                    EXPECT_EQ(w.kind, KOS_WINDOW_PORTS);
                    EXPECT_EQ(reinterpret_cast<uintptr_t>(w.address), g.base);
                    EXPECT_EQ(w.size, g.size);
                }
                else
                {
                    EXPECT_EQ(w.kind, KOS_WINDOW_DEVICE);
                    EXPECT_EQ(reinterpret_cast<uintptr_t>(w.address), g.base);
                    EXPECT_EQ(w.size, g.size);
                }
            }
            if (g.cap_slot == KOS_TABLE_NONE)
            {
                continue;
            }
            fake::Cap const& c = thread->caps.at(g.cap_slot - CAP0);
            EXPECT_EQ(c.handle, g.cap_slot);
            fake::Kind const kind = fake::objects()[c.object].kind;
            if (g.kind == KOS_GRANT_ENDPOINT_SERVE)
            {
                EXPECT_EQ(kind, fake::Kind::ENDPOINT);
                EXPECT_EQ(c.rights, KOS_CAP_WAIT);
            }
            else if (g.kind == KOS_GRANT_ENDPOINT_USE)
            {
                EXPECT_EQ(kind, fake::Kind::ENDPOINT);
                EXPECT_EQ(c.rights, KOS_CAP_SIGNAL);
                // The server's own endpoint, the one its watch reports readiness on.
                uint16_t const server = g.target;
                char const* const server_name = kos_table_strings(v.header) + v.tasks[server].name;
                EXPECT_EQ(static_cast<int64_t>(c.object), fake::instance(server_name)->ready_object);
                int64_t badge = -1;
                if (g.badge != KOS_BADGE_NONE)
                {
                    badge = g.badge;
                }
                EXPECT_EQ(c.badge, badge) << "the copy does not carry the use's badge";
            }
            else if (g.kind == KOS_GRANT_NOTIFICATION)
            {
                EXPECT_EQ(kind, fake::Kind::NOTIFY);
                EXPECT_EQ(c.rights, KOS_CAP_WAIT);
                EXPECT_NE(c.object, fake::init_notification());
            }
            else
            {
                EXPECT_EQ(kind, fake::Kind::LINE);
                EXPECT_EQ(fake::objects()[c.object].line, static_cast<int>(g.line));
                EXPECT_EQ(c.rights, KOS_CAP_WAIT);
            }
        }
        EXPECT_EQ(thread->windows.size(), windows);
    }

    TEST_F(Walk, a_spawn_takes_its_windows_in_table_order_and_each_capability_at_its_slot)
    {
        for (char const* name : {"golden_arm64", "alarm", "golden_x86"})
        {
            SCOPED_TRACE(name);
            use(name);
            fake::script({step::ready_all()});
            expect_idle(run());
            for (char const* task : {"sensor", "app", "health"})
            {
                SCOPED_TRACE(task);
                expect_spawned_as_the_table_says(*system_, task);
            }
        }
        // health: the status block at its place, then the history read-only.
        use("golden_arm64");
        fake::script({step::ready_all()});
        expect_idle(run());
        fake::Thread const* const health = fake::spawned("health").at(0);
        ASSERT_EQ(health->windows.size(), 2u);
        EXPECT_EQ(health->windows[0].address, fake::reservations()[1].base);
        EXPECT_EQ(health->windows[0].flags, KOS_WINDOW_RO);
        EXPECT_EQ(health->windows[1].address, fake::reservations()[2].base);
    }

    // The capability a spawn of `task` was handed for its use of `path`, or for the hold endpoint of it.
    fake::Cap const* use_cap(systems::System const& system, char const* task, char const* path,
                             uint8_t kind = KOS_GRANT_ENDPOINT_USE)
    {
        TableView const v = view(system);
        kos_table_task const& t = v.tasks[harness::index_of(system, task)];
        char const* const strings = kos_table_strings(v.header);
        for (uint16_t k = 0; k < t.grant_count; k++)
        {
            kos_table_grant const& g = v.grants[t.first_grant + k];
            if (g.kind == kind and std::string{strings + g.path} == path)
            {
                return &fake::spawned(task).at(0)->caps.at(g.cap_slot - CAP0);
            }
        }
        return nullptr;
    }

    // Its own standard output is a badged copy of the service's endpoint, in none of its slots, and the task waits
    // for the service as for one it uses.
    TEST_F(Walk, a_task_is_handed_its_own_standard_output)
    {
        use("own_stdout");
        expect_idle(run());
        EXPECT_EQ(spawned(), (std::vector<std::string>{"log"})) << "started before the service it prints to";
        use("own_stdout");
        fake::script({step::ready_all(), step::die("both"), step::die("log"), step::ready_all(), step::die("log")});
        expect_idle(run());
        int64_t const log = fake::instance("log")->ready_object;
        for (char const* task : {"both", "prints"})
        {
            SCOPED_TRACE(task);
            fake::Thread const* const thread = fake::spawned(task).at(0);
            ASSERT_GE(thread->stdout_cap, 0) << "it prints to the system's";
            fake::Cap const& out = thread->caps.at(static_cast<size_t>(thread->stdout_cap));
            EXPECT_EQ(static_cast<int64_t>(out.object), log);
            EXPECT_EQ(out.rights, KOS_CAP_SIGNAL);
        }
        // Each a client of its own: `both` calls as the first and prints as the second.
        auto const badge = [](char const* task)
        {
            fake::Thread const* const thread = fake::spawned(task).at(0);
            return thread->caps.at(static_cast<size_t>(thread->stdout_cap)).badge;
        };
        EXPECT_EQ(badge("both"), (2 << KOS_BADGE_SELECT_BITS) | KOS_RIGHT_WRITE);
        EXPECT_EQ(badge("prints"), (3 << KOS_BADGE_SELECT_BITS) | KOS_RIGHT_WRITE);
        EXPECT_EQ(fake::spawned("both").at(0)->caps.size(), 2u);
        EXPECT_EQ(starts("both"), 2u);
        EXPECT_EQ(fake::spawned("log").at(0)->stdout_cap, -1);
    }

    // The service it prints to is gone for good: the task runs on, and once it ends it is not started again.
    TEST_F(Walk, a_task_whose_own_standard_output_is_gone_runs_on_and_is_not_restarted)
    {
        use("own_stdout");
        bool ran_on = false;
        fake::script({step::ready_all(), step::die("log"), step::ready_all(), step::die("log"),
                      [this, &ran_on]()
                      {
                          ran_on = fake::spawned("prints").at(0)->live
                                   and status("prints").state == kickos::init::STATUS_ALIVE;
                          fake::die("prints");
                      }});
        expect_idle(run());
        EXPECT_TRUE(ran_on) << "it ended with its service";
        EXPECT_EQ(starts("prints"), 1u) << "started again with nobody to print to";
        EXPECT_EQ(status("prints").state, kickos::init::STATUS_DEPENDENCY_DOWN);
        EXPECT_EQ(status("prints").restarts_left, 0u);
    }

    TEST_F(Walk, the_server_of_a_bus_receives_on_both_its_endpoints)
    {
        use("golden_xmc");
        fake::script({step::ready_all(), step::ready_all()});
        expect_idle(run());
        kickos::init::TaskRecord const& bus = harness::record(index("spi0"));
        struct Served
        {
            uint8_t kind;
            kos_cap_t kept;
        };
        for (Served const& served : {Served{KOS_GRANT_ENDPOINT_SERVE, bus.endpoint}, Served{KOS_GRANT_HOLD_SERVE, bus.hold}})
        {
            fake::Cap const* const cap = use_cap(*system_, "spi0", "/dev/spi0", served.kind);
            ASSERT_NE(cap, nullptr);
            EXPECT_EQ(static_cast<int64_t>(cap->object), fake::object_of(served.kept)) << int{served.kind};
            EXPECT_EQ(cap->rights, KOS_CAP_WAIT);
        }
    }

    // A BUS CLIENT is delegated a copy of both endpoints of the bus under one badge, which the init
    // mints for the spawn and closes after it, so the init holds no client's badge.
    TEST_F(Walk, a_bus_client_is_handed_a_badged_copy_of_both_endpoints_and_the_init_keeps_none)
    {
        use("golden_xmc");
        fake::script({step::ready_all(), step::ready_all()});
        expect_idle(run());
        kos_cap_t const bus = harness::record(index("spi0")).endpoint;
        kos_cap_t const hold = harness::record(index("spi0")).hold;
        EXPECT_NE(hold, bus);
        std::vector<fake::Call> const mints = fake::calls_of("kos_endpoint_badge");
        ASSERT_EQ(mints.size(), 2u) << "one use, minted once from each";
        EXPECT_EQ(mints[0].args[0], bus) << "minted from another endpoint than the bus's";
        EXPECT_EQ(mints[1].args[0], hold);
        uint32_t const badge = 1u | (1u << KOS_BADGE_SELECT_BITS) | KOS_RIGHT_TRANSFER;
        EXPECT_EQ(mints[0].args[1], badge) << "the board's first chip select, client 1, the right it names";
        EXPECT_EQ(mints[1].args[1], badge);

        fake::Cap const* const sensor = use_cap(*system_, "sensor", "/dev/spi0");
        ASSERT_NE(sensor, nullptr);
        EXPECT_EQ(static_cast<int64_t>(sensor->object), fake::object_of(bus));
        EXPECT_EQ(sensor->rights, KOS_CAP_SIGNAL);
        EXPECT_EQ(sensor->badge, static_cast<int64_t>(badge)) << "the sensor's copy";
        fake::Cap const* const held = use_cap(*system_, "sensor", "/dev/spi0", KOS_GRANT_HOLD_USE);
        ASSERT_NE(held, nullptr);
        EXPECT_EQ(static_cast<int64_t>(held->object), fake::object_of(hold));
        EXPECT_EQ(held->rights, KOS_CAP_SIGNAL);
        EXPECT_EQ(held->badge, static_cast<int64_t>(badge));
        fake::Cap const* const app = use_cap(*system_, "app", "/svc/sensor");
        ASSERT_NE(app, nullptr);
        EXPECT_EQ(app->badge, -1) << "a use of what is no bus was handed a badge";
        for (fake::Cap const& c : fake::table())
        {
            EXPECT_FALSE(fake::objects()[c.object].kind == fake::Kind::ENDPOINT and c.badge >= 0)
                << "the init kept a client's badged copy";
        }
    }

    TEST_F(Walk, a_refused_mint_is_a_failed_start_that_holds_nothing)
    {
        use("golden_xmc");
        fake::refuse("kos_endpoint_badge", -KOS_EMFILE);
        fake::script({step::ready_all(), step::ready_all(), step::ready_all()});
        expect_idle(run());
        EXPECT_EQ(fake::calls_of("kos_endpoint_badge").size(), 3u) << "its restart mints both";
        EXPECT_EQ(status("sensor").deaths, 1u);
        EXPECT_EQ(starts("sensor"), 1u) << "the refused start spawned a thread";
        for (fake::Cap const& c : fake::table())
        {
            EXPECT_FALSE(fake::objects()[c.object].kind == fake::Kind::ENDPOINT and c.badge >= 0);
        }
    }

    TEST_F(Walk, a_region_board_hands_the_reserved_stack_over_at_its_declared_size)
    {
        use("default_esp32c6_wroom");
        expect_idle(run());
        ASSERT_EQ(fake::reservations().size(), 2u);
        fake::Block const& stack = fake::reservations()[1];
        EXPECT_EQ(stack.size, 8192u);
        std::vector<fake::Call> const create = fake::calls_of("kos_task_create");
        ASSERT_EQ(create.size(), 1u);
        EXPECT_EQ(create[0].args[0], 0u) << "no memory on a region board";
        fake::Thread const* const main = fake::spawned("main").at(0);
        EXPECT_EQ(main->params.stack_base, stack.base);
        EXPECT_EQ(main->params.stack_size, 8192u);
    }

    TEST_F(Walk, a_translating_board_runs_the_task_on_its_stack_block_as_its_data)
    {
        use("default_qemu_arm64");
        expect_idle(run());
        ASSERT_EQ(fake::reservations().size(), 2u);
        fake::Block const& stack = fake::reservations()[1];
        EXPECT_EQ(stack.size, 20480u);
        std::vector<fake::Call> const create = fake::calls_of("kos_task_create");
        ASSERT_EQ(create.size(), 1u);
        EXPECT_EQ(create[0].args[0], reinterpret_cast<uintptr_t>(stack.base));
        EXPECT_EQ(create[0].args[1], 20480u);
        fake::Thread const* const main = fake::spawned("main").at(0);
        EXPECT_EQ(main->params.stack_base, stack.base);
        EXPECT_EQ(main->params.stack_size, 20480u);
    }

    TEST_F(Walk, a_line_taker_is_claimed_pinned_to_its_core_and_unpinned_after_its_spawn)
    {
        use("alarm");
        expect_idle(run());
        std::vector<std::string> const seen = fake::sequence(
            {"kos_watch", "kos_thread_self", "kos_thread_affinity", "kos_irq_claim", "kos_task_create",
             "kos_handle_close"});
        std::vector<std::string> const expected = {
            "kos_thread_self", // the lowering's
            "kos_thread_self", "kos_thread_affinity", "kos_irq_claim", "kos_task_create", "kos_handle_close",
            "kos_thread_self", "kos_thread_affinity", "kos_watch", "kos_handle_close"};
        ASSERT_GE(seen.size(), expected.size());
        EXPECT_EQ(std::vector<std::string>(seen.begin(), seen.begin() + static_cast<ptrdiff_t>(expected.size())),
                  expected);
        std::vector<fake::Call> const pins = fake::calls_of("kos_thread_affinity");
        ASSERT_EQ(pins.size(), 2u);
        EXPECT_EQ(pins[0].args[1], 1u << 1) << "the sensor's core";
        EXPECT_EQ(pins[1].args[1], 0u) << "the init's default set again";
        std::vector<fake::Call> const claims = fake::calls_of("kos_irq_claim");
        ASSERT_EQ(claims.size(), 1u);
        EXPECT_EQ(claims[0].args[1], static_cast<uint64_t>(KOS_IRQ_LEVEL)) << "the PL031 holds its line";
        // The init keeps no line: the thread holds the only capability.
        for (fake::Cap const& c : fake::table())
        {
            EXPECT_NE(fake::objects()[c.object].kind, fake::Kind::LINE);
        }
    }

    TEST_F(Walk, a_program_s_line_the_device_pulses_is_claimed_as_an_edge)
    {
        use("pulse");
        fake::script({step::ready_all(), step::ready_all(), step::ready_all()});
        expect_idle(run());
        std::vector<fake::Call> const claims = fake::calls_of("kos_irq_claim");
        ASSERT_EQ(claims.size(), 3u) << "the two drivers' and the sensor's";
        EXPECT_EQ(claims[2].args[0], 86u);
        EXPECT_EQ(claims[2].args[1], static_cast<uint64_t>(KOS_IRQ_EDGE));
    }

    // --- diagnostics -------------------------------------------------------------------------

    TEST_F(Walk, a_death_is_reported_once_released)
    {
        use("golden_arm64");
        fake::script({step::ready_all(), step::die("sensor")});
        expect_idle(run());
        EXPECT_EQ(fake::console(), "init: `sensor` is dead and released\n");
    }

    // A console driver whose task ends before it is ready is counted dead at its death, not while
    // its members still sweep, and then restarted.
    TEST_F(Walk, a_console_start_that_ends_before_it_is_ready_is_counted_dead_at_its_death)
    {
        harness::Patched patched{systems::find("golden_xmc")};
        patched.task("console").restart_max = 1u;
        use(patched);
        fake::set_console_receives(false);
        fake::on_spawn = [](fake::Thread const&)
        {
            if (fake::instance("console") != nullptr)
            {
                fake::stall("console");
            }
        };
        fake::script({
            []
            {
                fake::on_spawn = nullptr;
                fake::cancel("console", KOS_EXIT_FAULT);
            },
            [this]
            {
                EXPECT_EQ(status("console").deaths, 0u) << "counted dead while its members sweep";
                EXPECT_TRUE(fake::slays().empty());
                fake::sweep("console");
            },
            step::nothing(),
        });
        expect_idle(run());
        EXPECT_EQ(fake::spawned("console").size(), 2u) << "the restart did not follow the death";
        EXPECT_EQ(status("console").deaths, 1u);
        EXPECT_TRUE(fake::slays().empty()) << "a task that ended on its own was slain";
        EXPECT_EQ(fake::releases().size(), 1u) << "the failed start releases the dead task";
    }

    // --- the generation ----------------------------------------------------------------------

    TEST_F(Walk, a_restart_under_a_reused_handle_is_not_ready_until_its_own_report)
    {
        use("chain");
        fake::Config c = harness::config(*system_);
        c.reuse_handles = true;
        fake::reset(c);
        fake::script({
            step::ready("sensor"),
            step::die("sensor"),
            []
            {
                ASSERT_EQ(fake::instance("sensor")->handle, fake::tasks()[0].handle) << "the handle came back";
                fake::ready("slow");
            },
            []
            {
                EXPECT_EQ(starts("late"), 0u) << "the readiness was the dead instance's";
                fake::ready("sensor");
            },
        });
        expect_idle(run());
        EXPECT_EQ(starts("late"), 1u);
    }

    TEST_F(Walk, each_restart_releases_the_dead_instance_before_it_creates_the_next)
    {
        use("golden_arm64");
        Steps steps = {step::ready_all()};
        for (int death = 0; death < 3; death++)
        {
            steps.push_back(step::die("sensor"));
            steps.push_back(step::ready_all());
        }
        fake::script(steps);
        expect_idle(run());
        std::vector<std::string> const seen = fake::sequence({"kos_task_kill", "kos_task_create"});
        std::vector<std::string> const expected = {
            "kos_task_create", "kos_task_create", "kos_task_create", "kos_task_kill", "kos_task_create",
            "kos_task_kill", "kos_task_create", "kos_task_kill", "kos_task_create"};
        EXPECT_EQ(seen, expected);
        std::vector<fake::Call> const kills = fake::releases();
        ASSERT_EQ(kills.size(), 3u);
        EXPECT_EQ(kills[0].args[0], fake::tasks()[0].handle);
    }

    TEST_F(Walk, a_crossing_the_kernel_seated_no_port_for_is_refused_at_boot)
    {
        harness::Patched patched{systems::find("golden_arm64")};
        patched.grant("sensor", 0).kind = KOS_GRANT_PORT;
        use(patched);
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::PANIC);
        EXPECT_EQ(outcome.message.find("init: `sensor` names crossing "), 0u) << outcome.message;
        EXPECT_TRUE(fake::calls_of("kos_notify_create").empty());
    }

    TEST_F(Walk, a_task_s_ceiling_is_its_grant_and_its_entry_runs_at_its_priority)
    {
        harness::Patched patched{systems::find("golden_arm64")};
        patched.task("app").ceiling = 20u;
        use(patched);
        fake::script({step::ready_all()});
        expect_idle(run());
        fake::Thread const* const app = fake::spawned("app").at(0);
        EXPECT_EQ(app->params.prio, 8u);
        ASSERT_NE(fake::instance("app"), nullptr);
        EXPECT_EQ(fake::instance("app")->ceiling, 20u) << "the declaration's ceiling, which the create takes";
        EXPECT_EQ(fake::instance("app")->decl, harness::index_of(patched.system(), "app") + 1u)
            << "app is created from its own declaration";

        // The board default: main at 2 under the build's top priority.
        use("default_qemu_arm64");
        expect_idle(run());
        fake::Thread const* const main = fake::spawned("main").at(0);
        EXPECT_EQ(main->params.prio, 2u);
        ASSERT_NE(fake::instance("main"), nullptr);
        EXPECT_EQ(fake::instance("main")->ceiling, 31u);
    }

    TEST_F(Walk, each_watcher_reads_its_watched_tasks_alone_in_watches_order)
    {
        use("chain");
        fake::script({step::ready_all(), step::ready_all(), step::die("mid"), step::ready_all()});
        expect_idle(run());
        kickos::init::TaskRecord const& watcher = harness::record(index("watcher"));
        ASSERT_NE(watcher.status, nullptr);
        fake::Block const* block = nullptr;
        for (fake::Block const& b : fake::reservations())
        {
            if (b.base == watcher.status)
            {
                block = &b;
            }
        }
        ASSERT_NE(block, nullptr);
        EXPECT_EQ(block->size, 4u * KICKOS_INIT_STATUS_RECORD_SIZE) << "a record per task it watches, no more";
        std::vector<std::string> const order = {"sensor", "mid", "top", "late"};
        for (uint16_t k = 0; k < order.size(); k++)
        {
            SCOPED_TRACE(order[k]);
            StatusFields read{};
            ASSERT_TRUE(kickos::init::status_read(&watcher.status[k], &read));
            StatusFields const kept = kickos::init::status_of(harness::record(index(order[k].c_str())));
            EXPECT_EQ(read.deaths, kept.deaths);
            EXPECT_EQ(read.restarts_left, kept.restarts_left);
            EXPECT_EQ(read.state, kept.state);
        }
        StatusFields mid{};
        ASSERT_TRUE(kickos::init::status_read(&watcher.status[1], &mid));
        EXPECT_EQ(mid.deaths, 1u);
        fake::Thread const* const spawned = fake::spawned("watcher").at(0);
        ASSERT_FALSE(spawned->windows.empty());
        EXPECT_EQ(spawned->windows[0].address, watcher.status);
    }

    // The fake hands each block out dirty, every count odd, so a record boot did not clear
    // stays odd through every write and its watcher reads none.
    TEST_F(Walk, every_status_record_reads_after_boot_over_a_dirty_reservation)
    {
        use("chain");
        expect_idle(run());
        kickos::init::TaskRecord const& watcher = harness::record(index("watcher"));
        ASSERT_NE(watcher.status, nullptr);
        std::vector<std::string> const order = {"sensor", "mid", "top", "late"};
        for (uint16_t k = 0; k < order.size(); k++)
        {
            SCOPED_TRACE(order[k]);
            EXPECT_EQ(watcher.status[k].count(), 2u) << "cleared, then written once";
            StatusFields read{};
            ASSERT_TRUE(kickos::init::status_read(&watcher.status[k], &read));
            EXPECT_EQ(read.deaths, 0u);
            EXPECT_EQ(read.state, kickos::init::STATUS_ALIVE);
        }
    }

    TEST_F(Walk, a_death_restarts_its_task_before_a_stalled_console_takes_the_diagnostic)
    {
        use("golden_xmc");
        fake::script({step::ready_all(), step::ready_all(),
                      []
                      {
                          // The console is up and stops receiving, its receiver alive.
                          fake::set_console_receives(false);
                          fake::die("sensor");
                      },
                      step::nothing()});
        expect_idle(run());
        std::vector<fake::Call> const& calls = fake::calls();
        size_t restarted = calls.size();
        size_t reported = calls.size();
        size_t spawns = 0;
        for (size_t k = 0; k < calls.size(); k++)
        {
            if (calls[k].fn == "kos_task_create" and calls[k].text == "sensor")
            {
                spawns++;
                if (spawns == 2u)
                {
                    restarted = k;
                }
            }
            if (calls[k].fn == "kos_send" and calls[k].args[1] != 0u and reported == calls.size())
            {
                reported = k;
            }
        }
        ASSERT_LT(restarted, calls.size()) << "the sensor restarted";
        ASSERT_LT(reported, calls.size()) << "its death reported";
        EXPECT_EQ(calls[reported].result, -KOS_ETIMEDOUT);
        EXPECT_LT(restarted, reported) << "the restart waits on no diagnostic";
    }

    TEST_F(Walk, a_diagnostic_on_a_console_that_stopped_receiving_is_bounded)
    {
        // The console is up and its receiver alive until the sensor dies.
        use("golden_xmc");
        fake::script({step::ready_all(), step::ready_all(),
                      []
                      {
                          fake::set_console_receives(false);
                          fake::die("sensor");
                      },
                      step::nothing()});
        Outcome const outcome = run();
        ASSERT_EQ(outcome.kind, Outcome::Kind::IDLE) << outcome.message;
        size_t lines = 0;
        for (fake::Call const& c : fake::calls_of("kos_send"))
        {
            if (c.args[1] != 0u)
            {
                lines++;
                EXPECT_EQ(c.args[2] - c.at,
                          static_cast<uint64_t>(std::chrono::nanoseconds(std::chrono::seconds{1}).count()));
                EXPECT_EQ(c.result, -KOS_ETIMEDOUT);
            }
        }
        EXPECT_EQ(lines, 1u) << "the death";
    }
}
