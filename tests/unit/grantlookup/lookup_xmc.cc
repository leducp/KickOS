// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The lookups against xmc4800-relax.yaml with health taking two lines of USIC1: the uart program, which serves the console,
// the spi program, which watches and serves /dev/spi0, a sensor that uses /dev/spi0 at slots 0 and 1, the second its
// hold endpoint, before serving /svc/sensor at slot 2, and health watching spi0 then sensor through a 32-byte status block of
// its own.

#include "lookup_seam.h"

#include <kickos/sys.h>
#include <kickos/sys/errno.h>
#include <kickos/sys/init_status.h>

#include <gtest/gtest.h>

#include <stdint.h>

#include <vector>

namespace
{
    constexpr kos_cap_t CAP0 = KOS_SPAWN_DELEGATED_CAP0;
    // health's own two records, rounded as a region is.
    constexpr uint32_t STATUS_SIZE = 0x20u;
    constexpr uint32_t PAGE = 0x1000u;

    class Lookup : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            seam::reset();
        }
    };

    TEST_F(Lookup, a_used_endpoint_ahead_of_the_served_one_takes_the_first_slot)
    {
        EXPECT_EQ(seam::endpoint(seam::task("sensor"), "/dev/spi0").out, CAP0 + 0u);
        EXPECT_EQ(seam::hold(seam::task("sensor"), "/dev/spi0").out, CAP0 + 1u);
        EXPECT_EQ(seam::served(seam::task("sensor"), "/svc/sensor").out, CAP0 + 2u);
    }

    TEST_F(Lookup, a_served_path_connects_its_clients_alone)
    {
        EXPECT_EQ(seam::endpoint(seam::task("sensor"), "/dev/spi0").out, CAP0);
        EXPECT_EQ(seam::endpoint(seam::task("app"), "/dev/spi0").rc, -KOS_EACCES);
        EXPECT_EQ(seam::endpoint(seam::task("spi0"), "/dev/spi0").rc, -KOS_EACCES);
        EXPECT_EQ(seam::endpoint(seam::task("app"), "/dev/spi1").rc, -KOS_ENOENT);
        EXPECT_EQ(seam::hold(seam::task("app"), "/dev/spi0").rc, -KOS_EACCES);
        EXPECT_EQ(seam::served(seam::task("spi0"), "/dev/spi0").out, CAP0 + 2u) << "past its notification and its line";
        EXPECT_EQ(seam::hold(seam::task("spi0"), "/dev/spi0").out, CAP0 + 3u);
        EXPECT_EQ(seam::hold(seam::task("app"), "/svc/sensor").rc, -KOS_ENOENT) << "a server that is no bus";
    }

    TEST_F(Lookup, the_server_of_an_i2c_bus_finds_the_different_addresses_its_uses_name)
    {
        uint32_t count = 77u;
        uint16_t const* const addresses = seam::addresses(seam::task("sensor"), "/svc/sensor", &count).out;
        ASSERT_EQ(count, 3u);
        EXPECT_EQ(std::vector<uint16_t>(addresses, addresses + count), (std::vector<uint16_t>{0x68u, 0x268u, 0x1Eu}));
        for (char const* client : {"app", "health"})
        {
            count = 77u;
            auto const none = seam::addresses(seam::task(client), "/svc/sensor", &count);
            EXPECT_EQ(none.rc, -KOS_EACCES) << client;
            EXPECT_EQ(none.out, nullptr) << client;
            EXPECT_EQ(count, 0u);
        }
        auto const spi = seam::addresses(seam::task("spi0"), "/dev/spi0", &count);
        EXPECT_EQ(spi.rc, 0) << "an SPI bus";
        EXPECT_EQ(spi.out, nullptr);
        EXPECT_EQ(seam::addresses(nullptr, "/svc/sensor", &count).rc, -KOS_EACCES);
    }

    TEST_F(Lookup, a_driver_s_events_line_and_endpoint_are_found_in_the_order_it_is_given_them)
    {
        kos_self_t const* const driver = seam::task("console");
        auto const event = seam::event(driver, "/dev/uart0");
        EXPECT_EQ(event.rc, 0);
        EXPECT_EQ(event.out.notification, CAP0);
        EXPECT_EQ(event.out.bits, 1u << 0);
        EXPECT_EQ(seam::event(driver, "/raw/usic0/ch0").rc, -KOS_ENOENT) << "watched under its other name";
        EXPECT_EQ(seam::irq(driver, "irq").out.cap, CAP0 + 1u);
        EXPECT_EQ(seam::served(driver, "/svc/console").out, CAP0 + 2u);
        EXPECT_EQ(seam::served(driver, "/svc/sensor").rc, -KOS_EACCES);
        EXPECT_EQ(seam::irq(driver, "rx").rc, -KOS_ENOENT) << "no line of that name";
        EXPECT_TRUE(seam::asked.empty());
    }

    TEST_F(Lookup, the_first_line_held_of_a_device_is_the_lowest_whatever_order_names_it)
    {
        kos_self_t const* const health = seam::task("health");
        EXPECT_EQ(seam::held_line(health, "/raw/usic1/ch0"), 2u) << "a channel's lines are its module's";
        EXPECT_EQ(seam::held_line(health, "/raw/usic1"), 2u);
        EXPECT_EQ(seam::held_line(seam::task("spi0"), "/raw/usic0/ch1"), 1u);
        for (char const* other : {"/raw/usic0/ch0", "/raw/usic", "/raw/usic11/ch0", "/raw", ""})
        {
            EXPECT_EQ(seam::held_line(health, other), 0u) << other;
        }
        EXPECT_EQ(seam::held_line(health, nullptr), 0u);
        EXPECT_EQ(seam::held_line(nullptr, "/raw/usic1/ch0"), 0u);
    }

    TEST_F(Lookup, an_open_arms_a_watched_line_for_its_own_bit_alone)
    {
        kos_self_t const* const driver = seam::task("console");
        EXPECT_EQ(seam::lines_arm(driver, "/raw/usic0/ch0", {CAP0, 1u << 1}).rc, 0) << "another source's bit";
        EXPECT_TRUE(seam::acked.empty());
        EXPECT_EQ(seam::lines_arm(driver, "/raw/usic0/ch0", {CAP0, 1u << 0}).rc, 0);
        EXPECT_EQ(seam::acked, (std::vector<kos_cap_t>{CAP0 + 1u}));
        seam::ack_rc = -KOS_EINVAL;
        EXPECT_EQ(seam::lines_arm(driver, "/raw/usic0/ch0", {CAP0, 1u << 0}).rc, -KOS_EINVAL) << "the init attached it";
    }

    TEST_F(Lookup, an_open_given_no_event_takes_the_one_its_device_s_lines_raise)
    {
        // Watched as /dev/uart0: the event comes from the line, whatever name the watch writes.
        auto const armed = seam::lines_arm(seam::task("console"), "/raw/usic0/ch0", {});
        EXPECT_EQ(armed.rc, 0);
        EXPECT_EQ(armed.out.notification, CAP0);
        EXPECT_EQ(armed.out.bits, 1u << 0);
        EXPECT_EQ(seam::acked, (std::vector<kos_cap_t>{CAP0 + 1u}));
        seam::ack_rc = -KOS_EPERM;
        EXPECT_EQ(seam::lines_arm(seam::task("console"), "/raw/usic0/ch0", {}).rc, -KOS_EPERM);
    }

    TEST_F(Lookup, a_driver_s_window_answers_at_place_0)
    {
        constexpr uint32_t CHANNEL = 0x200u;
        constexpr uintptr_t BASE = 0x40030000u;
        seam::windows.assign(1u, seam::window(BASE, CHANNEL, KOS_WINDOW_DEVICE, 0));
        auto const regs = seam::device(seam::task("console"), "/raw/usic0/ch0");
        EXPECT_EQ(regs.out.address, reinterpret_cast<void*>(BASE));
        EXPECT_EQ(regs.out.size, CHANNEL);
        EXPECT_EQ(regs.out.place, 0u);
        EXPECT_EQ(seam::asked, (std::vector<uint32_t>{0u}));

        seam::windows.assign(1u, seam::window(0x40030000u, CHANNEL, KOS_WINDOW_MEMORY, 0));
        auto const other = seam::device(seam::task("console"), "/raw/usic0/ch0");
        EXPECT_EQ(other.rc, -KOS_EACCES);
        EXPECT_EQ(other.out.address, nullptr);
    }

    TEST_F(Lookup, the_status_read_follows_the_watch_order)
    {
        seam::StatusBlock block(PAGE);
        seam::windows = {seam::window(block.base(), STATUS_SIZE, KOS_WINDOW_MEMORY, KOS_WINDOW_RO)};
        kickos::init::status_write(block.record(seam::watched_at("health", "spi0")),
                                   kickos::init::StatusFields{2, 1, kickos::init::STATUS_ALIVE});
        kickos::init::status_write(block.record(seam::watched_at("health", "sensor")),
                                   kickos::init::StatusFields{3, 0, 0});

        struct kos_task_status st;
        ASSERT_EQ(seam::task_status(seam::task("health"), 0, &st), 0);
        EXPECT_STREQ(st.name, "spi0");
        EXPECT_TRUE(st.alive);
        EXPECT_EQ(st.deaths, 2u);
        EXPECT_EQ(st.restarts_left, 1u);
        ASSERT_EQ(seam::task_status(seam::task("health"), 1, &st), 0);
        EXPECT_STREQ(st.name, "sensor");
        EXPECT_FALSE(st.alive);
        EXPECT_FALSE(st.dependency_down);
        EXPECT_EQ(st.deaths, 3u);
        EXPECT_EQ(seam::task_status(seam::task("health"), 2, &st), -KOS_EINVAL);
    }
}
