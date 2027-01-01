// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The lookups against qemu-x86_64.yaml with the sensor also granted the HPET: it holds the
// HPET window at place 0, the CMOS port range at place 1 and the history at place 2.

#include "lookup_seam.h"

#include <kickos/sys.h>
#include <kickos/sys/rights.h>

#include <gtest/gtest.h>

namespace
{
    constexpr uint32_t PAGE = 0x1000u;
    constexpr uintptr_t HPET_MAPPED = 0x7000000u;
    constexpr uintptr_t CMOS_FIRST_PORT = 0x70u;
    constexpr uint32_t CMOS_PORTS = 2u;

    alignas(4096) unsigned char g_history[PAGE];

    void expect_no_window(seam::Found<struct kos_window> const& w, int rc)
    {
        EXPECT_EQ(w.rc, rc);
        EXPECT_EQ(w.out.address, nullptr);
        EXPECT_EQ(w.out.size, 0u);
        EXPECT_EQ(w.out.place, 0u);
        EXPECT_EQ(w.out.kind, 0u);
        EXPECT_EQ(w.out.flags, 0u);
    }

    class Lookup : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            seam::reset();
            seam::windows = {seam::window(HPET_MAPPED, PAGE, KOS_WINDOW_DEVICE, 0),
                             seam::window(CMOS_FIRST_PORT, CMOS_PORTS, KOS_WINDOW_PORTS, 0),
                             seam::window(reinterpret_cast<uintptr_t>(g_history), PAGE, KOS_WINDOW_MEMORY, 0)};
        }
    };

    TEST_F(Lookup, a_port_range_answers_its_first_port_and_count)
    {
        auto const cmos = seam::ports(seam::task("sensor"), "/raw/cmos_rtc");
        EXPECT_EQ(reinterpret_cast<uintptr_t>(cmos.out.address), CMOS_FIRST_PORT);
        EXPECT_EQ(cmos.out.size, CMOS_PORTS);
        EXPECT_EQ(cmos.out.place, 1u);
        EXPECT_EQ(seam::asked, std::vector<uint32_t>{1u});
    }

    // A task whose standard output is a path is a client of it: its server tells it, by its badge there.
    TEST_F(Lookup, a_server_finds_the_task_that_prints_to_it_and_watches_it)
    {
        uint32_t badge = ~0u;
        EXPECT_EQ(seam::watcher(seam::task("sensor"), 0u, &badge).rc, 0);
        EXPECT_EQ(badge, (1u << KOS_BADGE_SELECT_BITS) | KOS_RIGHT_WRITE);
        EXPECT_EQ(seam::event(seam::task("app"), "/svc/sensor").out.bits, 1u);
    }

    TEST_F(Lookup, each_window_kind_is_asked_at_its_own_place)
    {
        kos_self_t const* const sensor = seam::task("sensor");
        EXPECT_EQ(reinterpret_cast<uintptr_t>(seam::device(sensor, "/raw/hpet").out.address), HPET_MAPPED);
        EXPECT_EQ(seam::memory(sensor, "/shm/history").out.address, g_history);
        EXPECT_EQ(seam::device(sensor, "/raw/hpet").out.place, 0u);
        EXPECT_EQ(seam::memory(sensor, "/shm/history").out.place, 2u);
        EXPECT_EQ(seam::asked, (std::vector<uint32_t>{0u, 2u, 0u, 2u}));
    }

    TEST_F(Lookup, a_port_range_and_a_device_window_are_not_each_other)
    {
        kos_self_t const* const sensor = seam::task("sensor");
        expect_no_window(seam::device(sensor, "/raw/cmos_rtc"), -KOS_ENOENT);
        expect_no_window(seam::ports(sensor, "/raw/hpet"), -KOS_ENOENT);
        expect_no_window(seam::memory(sensor, "/raw/cmos_rtc"), -KOS_ENOENT);
    }

    TEST_F(Lookup, a_port_window_of_another_kind_or_count_answers_invalid)
    {
        seam::windows[1].kind = KOS_WINDOW_DEVICE;
        expect_no_window(seam::ports(seam::task("sensor"), "/raw/cmos_rtc"), -KOS_EACCES);
        seam::windows[1].kind = KOS_WINDOW_PORTS;
        seam::windows[1].size = CMOS_PORTS + 1u;
        expect_no_window(seam::ports(seam::task("sensor"), "/raw/cmos_rtc"), -KOS_EACCES);
    }
}
