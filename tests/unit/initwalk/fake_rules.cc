// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The scripted kernel refuses what the kernel refuses, each rule against a call that breaks it, so
// a walk that breaks one fails here as it would on a board.

#include "fake_kernel.h"
#include "harness.h"

#include <kickos/sys/errno.h>
#include <kickos/sys/uart.h> // kos_uart_req

#include <gtest/gtest.h>

#include <string>

namespace
{
    void entry(void*)
    {
    }

    // A millisecond past the fake clock.
    kos_monotonic_t soon()
    {
        return kos_after(kos_monotonic_now(), kos_ms(1));
    }

    class Fake : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            fake::reset(config_);
        }

        void with(fake::Config const& config)
        {
            config_ = config;
            fake::reset(config_);
        }

        kos_task_t task(void* data = nullptr, uint32_t size = 0u)
        {
            kos_task_t t = KOS_TASK_NONE;
            EXPECT_EQ(fake::empty_task(data, size, &t), 0);
            return t;
        }

        // The task the thread joins rides in `arg`, which `entry` ignores.
        kos_thread_params params(kos_task_t t)
        {
            kos_thread_params p = {};
            p.entry = entry;
            p.arg = reinterpret_cast<void*>(static_cast<uintptr_t>(t));
            p.name = "t";
            p.prio = 10;
            return p;
        }

        int spawn(kos_thread_params const& p)
        {
            kos_thread_t thread = KOS_THREAD_NONE;
            return fake::spawn_into(&p, static_cast<kos_task_t>(reinterpret_cast<uintptr_t>(p.arg)), &thread);
        }

        fake::Config config_;
    };

    TEST_F(Fake, a_stack_off_its_alignment_or_below_the_floor_is_refused)
    {
        fake::Config c;
        c.min_stack = 1024u;
        with(c);
        auto const block = static_cast<unsigned char*>(kos_ram_alloc(4096u));
        kos_thread_params p = params(task());
        p.stack_base = block;
        p.stack_size = 4096u;
        EXPECT_EQ(spawn(p), 0);
        p.stack_base = block + 8;
        p.stack_size = 2048u;
        EXPECT_EQ(spawn(p), -KOS_EINVAL);
        p.stack_base = block;
        p.stack_size = 2040u;
        EXPECT_EQ(spawn(p), -KOS_EINVAL);
        p.stack_size = 512u;
        EXPECT_EQ(spawn(p), -KOS_EINVAL);
    }

    TEST_F(Fake, a_masked_stack_is_one_whole_stride)
    {
        fake::Config c;
        c.sp_masked = true;
        c.stride = 4096u;
        with(c);
        kos_thread_params p = params(task());
        p.stack_base = kos_ram_alloc(4096u);
        p.stack_size = 2048u;
        EXPECT_EQ(spawn(p), -KOS_EINVAL);
        p.stack_size = 4096u;
        EXPECT_EQ(spawn(p), 0);
    }

    TEST_F(Fake, a_translating_stack_lies_in_its_task_s_data_region)
    {
        fake::Config c;
        c.translating = true;
        with(c);
        void* const data = kos_ram_alloc(8192u);
        void* const other = kos_ram_alloc(8192u);
        kos_thread_params p = params(task(data, 8192u));
        p.stack_base = other;
        p.stack_size = 8192u;
        EXPECT_EQ(spawn(p), -KOS_EPERM);
        p.stack_base = data;
        EXPECT_EQ(spawn(p), 0);
    }

    TEST_F(Fake, a_translating_board_hands_over_and_maps_whole_reservations)
    {
        fake::Config c;
        c.translating = true;
        with(c);
        void* const data = kos_ram_alloc(8192u);
        kos_task_t t = KOS_TASK_NONE;
        EXPECT_EQ(fake::empty_task(data, 4096u, &t), -KOS_EPERM);
        kos_thread_params p = params(task());
        kos_window const half = {reinterpret_cast<uintptr_t>(kos_ram_alloc(8192u)), 4096u, KOS_WINDOW_MEMORY, 0};
        p.windows = &half;
        p.window_count = 1;
        EXPECT_EQ(spawn(p), -KOS_EPERM);
    }

    TEST_F(Fake, a_window_list_naming_one_memory_base_twice_is_refused)
    {
        uintptr_t const base = reinterpret_cast<uintptr_t>(kos_ram_alloc(256u));
        kos_window const twice[] = {{base, 256u, KOS_WINDOW_MEMORY, 0}, {base, 128u, KOS_WINDOW_MEMORY, KOS_WINDOW_RO}};
        kos_thread_params p = params(task());
        p.windows = twice;
        p.window_count = 2;
        EXPECT_EQ(spawn(p), -KOS_EINVAL);
    }

    TEST_F(Fake, a_device_or_port_window_carries_no_flags)
    {
        kos_window const device = {0x40000000u, 0x100u, KOS_WINDOW_DEVICE, KOS_WINDOW_RO};
        kos_window const ports = {0x60u, 4u, KOS_WINDOW_PORTS, KOS_WINDOW_UNCACHED};
        kos_thread_params p = params(task());
        p.window_count = 1;
        p.windows = &device;
        EXPECT_EQ(spawn(p), -KOS_EINVAL);
        p.windows = &ports;
        EXPECT_EQ(spawn(p), -KOS_EINVAL);
    }

    TEST_F(Fake, a_device_window_a_live_thread_holds_is_busy)
    {
        kos_window const device = {0x40000000u, 0x100u, KOS_WINDOW_DEVICE, 0};
        kos_thread_params p = params(task());
        p.windows = &device;
        p.window_count = 1;
        EXPECT_EQ(spawn(p), 0);
        kos_thread_params q = params(task());
        q.windows = &device;
        q.window_count = 1;
        EXPECT_EQ(spawn(q), -KOS_EBUSY);
    }

    TEST_F(Fake, a_claimed_line_is_busy)
    {
        kos_cap_t line = KOS_CAP_NONE;
        EXPECT_EQ(kos_irq_claim(7, 0u, &line), 0);
        EXPECT_EQ(kos_irq_claim(7, 0u, &line), -KOS_EBUSY);
    }

    TEST_F(Fake, the_init_s_table_holds_what_the_supply_backs)
    {
        fake::Config c;
        c.limits.cap_table = c.cap_reserved + 1u;
        with(c);
        kos_cap_t cap = KOS_CAP_NONE;
        EXPECT_EQ(kos_notify_create(&cap), 0);
        EXPECT_EQ(kos_endpoint_create(&cap), -KOS_EMFILE);
    }

    TEST_F(Fake, each_pool_holds_what_the_build_declares)
    {
        fake::Config c;
        c.limits.tasks = 1u;
        c.limits.threads = 1u;
        c.limits.endpoints = 1u;
        c.limits.notifications = 1u;
        c.limits.irq_handles = 1u;
        with(c);
        kos_task_t t = task();
        kos_task_t second = KOS_TASK_NONE;
        EXPECT_EQ(fake::empty_task(nullptr, 0u, &second), -KOS_ENOMEM);
        EXPECT_EQ(spawn(params(t)), 0);
        EXPECT_EQ(spawn(params(t)), -KOS_ENOMEM);
        kos_cap_t cap = KOS_CAP_NONE;
        EXPECT_EQ(kos_endpoint_create(&cap), 0);
        EXPECT_EQ(kos_endpoint_create(&cap), -KOS_ENOMEM);
        EXPECT_EQ(kos_notify_create(&cap), 0);
        EXPECT_EQ(kos_notify_create(&cap), -KOS_ENOMEM);
        EXPECT_EQ(kos_irq_claim(3, 0u, &cap), 0);
        EXPECT_EQ(kos_irq_claim(4, 0u, &cap), -KOS_ENOMEM);
    }

    TEST_F(Fake, the_domain_pool_counts_every_space_on_a_translating_board)
    {
        fake::Config c;
        c.translating = true;
        c.limits.domains = 4u;
        with(c);
        task();
        kos_task_t second = KOS_TASK_NONE;
        EXPECT_EQ(fake::empty_task(nullptr, 0u, &second), -KOS_ENOMEM) << "the kernel's two, the init's, one task";
    }

    TEST_F(Fake, root_s_free_regions_and_the_ram_owner_slots_run_out)
    {
        fake::Config c;
        c.limits.free_regions = 1u;
        c.limits.ram_owners = 2u;
        with(c);
        void* const a = kos_ram_alloc(256u);
        void* const b = kos_ram_alloc(256u);
        EXPECT_EQ(kos_ram_alloc(256u), nullptr);
        EXPECT_EQ(kos_mem_self_grant(a, 256u, 0u), 0);
        EXPECT_EQ(kos_mem_self_grant(b, 256u, 0u), -KOS_ENOMEM);
    }

    TEST_F(Fake, a_spawn_stays_within_its_task_s_priority_ceiling)
    {
        kos_task_t const t = task();
        fake::narrow_task(t, 9u, 0u);
        kos_thread_params p = params(t);
        EXPECT_EQ(spawn(p), -KOS_EPERM) << "priority 10 over the ceiling 9";
        p.prio = 9;
        EXPECT_EQ(spawn(p), 0);
    }

    TEST_F(Fake, a_spawn_passes_no_authority_the_init_lacks)
    {
        fake::Config c;
        c.authority = KOS_AUTH_MEMORY;
        with(c);
        kos_thread_params p = params(task());
        p.authority = KOS_AUTH_IRQ;
        EXPECT_EQ(spawn(p), -KOS_EPERM);
    }

    TEST_F(Fake, another_creator_s_task_is_refused_to_the_init)
    {
        kos_task_t const foreign = fake::foreign_task();
        int status = 0;
        EXPECT_EQ(kos_task_state(foreign, nullptr), -KOS_EPERM);
        EXPECT_EQ(kos_task_slay(foreign), -KOS_EPERM);
        EXPECT_EQ(kos_task_state(foreign, &status), -KOS_EPERM);
        EXPECT_EQ(spawn(params(foreign)), -KOS_EPERM);
    }

    TEST_F(Fake, a_notification_raised_needs_signal_and_waited_on_needs_its_binding)
    {
        kos_cap_t note = KOS_CAP_NONE;
        ASSERT_EQ(kos_notify_create(&note), 0);
        uint32_t bits = 0;
        EXPECT_EQ(kos_notify_wait(1u, KOS_POLL, &bits), -KOS_EPERM) << "not bound";
        kos_cap_t raiser = KOS_CAP_NONE;
        ASSERT_EQ(kos_notify_badge(note, 3u, &raiser), 0);
        ASSERT_EQ(kos_cap_narrow(raiser, KOS_CAP_WAIT), 0);
        EXPECT_EQ(kos_notify(raiser), -KOS_EACCES);
        ASSERT_EQ(kos_notify_bind(note), 0);
        EXPECT_EQ(kos_notify_wait(0u, KOS_POLL, &bits), -KOS_EINVAL) << "an empty mask";
        EXPECT_EQ(kos_notify_wait(1u, KOS_POLL, &bits), -KOS_EAGAIN) << "nothing pending";
    }

    TEST_F(Fake, an_instance_watch_arms_only_with_a_past_incarnation_in_the_way_and_raises_once)
    {
        with(harness::config(systems::find("golden_arm64")));
        kos_cap_t note = KOS_CAP_NONE;
        ASSERT_EQ(kos_notify_create(&note), 0);
        ASSERT_EQ(kos_notify_bind(note), 0);
        kos_cap_t copy = KOS_CAP_NONE;
        ASSERT_EQ(kos_notify_badge(note, 5u, &copy), 0);
        size_t const object = static_cast<size_t>(fake::object_of(note));
        uint32_t const refs = fake::objects()[object].refs;
        enum kos_watch_kind const kind = KOS_WATCH_INSTANCE;
        uint32_t const events = KOS_INSTANCE_STARTABLE;
        uintptr_t const sensor = static_cast<uintptr_t>(harness::index_of(systems::find("golden_arm64"), "sensor"));
        kos_cap_t watch = KOS_CAP_NONE;
        EXPECT_EQ(kos_watch(kind, events, sensor, copy, nullptr), -KOS_EINVAL) << "no out-pointer";
        EXPECT_EQ(kos_watch(kind, events, 0xFFFFu, copy, &watch), -KOS_ENOENT);
        EXPECT_EQ(kos_watch(kind, events, sensor, copy, &watch), -KOS_EALREADY) << "nothing in the way";
        EXPECT_EQ(watch, KOS_CAP_NONE);

        fake::retire("sensor");
        kos_task_params p = {};
        p.instance = "sensor";
        kos_task_t t = KOS_TASK_NONE;
        EXPECT_EQ(kos_task_create("sensor", &p, &t), -KOS_EAGAIN);
        ASSERT_EQ(kos_watch(kind, events, sensor, copy, &watch), 0);
        ASSERT_NE(watch, KOS_CAP_NONE);
        EXPECT_EQ(fake::objects()[object].refs, refs + 1u);
        EXPECT_EQ(kos_handle_close(copy), 0) << "the watch holds a reference of its own";
        uint32_t bits = 0;
        EXPECT_EQ(kos_notify_wait(1u << 5, KOS_POLL, &bits), -KOS_EAGAIN);
        fake::retired("sensor");
        EXPECT_EQ(kos_notify_wait(1u << 5, KOS_POLL, &bits), 0);
        EXPECT_EQ(bits, 1u << 5);
        fake::retire("sensor");
        fake::retired("sensor");
        EXPECT_EQ(kos_notify_wait(1u << 5, KOS_POLL, &bits), -KOS_EAGAIN) << "raised once";
        EXPECT_EQ(kos_handle_close(watch), 0);
        EXPECT_EQ(fake::objects()[object].refs, refs - 1u) << "the copy and the watch gone";
    }

    TEST_F(Fake, a_priority_below_the_range_and_an_authority_bit_past_the_defined_ones_are_invalid)
    {
        kos_thread_params p = params(task());
        p.prio = 0;
        EXPECT_EQ(spawn(p), -KOS_EINVAL);
        p.prio = 10;
        p.authority = static_cast<uint32_t>(KOS_AUTH_ALL) + 1u;
        EXPECT_EQ(spawn(p), -KOS_EINVAL);
    }

    TEST_F(Fake, a_spawn_past_its_task_s_ceiling_of_a_pool_is_refused_eagain)
    {
        fake::Config c;
        c.limits.task_endpoints = 1u;
        with(c);
        kos_cap_t a = KOS_CAP_NONE;
        kos_cap_t b = KOS_CAP_NONE;
        ASSERT_EQ(kos_endpoint_create(&a), 0);
        ASSERT_EQ(kos_endpoint_create(&b), 0);
        kos_cap_grant const two[] = {{a, KOS_CAP_SIGNAL}, {b, KOS_CAP_SIGNAL}};
        kos_thread_params p = params(task());
        p.caps = two;
        p.cap_count = 1;
        EXPECT_EQ(spawn(p), 0);
        p.cap_count = 2;
        EXPECT_EQ(spawn(p), -KOS_EAGAIN);
    }

    TEST_F(Fake, a_spawn_whose_cores_the_task_s_grant_does_not_meet_is_refused)
    {
        fake::Config c;
        c.multicore = true;
        c.kernel_cores = 4u;
        with(c);
        kos_task_t const t = task();
        fake::narrow_task(t, 0u, 1u << 1);
        kos_thread_params p = params(t);
        p.core_mask = 1u << 2;
        EXPECT_EQ(spawn(p), -KOS_EPERM);
        p.core_mask = 1u << 7;
        EXPECT_EQ(spawn(p), -KOS_EINVAL);
        p.core_mask = (1u << 1) | (1u << 2);
        EXPECT_EQ(spawn(p), 0) << "a partial overlap is intersected";
    }

    TEST_F(Fake, a_claim_past_the_lines_a_kernel_owned_line_and_the_init_s_ceiling_are_refused)
    {
        fake::Config c;
        c.max_irq = 32u;
        c.kernel_lines = {5};
        c.limits.task_lines = 1u;
        with(c);
        kos_cap_t line = KOS_CAP_NONE;
        EXPECT_EQ(kos_irq_claim(32, 0u, &line), -KOS_EINVAL);
        EXPECT_EQ(kos_irq_claim(5, 0u, &line), -KOS_EPERM);
        EXPECT_EQ(kos_irq_claim(6, 0u, &line), 0);
        EXPECT_EQ(kos_irq_claim(7, 0u, &line), -KOS_EAGAIN);
    }

    TEST_F(Fake, above_one_core_a_claim_needs_the_claimer_on_exactly_one_core_of_the_build)
    {
        fake::Config c;
        c.multicore = true;
        c.kernel_cores = 2u;
        with(c);
        kos_cap_t line = KOS_CAP_NONE;
        kos_thread_t const self = kos_thread_self();
        ASSERT_EQ(kos_thread_affinity(self, 0x3u), 0x3);
        EXPECT_EQ(kos_irq_claim(6, 0u, &line), -KOS_EPERM);
        ASSERT_EQ(kos_thread_affinity(self, 1u << 4), 1 << 4);
        EXPECT_EQ(kos_irq_claim(6, 0u, &line), -KOS_EPERM);
        ASSERT_EQ(kos_thread_affinity(self, 1u << 1), 1 << 1);
        EXPECT_EQ(kos_irq_claim(6, 0u, &line), 0);
    }

    TEST_F(Fake, a_reservation_comes_back_dirty_with_every_word_odd)
    {
        void* const block = kos_ram_alloc(64u);
        ASSERT_NE(block, nullptr);
        uint32_t const* const words = static_cast<uint32_t const*>(block);
        for (size_t i = 0; i < 64u / sizeof(uint32_t); i++)
        {
            EXPECT_NE(words[i] & 1u, 0u) << "word " << i;
        }
    }

    // The slay answers at once; the watch armed before it reports the end then, and the death once
    // every member is swept, the hold going with it.
    TEST_F(Fake, a_slay_keeps_the_hold_until_every_member_is_swept)
    {
        fake::Config c;
        c.reuse_handles = true;
        with(c);
        kos_cap_t note = KOS_CAP_NONE;
        ASSERT_EQ(kos_notify_create(&note), 0);
        ASSERT_EQ(kos_notify_bind(note), 0);
        kos_cap_t copy = KOS_CAP_NONE;
        ASSERT_EQ(kos_notify_badge(note, 3u, &copy), 0);
        kos_task_t const t = task();
        ASSERT_EQ(spawn(params(t)), 0);
        ASSERT_EQ(kos_watch(KOS_WATCH_TASK, KOS_TASK_DEAD, t, copy, nullptr), 0);
        fake::stall("t");
        uint64_t const before = fake::now();
        EXPECT_EQ(kos_task_slay(t), 0);
        EXPECT_EQ(fake::now(), before) << "the slay waited";
        uint32_t bits = 0;
        EXPECT_EQ(kos_notify_wait(1u << 3, KOS_POLL, &bits), -KOS_EAGAIN) << "dead mid-sweep";
        EXPECT_FALSE(fake::tasks().at(0).released) << "a member still sweeping";
        EXPECT_EQ(kos_task_state(t, nullptr), static_cast<int>(KOS_TASK_ENDED))
            << "the hold went before the death";
        EXPECT_EQ(kos_task_slay(t), 0) << "a second slay before the death";
        EXPECT_NE(task(), t) << "its handle is not handed out again yet";
        fake::sweep("t");
        EXPECT_EQ(kos_notify_wait(1u << 3, KOS_POLL, &bits), 0) << "the death went unreported";
        EXPECT_TRUE(fake::tasks().at(0).released);
        EXPECT_EQ(kos_task_state(t, nullptr), -KOS_EBADF) << "the hold outlived the death";
        EXPECT_EQ(kos_task_slay(t), -KOS_EBADF);
        EXPECT_EQ(task(), t);
    }

    TEST_F(Fake, a_fresh_endpoint_with_its_creator_seated_parks_a_send_until_its_receiver_waits)
    {
        kos_cap_t ep = KOS_CAP_NONE;
        ASSERT_EQ(kos_endpoint_create(&ep), 0);
        ASSERT_EQ(fake::publish_console(ep, KOS_TASK_NONE), 0);
        kos_cap_grant const wait[] = {{ep, KOS_CAP_WAIT}};
        kos_thread_params p = params(task());
        p.caps = wait;
        p.cap_count = 1;
        ASSERT_EQ(spawn(p), 0);
        ASSERT_EQ(kos_cap_narrow(ep, KOS_CAP_SIGNAL | KOS_CAP_TRANSFER | KOS_CAP_HANDOUT), 0);
        fake::set_console_receives(false);
        uint64_t const before = fake::now();
        EXPECT_EQ(kos_send(KOS_CAP_STDOUT, "x", 1u, soon()), -KOS_ETIMEDOUT);
        EXPECT_EQ(fake::now() - before, 1000000u);
        EXPECT_THROW(kos_send(KOS_CAP_STDOUT, "x", 1u, KOS_NEVER), fake::Panic);
        fake::set_console_receives(true);
        EXPECT_EQ(kos_send(KOS_CAP_STDOUT, "x", 1u, soon()), 1);
    }

    TEST_F(Fake, a_console_flush_is_one_drain_call_answering_the_drain_s_result)
    {
        kos_cap_t ep = KOS_CAP_NONE;
        ASSERT_EQ(kos_endpoint_create(&ep), 0);
        ASSERT_EQ(fake::publish_console(ep, KOS_TASK_NONE), 0);
        kos_cap_grant const wait[] = {{ep, KOS_CAP_WAIT}};
        kos_thread_params p = params(task());
        p.caps = wait;
        p.cap_count = 1;
        ASSERT_EQ(spawn(p), 0);
        ASSERT_EQ(kos_cap_narrow(ep, KOS_CAP_SIGNAL | KOS_CAP_TRANSFER | KOS_CAP_HANDOUT), 0);
        size_t const sends = fake::calls_of("kos_send").size();
        kos_monotonic_t const until = soon();
        EXPECT_EQ(kos_console_flush(until), 0);
        std::vector<fake::Call> calls = fake::calls_of("kos_call");
        ASSERT_EQ(calls.size(), 1u);
        EXPECT_EQ(calls[0].args, (std::vector<uint64_t>{KOS_CAP_STDOUT, sizeof(struct kos_uart_req),
                                                        static_cast<uint64_t>(until.ns)}));
        fake::set_console_drain(-KOS_EBUSY);
        EXPECT_EQ(kos_console_flush(soon()), -KOS_EBUSY) << "a drain whose bound expired read as drained";
        fake::set_console_drain(0);
        fake::set_console_receives(false);
        EXPECT_EQ(kos_console_flush(soon()), -KOS_ETIMEDOUT);
        EXPECT_EQ(fake::calls_of("kos_call").size(), 3u);
        EXPECT_EQ(fake::calls_of("kos_send").size(), sends);
    }

    TEST_F(Fake, a_console_flush_asks_a_console_with_no_place_again_until_its_deadline)
    {
        kos_cap_t ep = KOS_CAP_NONE;
        ASSERT_EQ(kos_endpoint_create(&ep), 0);
        ASSERT_EQ(fake::publish_console(ep, KOS_TASK_NONE), 0);
        kos_cap_grant const wait[] = {{ep, KOS_CAP_WAIT}};
        kos_thread_params p = params(task());
        p.caps = wait;
        p.cap_count = 1;
        ASSERT_EQ(spawn(p), 0);
        ASSERT_EQ(kos_cap_narrow(ep, KOS_CAP_SIGNAL | KOS_CAP_TRANSFER | KOS_CAP_HANDOUT), 0);
        kos_duration_t const second = kos_ms(1000);
        fake::set_console_full(3u);
        EXPECT_EQ(kos_console_flush(kos_after(kos_monotonic_now(), second)), 0);
        EXPECT_EQ(fake::calls_of("kos_call").size(), 4u);
        fake::set_console_full(UINT32_MAX);
        uint64_t const before = fake::now();
        EXPECT_EQ(kos_console_flush(kos_after(kos_monotonic_now(), second)), -KOS_ETIMEDOUT);
        EXPECT_GE(fake::now() - before, 1000000000u);
        EXPECT_LT(fake::now() - before, 1010000000u);
    }

    // The console's task ends first, so the endpoint answers as any other one does: a send waits
    // while a WAIT or HANDOUT holder remains, and is refused once neither does.
    TEST_F(Fake, an_endpoint_a_holder_can_still_serve_waits_until_its_next_receiver)
    {
        kos_cap_t ep = KOS_CAP_NONE;
        ASSERT_EQ(kos_endpoint_create(&ep), 0);
        kos_task_t const served = task();
        ASSERT_EQ(fake::publish_console(ep, served), 0);
        ASSERT_EQ(kos_task_slay(served), 0);
        // The creator's WAIT goes before any receiver is seated.
        ASSERT_EQ(kos_cap_narrow(ep, KOS_CAP_SIGNAL | KOS_CAP_TRANSFER | KOS_CAP_HANDOUT), 0);
        fake::set_console_receives(false);
        uint64_t const before = fake::now();
        EXPECT_EQ(kos_send(KOS_CAP_STDOUT, "x", 1u, KOS_POLL), -KOS_EAGAIN)
            << "a HANDOUT holder remains";
        EXPECT_EQ(fake::now(), before);
        kos_cap_grant const wait[] = {{ep, KOS_CAP_WAIT}};
        kos_thread_params p = params(task());
        p.caps = wait;
        p.cap_count = 1;
        ASSERT_EQ(spawn(p), 0);
        fake::set_console_receives(true);
        EXPECT_EQ(kos_send(KOS_CAP_STDOUT, "x", 1u, soon()), 1);

        // The receiver dies; the handout holder keeps the endpoint servable.
        fake::die("t");
        fake::set_console_receives(false);
        EXPECT_EQ(kos_send(KOS_CAP_STDOUT, "x", 1u, soon()), -KOS_ETIMEDOUT);
        EXPECT_EQ(fake::now() - before, 1000000u);
        EXPECT_THROW(kos_send(KOS_CAP_STDOUT, "x", 1u, KOS_NEVER), fake::Panic);

        // Nobody left to seat a receiver: dead for good.
        ASSERT_EQ(kos_cap_narrow(ep, KOS_CAP_SIGNAL | KOS_CAP_TRANSFER), 0);
        EXPECT_EQ(kos_send(KOS_CAP_STDOUT, "x", 1u, KOS_NEVER), -KOS_ECONNREFUSED);
    }

    // While the task it was published for lives, the console parks a send with no receiver,
    // its last WAIT gone included, and the task's end gives the kernel its console back.
    TEST_F(Fake, a_published_console_parks_a_send_until_its_task_ends)
    {
        kos_cap_t ep = KOS_CAP_NONE;
        ASSERT_EQ(kos_endpoint_create(&ep), 0);
        kos_task_t const served = task();
        ASSERT_EQ(fake::publish_console(ep, served), 0);
        ASSERT_EQ(kos_cap_narrow(ep, KOS_CAP_SIGNAL | KOS_CAP_TRANSFER | KOS_CAP_HANDOUT), 0);
        uint64_t const before = fake::now();
        EXPECT_EQ(kos_send(KOS_CAP_STDOUT, "x", 1u, KOS_POLL), -KOS_EAGAIN);
        EXPECT_EQ(fake::now(), before) << "a send of no deadline parked";
        EXPECT_THROW(kos_send(KOS_CAP_STDOUT, "x", 1u, KOS_NEVER), fake::Panic);
        EXPECT_EQ(fake::reclaims(), 0u) << "the last WAIT going reclaimed the console";
        ASSERT_EQ(kos_task_slay(served), 0);
        EXPECT_EQ(kos_send(KOS_CAP_STDOUT, "x", 1u, KOS_POLL), -KOS_EAGAIN)
            << "the task ended, and a HANDOUT holder remains";
        EXPECT_EQ(fake::reclaims(), 1u);
        ASSERT_EQ(kos_cap_narrow(ep, KOS_CAP_SIGNAL | KOS_CAP_TRANSFER), 0);
        EXPECT_EQ(kos_send(KOS_CAP_STDOUT, "x", 1u, KOS_NEVER), -KOS_ECONNREFUSED)
            << "nobody can serve it";
    }

    TEST_F(Fake, a_walk_that_never_stops_calling_fails_rather_than_hangs)
    {
        kos_cap_t note = KOS_CAP_NONE;
        ASSERT_EQ(kos_notify_create(&note), 0);
        ASSERT_EQ(kos_notify_bind(note), 0);
        std::string message;
        try
        {
            while (true)
            {
                uint32_t bits = 0;
                (void)kos_notify_wait(1u, soon(), &bits);
            }
        }
        catch (fake::Panic const& panic)
        {
            message = panic.message;
        }
        EXPECT_EQ(message, "fake: runaway");
    }
}
