// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The lookups against qemu-arm64.yaml with the sensor taking the RTC's alarm line and health
// watching app, sensor and the sensor's endpoint, and a two-page /shm/log declared ahead of /shm/history: sensor holds
// the RTC window at place 0, the alarm at slot 0, its served endpoint at slot 1, the history at
// place 1 and the log at place 2; health holds /self/events at slot 0, the status block at place
// 0 and the history at place 1.

#include "lookup_seam.h"

#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/init_status.h>
#include <kickos/sys/rights.h>
#include <kickos/sys/task_enter.h>

#include <gtest/gtest.h>

#include <optional>

#include <signal.h>
#include <string.h>
#include <stdio.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>

namespace
{
    constexpr kos_cap_t CAP0 = KOS_SPAWN_DELEGATED_CAP0;
    constexpr uint32_t PAGE = 0x1000u;
    // Where the sensor's space maps the RTC, which is not its physical base 0x9010000.
    constexpr uintptr_t RTC_MAPPED = 0x7000000u;

    alignas(4096) unsigned char g_history[PAGE];
    alignas(4096) unsigned char g_log[2u * PAGE];

    uintptr_t history()
    {
        return reinterpret_cast<uintptr_t>(g_history);
    }

    void expect_no_window(seam::Found<struct kos_window> const& w, int rc)
    {
        EXPECT_EQ(w.rc, rc);
        EXPECT_EQ(w.out.address, nullptr);
        EXPECT_EQ(w.out.size, 0u);
        EXPECT_EQ(w.out.place, 0u);
        EXPECT_EQ(w.out.kind, 0u);
        EXPECT_EQ(w.out.flags, 0u);
    }

    void expect_cap(seam::Found<kos_cap_t> const& cap, kos_cap_t want)
    {
        EXPECT_EQ(cap.rc, 0);
        EXPECT_EQ(cap.out, want);
    }

    void expect_no_cap(seam::Found<kos_cap_t> const& cap, int rc)
    {
        EXPECT_EQ(cap.rc, rc);
        EXPECT_EQ(cap.out, 0u);
    }

    void expect_event(seam::Found<struct kos_event> const& e, uint32_t bits, kos_cap_t notification = CAP0)
    {
        EXPECT_EQ(e.rc, 0);
        EXPECT_EQ(e.out.notification, notification);
        EXPECT_EQ(e.out.bits, bits);
    }

    void expect_no_event(seam::Found<struct kos_event> const& e, int rc)
    {
        EXPECT_EQ(e.rc, rc);
        EXPECT_EQ(e.out.notification, 0u);
        EXPECT_EQ(e.out.bits, 0u);
    }

    class Lookup : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            seam::reset();
        }

        void as_sensor()
        {
            seam::windows = {seam::window(RTC_MAPPED, PAGE, KOS_WINDOW_DEVICE, 0),
                             seam::window(history(), PAGE, KOS_WINDOW_MEMORY, 0),
                             seam::window(reinterpret_cast<uintptr_t>(g_log), 2u * PAGE, KOS_WINDOW_MEMORY, 0)};
        }

        void as_health(seam::StatusBlock const& block)
        {
            seam::windows = {seam::window(block.base(), PAGE, KOS_WINDOW_MEMORY, KOS_WINDOW_RO),
                             seam::window(history(), PAGE, KOS_WINDOW_MEMORY, KOS_WINDOW_RO)};
        }
    };

    TEST_F(Lookup, an_event_is_found_by_the_name_its_task_watches)
    {
        kos_self_t const* const health = seam::task("health");
        expect_event(seam::event(health, "app"), 1u << 0);
        expect_event(seam::event(health, "sensor"), 1u << 1);
        expect_event(seam::event(health, "/svc/sensor"), 1u << 2); // the endpoint of a task it watches too
        expect_event(seam::event(seam::task("app"), "/svc/sensor"), 1u << 0, CAP0 + 1u);
        expect_event(seam::event(health, "/self/events"), 7u); // all three at once
        expect_event(seam::event(seam::task("app"), "/self/events"), 1u, CAP0 + 1u);
    }

    TEST_F(Lookup, an_event_not_given_says_why)
    {
        // The server of a path it watches, and what a task that watches nothing asks for.
        expect_no_event(seam::event(seam::task("app"), "sensor"), -KOS_EACCES);
        expect_no_event(seam::event(seam::task("sensor"), "app"), -KOS_EACCES);
        expect_no_event(seam::event(seam::task("sensor"), "/self/events"), -KOS_EACCES);
        expect_no_event(seam::event(nullptr, "sensor"), -KOS_EACCES);
        // A task nobody watches, a device nobody watches, no name at all.
        expect_no_event(seam::event(seam::task("health"), "health"), -KOS_ENOENT);
        expect_no_event(seam::event(seam::task("sensor"), "/raw/rtc"), -KOS_ENOENT);
        expect_no_event(seam::event(seam::task("health"), "app2"), -KOS_ENOENT);
        expect_no_event(seam::event(seam::task("health"), nullptr), -KOS_EINVAL);
        EXPECT_EQ(kos_find_event("app", nullptr), -KOS_EINVAL);
    }

    TEST_F(Lookup, a_server_finds_each_task_that_watches_it)
    {
        expect_cap(seam::watcher(seam::task("sensor"), 0u, nullptr), CAP0 + 2u);
        expect_cap(seam::watcher(seam::task("sensor"), 1u, nullptr), CAP0 + 3u);
        expect_no_cap(seam::watcher(seam::task("sensor"), 2u, nullptr), -KOS_ENOENT);
        expect_no_cap(seam::watcher(seam::task("health"), 0u, nullptr), -KOS_ENOENT);
        expect_no_cap(seam::watcher(nullptr, 0u, nullptr), -KOS_ENOENT);
    }

    TEST_F(Lookup, a_server_learns_each_watcher_s_rights_as_its_requests_carry_them)
    {
        uint32_t badge = ~0u;
        expect_cap(seam::watcher(seam::task("sensor"), 0u, &badge), CAP0 + 2u);
        EXPECT_EQ(badge, (1u << KOS_BADGE_SELECT_BITS) | KOS_RIGHT_WRITE) << "app's use, not its standard output";
        expect_cap(seam::watcher(seam::task("sensor"), 1u, &badge), CAP0 + 3u);
        EXPECT_EQ(badge, (3u << KOS_BADGE_SELECT_BITS) | KOS_RIGHT_READ) << "health's";
        expect_no_cap(seam::watcher(seam::task("sensor"), 2u, &badge), -KOS_ENOENT);
        EXPECT_EQ(badge, KOS_BADGE_NONE) << "past the last";
        badge = ~0u;
        expect_no_cap(seam::watcher(nullptr, 0u, &badge), -KOS_ENOENT);
        EXPECT_EQ(badge, KOS_BADGE_NONE);
    }

    TEST_F(Lookup, a_used_endpoint_and_a_served_one_are_two_lookups)
    {
        kos_self_t const* const app = seam::task("app");
        kos_self_t const* const sensor = seam::task("sensor");
        expect_cap(seam::endpoint(app, "/svc/sensor"), CAP0 + 0u);
        expect_cap(seam::served(sensor, "/svc/sensor"), CAP0 + 1u);
        expect_no_cap(seam::endpoint(sensor, "/svc/sensor"), -KOS_EACCES);
        expect_no_cap(seam::served(app, "/svc/sensor"), -KOS_EACCES);
        expect_no_cap(seam::endpoint(nullptr, "/svc/sensor"), -KOS_EACCES);
        for (char const* const none : {"/svc/sensors", "/svc/sens", "", "/raw/rtc", "/shm/history", "alarm"})
        {
            expect_no_cap(seam::endpoint(app, none), -KOS_ENOENT);
            expect_no_cap(seam::served(sensor, none), -KOS_ENOENT);
        }
        expect_no_cap(seam::endpoint(app, nullptr), -KOS_EINVAL);
        expect_no_cap(seam::served(sensor, nullptr), -KOS_EINVAL);
        EXPECT_EQ(kos_find_endpoint("/svc/sensor", nullptr), -KOS_EINVAL);
        EXPECT_TRUE(seam::asked.empty());
    }

    TEST_F(Lookup, a_device_window_is_where_the_kernel_answers_it)
    {
        as_sensor();
        auto const rtc = seam::device(seam::task("sensor"), "/raw/rtc");
        EXPECT_EQ(rtc.rc, 0);
        EXPECT_EQ(rtc.out.address, reinterpret_cast<void*>(RTC_MAPPED));
        EXPECT_EQ(rtc.out.size, PAGE);
        EXPECT_EQ(rtc.out.place, 0u);
        EXPECT_EQ(rtc.out.kind, KOS_WINDOW_DEVICE);
        EXPECT_EQ(seam::asked, std::vector<uint32_t>{0u});
    }

    TEST_F(Lookup, a_region_is_asked_once_at_its_window_place)
    {
        as_sensor();
        auto const mine = seam::memory(seam::task("sensor"), "/shm/history");
        EXPECT_EQ(mine.rc, 0);
        EXPECT_EQ(mine.out.address, g_history);
        EXPECT_EQ(mine.out.size, PAGE);
        EXPECT_EQ(mine.out.place, 1u);
        EXPECT_EQ(mine.out.kind, KOS_WINDOW_MEMORY);
        EXPECT_EQ(mine.out.flags, 0u);
        EXPECT_EQ(seam::asked, std::vector<uint32_t>{1u});
    }

    TEST_F(Lookup, each_region_is_its_own_size)
    {
        as_sensor();
        auto const log = seam::memory(seam::task("sensor"), "/shm/log");
        EXPECT_EQ(log.out.address, g_log);
        EXPECT_EQ(log.out.size, 2u * PAGE);
        EXPECT_EQ(log.out.place, 2u);
        EXPECT_EQ(seam::memory(seam::task("sensor"), "/shm/history").out.size, PAGE);
        EXPECT_EQ(seam::asked, (std::vector<uint32_t>{2u, 1u}));
    }

    TEST_F(Lookup, a_reader_s_region_sits_after_its_status_block_and_says_it_is_read_only)
    {
        seam::StatusBlock block(PAGE);
        as_health(block);
        auto const theirs = seam::memory(seam::task("health"), "/shm/history");
        EXPECT_EQ(theirs.rc, 0);
        EXPECT_EQ(theirs.out.address, g_history);
        EXPECT_EQ(theirs.out.place, 1u);
        EXPECT_EQ(theirs.out.flags, KOS_WINDOW_RO);
        EXPECT_EQ(seam::asked, std::vector<uint32_t>{1u});
    }

    TEST_F(Lookup, a_region_goes_by_the_name_the_composition_writes_and_no_part_of_it)
    {
        as_sensor();
        EXPECT_EQ(seam::memory(seam::task("sensor"), "/shm/history").rc, 0);
        expect_no_window(seam::memory(seam::task("sensor"), "history"), -KOS_ENOENT);
        expect_no_window(seam::memory(seam::task("sensor"), "/history"), -KOS_ENOENT);
        expect_no_window(seam::memory(seam::task("sensor"), "/shm/histories"), -KOS_ENOENT);
    }

    TEST_F(Lookup, a_line_is_found_by_the_role_its_entry_renamed_it_to)
    {
        auto const alarm = seam::irq(seam::task("sensor"), "alarm");
        EXPECT_EQ(alarm.rc, 0);
        EXPECT_EQ(alarm.out.cap, CAP0 + 0u);
        EXPECT_EQ(alarm.out.index, 0u);
        EXPECT_EQ(seam::irq(seam::task("sensor"), "/raw/rtc/alarm").rc, -KOS_ENOENT);
        auto const theirs = seam::irq(seam::task("app"), "alarm");
        EXPECT_EQ(theirs.rc, -KOS_ENOENT) << "a name of the sensor's own";
        EXPECT_EQ(theirs.out.cap, 0u);
        EXPECT_EQ(theirs.out.index, 0u);
        EXPECT_EQ(seam::irq(seam::task("sensor"), "/svc/sensor").rc, -KOS_ENOENT);
        EXPECT_EQ(seam::irq(seam::task("sensor"), nullptr).rc, -KOS_EINVAL);
        EXPECT_EQ(kos_find_irq("alarm", nullptr), -KOS_EINVAL);
    }

    TEST_F(Lookup, a_window_not_given_says_why)
    {
        kos_self_t const* const app = seam::task("app");
        expect_no_window(seam::device(app, "/raw/rtc"), -KOS_EACCES);
        expect_no_window(seam::memory(app, "/shm/history"), -KOS_EACCES);
        expect_no_window(seam::device(nullptr, "/raw/rtc"), -KOS_EACCES);
        expect_no_window(seam::memory(nullptr, "/shm/history"), -KOS_EACCES);
        expect_no_window(seam::device(app, "/raw/rtc2"), -KOS_ENOENT);
        // A name of another kind.
        kos_self_t const* const sensor = seam::task("sensor");
        expect_no_window(seam::device(sensor, "/shm/history"), -KOS_ENOENT);
        expect_no_window(seam::memory(sensor, "/raw/rtc"), -KOS_ENOENT);
        expect_no_window(seam::ports(sensor, "/raw/rtc"), -KOS_ENOENT);
        expect_no_window(seam::memory(seam::task("health"), "/self/status"), -KOS_ENOENT);
        expect_no_window(seam::device(sensor, nullptr), -KOS_EINVAL);
        expect_no_window(seam::memory(sensor, nullptr), -KOS_EINVAL);
        EXPECT_EQ(kos_find_device("/raw/rtc", nullptr), -KOS_EINVAL);
        EXPECT_EQ(kos_find_memory("/shm/history", nullptr), -KOS_EINVAL);
        EXPECT_TRUE(seam::asked.empty());
        struct kos_task_status st;
        EXPECT_EQ(seam::task_status(nullptr, 0, &st), -KOS_EINVAL);
    }

    TEST_F(Lookup, a_window_the_task_gave_back_is_refused)
    {
        seam::windows = {seam::window(RTC_MAPPED, PAGE, KOS_WINDOW_DEVICE, 0)};
        seam::stale = seam::window(history(), PAGE, KOS_WINDOW_MEMORY, 0);
        expect_no_window(seam::memory(seam::task("sensor"), "/shm/history"), -KOS_EACCES);
        seam::windows.clear();
        seam::stale = seam::window(RTC_MAPPED, PAGE, KOS_WINDOW_DEVICE, 0);
        expect_no_window(seam::device(seam::task("sensor"), "/raw/rtc"), -KOS_EACCES);
    }

    TEST_F(Lookup, a_window_of_another_kind_size_or_flags_at_the_place_is_refused)
    {
        kos_self_t const* const sensor = seam::task("sensor");
        as_sensor();
        seam::windows[0].kind = KOS_WINDOW_MEMORY;
        seam::windows[1].kind = KOS_WINDOW_DEVICE;
        expect_no_window(seam::device(sensor, "/raw/rtc"), -KOS_EACCES);
        expect_no_window(seam::memory(sensor, "/shm/history"), -KOS_EACCES);
        as_sensor();
        seam::windows[0].flags = KOS_WINDOW_UNCACHED;
        seam::windows[1].flags = KOS_WINDOW_RO;
        expect_no_window(seam::device(sensor, "/raw/rtc"), -KOS_EACCES);
        expect_no_window(seam::memory(sensor, "/shm/history"), -KOS_EACCES);
        as_sensor();
        seam::windows[0].size = 2u * PAGE;
        seam::windows[1].size = PAGE / 2u;
        expect_no_window(seam::device(sensor, "/raw/rtc"), -KOS_EACCES);
        expect_no_window(seam::memory(sensor, "/shm/history"), -KOS_EACCES);
    }

    TEST_F(Lookup, a_status_window_of_other_flags_gives_no_status)
    {
        seam::StatusBlock block(PAGE);
        as_health(block);
        seam::windows[0].flags = 0;
        struct kos_task_status st;
        EXPECT_EQ(seam::task_status(seam::task("health"), 0, &st), -KOS_EINVAL);
    }

    TEST_F(Lookup, an_open_arms_the_line_its_caller_attached_where_the_caller_gives_the_event)
    {
        // The sensor's line is one it attaches itself: no watch gives it a bit.
        constexpr struct kos_event OWN = {0x77u, 1u};
        kos_self_t const* const sensor = seam::task("sensor");
        auto const armed = seam::lines_arm(sensor, "/raw/rtc", OWN);
        EXPECT_EQ(armed.rc, 0);
        EXPECT_EQ(armed.out.notification, OWN.notification);
        EXPECT_EQ(armed.out.bits, OWN.bits);
        EXPECT_EQ(seam::acked, (std::vector<kos_cap_t>{CAP0}));
        seam::ack_rc = -KOS_EINVAL; // attached to nothing
        EXPECT_EQ(seam::lines_arm(sensor, "/raw/rtc", OWN).rc, 0);
        seam::ack_rc = -KOS_EPERM;
        EXPECT_EQ(seam::lines_arm(sensor, "/raw/rtc", OWN).rc, -KOS_EPERM);
        seam::acked.clear();
        EXPECT_EQ(seam::lines_arm(sensor, "/raw/rtc2", OWN).rc, 0);
        EXPECT_EQ(seam::lines_arm(sensor, nullptr, OWN).rc, 0);
        EXPECT_EQ(seam::lines_arm(nullptr, "/raw/rtc", OWN).rc, 0);
        EXPECT_EQ(seam::lines_arm(sensor, "/raw/rtc", {}).out.bits, 0u) << "the composition attached none";
        EXPECT_TRUE(seam::acked.empty());
    }

    // ---------------------------------------------------------------------------------------
    // The status read

    void write(seam::StatusBlock& block, char const* task, uint32_t deaths, uint8_t restarts_left,
               uint8_t state)
    {
        kickos::init::status_write(block.record(seam::watched_at("health", task)),
                                   kickos::init::StatusFields{deaths, restarts_left, state});
    }

    TEST_F(Lookup, a_stable_record_is_the_watched_tasks_own)
    {
        seam::StatusBlock block(PAGE);
        as_health(block);
        write(block, "sensor", 1, 2, kickos::init::STATUS_ALIVE);
        write(block, "app", 4, 0, kickos::init::STATUS_DEPENDENCY_DOWN);

        struct kos_task_status st;
        ASSERT_EQ(seam::task_status(seam::task("health"), 0, &st), 0);
        EXPECT_STREQ(st.name, "app");
        EXPECT_FALSE(st.alive);
        EXPECT_EQ(st.deaths, 4u);
        EXPECT_EQ(st.restarts_left, 0u);
        EXPECT_TRUE(st.dependency_down);

        ASSERT_EQ(seam::task_status(seam::task("health"), 1, &st), 0);
        EXPECT_STREQ(st.name, "sensor");
        EXPECT_TRUE(st.alive);
        EXPECT_EQ(st.deaths, 1u);
        EXPECT_EQ(st.restarts_left, 2u);
        EXPECT_FALSE(st.dependency_down);

        EXPECT_TRUE(seam::sleeps.empty());
        EXPECT_EQ(seam::asked, (std::vector<uint32_t>{0u, 0u}));
    }

    TEST_F(Lookup, past_the_last_watched_task_answers_einval)
    {
        seam::StatusBlock block(PAGE);
        as_health(block);
        struct kos_task_status st;
        EXPECT_EQ(seam::task_status(seam::task("health"), 3, &st), -KOS_EINVAL);
        EXPECT_EQ(seam::task_status(seam::task("sensor"), 0, &st), -KOS_EINVAL);
        EXPECT_EQ(seam::task_status(seam::task("health"), 0, nullptr), -KOS_EINVAL);
    }

    TEST_F(Lookup, a_status_block_not_held_as_granted_answers_einval)
    {
        seam::StatusBlock block(PAGE);
        struct kos_task_status st;
        EXPECT_EQ(seam::task_status(seam::task("health"), 0, &st), -KOS_EINVAL);
        as_health(block);
        seam::windows[0].size = 2u * PAGE;
        EXPECT_EQ(seam::task_status(seam::task("health"), 0, &st), -KOS_EINVAL);
        as_health(block);
        seam::windows[0].kind = KOS_WINDOW_DEVICE;
        EXPECT_EQ(seam::task_status(seam::task("health"), 0, &st), -KOS_EINVAL);
    }

    TEST_F(Lookup, a_record_held_odd_is_slept_on_until_the_write_ends)
    {
        constexpr size_t HELD_SLEEPS = 250u;
        seam::StatusBlock block(PAGE);
        as_health(block);
        std::optional<kickos::init::StatusWriter> sensor;
        sensor.emplace(block.record(seam::watched_at("health", "sensor")));
        sensor->deaths(3u);
        seam::on_sleep = [&]()
        {
            if (seam::sleeps.size() == HELD_SLEEPS)
            {
                sensor->restarts_left(7u);
                sensor->state(kickos::init::STATUS_ALIVE);
                sensor.reset();
            }
        };
        struct kos_task_status st;
        ASSERT_EQ(seam::task_status(seam::task("health"), 1, &st), 0);
        EXPECT_EQ(st.deaths, 3u);
        EXPECT_EQ(st.restarts_left, 7u);
        EXPECT_TRUE(st.alive);
        EXPECT_EQ(seam::sleeps, std::vector<int64_t>(HELD_SLEEPS, 1000000));
    }

    // A write landing between the reader's two loads of the count: the block is unreadable until
    // the first load faults, which opens it and single-steps that one load; the trap after it
    // starts a write and stores the deaths alone, and the next sleep finishes the write. It holds
    // only while that load is the read's first access to the block.
#if defined(__x86_64__) && defined(__linux__)
    constexpr long long TRAP_FLAG = 0x100;
    seam::StatusBlock* g_torn_block;
    kickos::init::StatusRecord* g_torn;
    std::optional<kickos::init::StatusWriter> g_torn_write;

    void on_fault(int, siginfo_t*, void* context)
    {
        mprotect(reinterpret_cast<void*>(g_torn_block->base()), g_torn_block->size(), PROT_READ | PROT_WRITE);
        static_cast<ucontext_t*>(context)->uc_mcontext.gregs[REG_EFL] |= TRAP_FLAG;
    }

    void on_step(int, siginfo_t*, void* context)
    {
        g_torn_write.emplace(g_torn);
        g_torn_write->deaths(9u);
        static_cast<ucontext_t*>(context)->uc_mcontext.gregs[REG_EFL] &= ~TRAP_FLAG;
    }
#endif

    TEST_F(Lookup, a_write_between_the_two_loads_is_read_again)
    {
#if defined(__x86_64__) && defined(__linux__)
        seam::StatusBlock block(PAGE);
        as_health(block);
        g_torn_block = &block;
        g_torn = block.record(seam::watched_at("health", "sensor"));
        kickos::init::status_write(g_torn, kickos::init::StatusFields{1, 2, kickos::init::STATUS_ALIVE});
        seam::on_sleep = [&]()
        {
            g_torn_write->restarts_left(1u);
            g_torn_write.reset();
        };

        struct sigaction fault = {};
        fault.sa_sigaction = on_fault;
        fault.sa_flags = SA_SIGINFO;
        struct sigaction step = fault;
        step.sa_sigaction = on_step;
        struct sigaction old_fault;
        struct sigaction old_step;
        ASSERT_EQ(sigaction(SIGSEGV, &fault, &old_fault), 0);
        ASSERT_EQ(sigaction(SIGTRAP, &step, &old_step), 0);
        ASSERT_EQ(mprotect(reinterpret_cast<void*>(block.base()), block.size(), PROT_NONE), 0);

        struct kos_task_status st;
        int const rc = seam::task_status(seam::task("health"), 1, &st);

        sigaction(SIGSEGV, &old_fault, nullptr);
        sigaction(SIGTRAP, &old_step, nullptr);
        ASSERT_EQ(rc, 0);
        EXPECT_EQ(st.deaths, 9u);
        EXPECT_EQ(st.restarts_left, 1u);
        EXPECT_EQ(seam::sleeps.size(), 1u);
#else
        GTEST_SKIP() << "single-steps one load, which this host's arm does on x86_64 Linux alone";
#endif
    }

    // ---------------------------------------------------------------------------------------
    // The entry of a task kos_task_create started

    // The block the kernel writes at the top of the entry thread's stack: struct kos_task_args
    // and a vector of two.
    struct Args
    {
        uintptr_t words[6];
        kos_task_args* head()
        {
            return reinterpret_cast<kos_task_args*>(words);
        }
    };

    Args args_of(char const* name, char* arg1)
    {
        kos_table_task const* const tasks = reinterpret_cast<kos_table_task const*>(kickos_table + 1);
        Args a = {};
        a.words[0] = 2;
        a.words[1] = static_cast<uintptr_t>(seam::task(name) - tasks);
        a.words[2] = 0;
        uintptr_t const vector = reinterpret_cast<uintptr_t>(&a.words[3]);
        a.words[3] = reinterpret_cast<uintptr_t>(name) - vector;
        a.words[4] = reinterpret_cast<uintptr_t>(arg1) - vector;
        a.words[5] = 0;
        return a;
    }

    TEST_F(Lookup, the_entry_takes_its_declaration_s_record_and_exits_zero_when_it_returns)
    {
        char arg1[] = "role";
        Args a = args_of("app", arg1);
        int argc = -1;
        char** argv = nullptr;
        seam::entry_seen = [&](kos_self_t const* self)
        {
            auto const own = reinterpret_cast<seam::TaskSelf const*>(self);
            argc = own->argc;
            argv = own->argv;
        };
        int code = -1;
        try
        {
            kickos_program_entry(a.head());
        }
        catch (seam::Exit const& exit)
        {
            code = exit.code;
        }
        EXPECT_EQ(seam::entered_record.name, seam::task("app")->name);
        EXPECT_EQ(seam::entered_record.first_grant, seam::task("app")->first_grant);
        EXPECT_EQ(argc, 2);
        ASSERT_NE(argv, nullptr);
        EXPECT_EQ(argv[1], arg1);
        EXPECT_EQ(argv[2], nullptr);
        EXPECT_EQ(code, 0);
    }

    TEST_F(Lookup, the_entry_makes_its_declaration_the_one_the_lookups_read)
    {
        char arg1[] = "role";
        Args a = args_of("app", arg1);
        kos_self_t const* seen = nullptr;
        kos_cap_t cap = KOS_CAP_NONE;
        seam::entry_seen = [&](kos_self_t const*)
        {
            seen = kos_self();
            EXPECT_EQ(kos_find_endpoint("/svc/sensor", &cap), 0);
        };
        try
        {
            kickos_program_entry(a.head());
        }
        catch (seam::Exit const&)
        {
        }
        EXPECT_EQ(seen, seam::task("app"));
        EXPECT_NE(cap, KOS_CAP_NONE);
        EXPECT_EQ(cap, seam::endpoint(seam::task("app"), "/svc/sensor").out);
    }

    TEST_F(Lookup, the_entry_flushes_what_a_returning_entry_printed)
    {
        fflush(stdout);
        int const console = dup(STDOUT_FILENO);
        FILE* const sink = tmpfile();
        ASSERT_NE(sink, nullptr);
        ASSERT_GE(dup2(fileno(sink), STDOUT_FILENO), 0);
        seam::entry_print = "unterminated";
        Args a = args_of("app", nullptr);
        try
        {
            kickos_program_entry(a.head());
        }
        catch (seam::Exit const&)
        {
        }
        char got[32] = {};
        ssize_t const n = pread(fileno(sink), got, sizeof(got) - 1u, 0);
        dup2(console, STDOUT_FILENO);
        close(console);
        fclose(sink);
        EXPECT_EQ(n, 12);
        EXPECT_STREQ(got, "unterminated");
    }

    TEST_F(Lookup, the_entry_keeps_the_code_it_exits_with)
    {
        seam::entry_exit = 5;
        Args a = args_of("sensor", nullptr);
        int code = -1;
        try
        {
            kickos_program_entry(a.head());
        }
        catch (seam::Exit const& exit)
        {
            code = exit.code;
        }
        EXPECT_EQ(seam::entered_record.name, seam::task("sensor")->name);
        EXPECT_EQ(code, 5);
    }
}
