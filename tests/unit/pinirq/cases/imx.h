// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The i.MX GPIO block: ICR1 0Ch and ICR2 10h, two bits a pin of the low level, the high level, the rise and
// the fall; IMR 14h; ISR 18h, which latches whatever IMR holds and which a 1 clears; EDGE_SEL 1Ch (IMXRT1060RM
// Rev. 3, 12.6.1; IMX8MPRM Rev. 3, 8.3.5.1).

#ifndef KICKOS_TESTS_UNIT_PINIRQ_CASES_IMX_H
#define KICKOS_TESTS_UNIT_PINIRQ_CASES_IMX_H

#include "../pin_case.h"

namespace
{
    constexpr uint32_t OTHERS = (1u << 0) | (1u << 31);
    struct Port
    {
        uint32_t reg[8];
        Detector pin[32];
    };
    Port g_port[PORTS];

    uint32_t trigger_of(Port const& port, uint32_t n)
    {
        constexpr uint32_t OF[4] = {KOS_PIN_TRIGGER_LOW, KOS_PIN_TRIGGER_HIGH, KOS_PIN_TRIGGER_RISE, KOS_PIN_TRIGGER_FALL};
        if ((port.reg[7] & (1u << n)) != 0u)
        {
            return KOS_PIN_TRIGGER_BOTH;
        }
        return OF[(port.reg[3u + n / 16u] >> (n % 16u * 2u)) & 3u];
    }

    uint32_t status(Port& port)
    {
        uint32_t bits = 0u;
        for (uint32_t n = 0u; n < 32u; n++)
        {
            port.pin[n].latched = port.pin[n].latched or port.pin[n].stands(trigger_of(port, n));
            if (port.pin[n].latched)
            {
                bits |= 1u << n;
            }
        }
        return bits;
    }
}

uint32_t kickos::pinreg::read(uintptr_t at)
{
    Port& port = g_port[(at - PORT1) / STRIDE];
    uint32_t const index = static_cast<uint32_t>((at - PORT1) % STRIDE) / 4u;
    EXPECT_TRUE(index >= 3u and index < 8u) << std::hex << at;
    if (index == 6u)
    {
        return status(port);
    }
    return port.reg[index];
}

void kickos::pinreg::write(uintptr_t at, uint32_t value)
{
    Port& port = g_port[(at - PORT1) / STRIDE];
    uint32_t const index = static_cast<uint32_t>((at - PORT1) % STRIDE) / 4u;
    ASSERT_TRUE(index >= 3u and index < 8u) << std::hex << at;
    (void)status(port); // a level latched under the old setting
    if (index == 6u)
    {
        for (uint32_t n = 0u; n < 32u; n++)
        {
            port.pin[n].latched = port.pin[n].latched and (value & (1u << n)) == 0u;
        }
        return;
    }
    port.reg[index] = value;
}

void model_drive(Pin const& p, bool level)
{
    Port& port = g_port[p.pin / 32u - 1u];
    (void)status(port);
    port.pin[p.pin % 32u].drive(level, trigger_of(port, p.pin % 32u));
}

bool model_line(int parent)
{
    uint32_t const half = static_cast<uint32_t>(parent - LINE1);
    Port& port = g_port[half / 2u];
    return ((status(port) & port.reg[5]) & (0xFFFFu << (half % 2u * 16u))) != 0u;
}

void model_reset(uint32_t)
{
    for (Port& port : g_port)
    {
        port = {};
        port.reg[3] = 2u;
        port.reg[4] = 2u << 30;
        port.reg[5] = OTHERS;
        port.reg[7] = OTHERS;
    }
}

void model_untouched()
{
    for (Port const& port : g_port)
    {
        EXPECT_EQ(port.reg[3] & 3u, 2u);
        EXPECT_EQ(port.reg[4] >> 30, 2u);
        EXPECT_EQ(port.reg[5] & OTHERS, OTHERS);
        EXPECT_EQ(port.reg[7] & OTHERS, OTHERS);
    }
}

#endif
