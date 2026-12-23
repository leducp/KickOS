// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What arch_periph_reg_write asks of the XMC4800 before its store: whether the USIC module of the
// channel has its clock running and its reset released, by the SCU status registers (RM V1.3
// 11.10.4 and 11.10.5). The addresses and bits here are the manual's, not the header's.

#include "arch/arm/chip/xmc4800/usic.h"

#include "regfile.h"

#include <gtest/gtest.h>

#include <stdint.h>

namespace
{
    namespace rf = kickos::testfix::regfile;
    namespace usic = kickos::xmc::usic;

    constexpr uint32_t ALL = 0xFFFFFFFFu;

    struct Row
    {
        uintptr_t channel;
        uintptr_t prstat;
        uintptr_t cgatstat;
        uint32_t bit;
    };

    constexpr Row ROWS[] = {
        {0x40030000u, 0x5000440Cu, 0x50004640u, 1u << 11},
        {0x40030200u, 0x5000440Cu, 0x50004640u, 1u << 11},
        {0x48020000u, 0x50004418u, 0x5000464Cu, 1u << 7},
        {0x48020200u, 0x50004418u, 0x5000464Cu, 1u << 7},
        {0x48024000u, 0x50004418u, 0x5000464Cu, 1u << 8},
        {0x48024200u, 0x50004418u, 0x5000464Cu, 1u << 8},
    };

    bool running(Row const& row, uint32_t prstat, uint32_t cgatstat)
    {
        rf::reset();
        rf::seed(row.prstat, prstat);
        rf::seed(row.cgatstat, cgatstat);
        return usic::module_running(usic::module_of(row.channel));
    }

    TEST(UsicModuleXmc4800, runs_only_with_its_reset_released_and_its_clock_on)
    {
        for (Row const& row : ROWS)
        {
            EXPECT_TRUE(running(row, 0u, 0u)) << std::hex << row.channel;
            EXPECT_FALSE(running(row, row.bit, 0u)) << std::hex << row.channel;
            EXPECT_FALSE(running(row, 0u, row.bit)) << std::hex << row.channel;
            EXPECT_FALSE(running(row, row.bit, row.bit)) << std::hex << row.channel;
        }
    }

    TEST(UsicModuleXmc4800, another_module_s_reset_and_gate_do_not_count)
    {
        for (Row const& row : ROWS)
        {
            EXPECT_TRUE(running(row, ALL & ~row.bit, ALL & ~row.bit)) << std::hex << row.channel;
        }
    }

    // PRSTAT0, PRSTAT1 and CGATSTATn as the manual resets them: every USIC is in reset, none gated.
    TEST(UsicModuleXmc4800, no_module_runs_out_of_a_system_reset)
    {
        for (Row const& row : ROWS)
        {
            uint32_t prstat = 0x00010F9Fu;
            if (row.prstat == 0x50004418u)
            {
                prstat = 0x000001F9u;
            }
            EXPECT_FALSE(running(row, prstat, 0u)) << std::hex << row.channel;
        }
    }
}
