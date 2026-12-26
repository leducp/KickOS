// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The event request units (Reference Manual V1.3, 4.5, 4.10.2): EXISEL 00h, EXICONx 10h on and EXOCONx 20h on, of
// ERU0 at 5000 4800h and of ERU1 at 4004 4000h, whose clock gate opens by CGATCLR0 bit 16 (p.11-177) and which
// leaves its reset by PRCLR0 bit 16. An edge is a pulse on the line of the output it is sent to (4.5.2, 4.5.4),
// and the interrupt controller latches it, masked or not (2.8.4.1, 2.8.4.2).

#ifndef KICKOS_TESTS_UNIT_PINIRQ_CASES_XMC4800_H
#define KICKOS_TESTS_UNIT_PINIRQ_CASES_XMC4800_H

#include "../pin_case.h"

#include <kickos/arch/arch.h>

#include <map>

#define PIN_OWN_LINE 1

Pin const ONE = {1u * 16u + 4u, 2u, 3}; // P1.4, ERU0.2B0
Pin const TWO = {0u * 16u + 8u + 3u, 3u, 4}; // P0.11, ERU0.3A2
Pin const FAR = {2u * 16u + 7u, 5u, 6}; // P2.7, ERU1.1B0

namespace
{
    constexpr uintptr_t ERU[2] = {0x50004800u, 0x40044000u};
    constexpr uintptr_t PRCLR0 = 0x50004414u;
    constexpr uintptr_t CGATCLR0 = 0x50004648u;
    std::map<uintptr_t, uint32_t> g_regs;
    std::map<uint32_t, bool> g_level;
    bool g_pending[8];
    bool g_enabled[8];
    bool g_eru1_reset = true;
    bool g_eru1_gated = true;

    struct Input
    {
        uint32_t pin;
        uint32_t unit;
        uint32_t channel;
        uint32_t side; // 0 the A input, 1 the B
        uint32_t index;
    };
    constexpr Input INPUTS[] = {{20u, 0u, 2u, 1u, 0u}, {11u, 0u, 3u, 0u, 2u}, {39u, 1u, 1u, 1u, 0u}};
}

uint32_t kickos::pinreg::read(uintptr_t at)
{
    EXPECT_TRUE(at == ERU[0] or at == ERU[1]) << std::hex << at;
    return g_regs[at];
}

void kickos::pinreg::write(uintptr_t at, uint32_t value)
{
    if (at == CGATCLR0)
    {
        EXPECT_EQ(value, 1u << 16);
        g_eru1_gated = false;
        return;
    }
    if (at == PRCLR0)
    {
        EXPECT_FALSE(g_eru1_gated) << "ERU1 leaves its reset with no clock";
        EXPECT_EQ(value, 1u << 16);
        g_eru1_reset = false;
        return;
    }
    uint32_t unit = 0u;
    if (at - ERU[1] < 0x30u)
    {
        unit = 1u;
        EXPECT_FALSE(g_eru1_reset) << "ERU1 written in its reset";
        EXPECT_FALSE(g_eru1_gated) << "ERU1 written with its clock gated";
    }
    ASSERT_LT(at - ERU[unit], 0x30u) << std::hex << at;
    g_regs[at] = value;
}

extern "C"
{
    void arch_irq_mask(int line)
    {
        g_enabled[line - 1] = false;
    }

    void arch_irq_unmask(int line)
    {
        g_enabled[line - 1] = true;
    }

    void arch_irq_clear_pending(int line)
    {
        g_pending[line - 1] = false;
    }
}

void model_drive(Pin const& p, bool level)
{
    bool const was = g_level[p.pin];
    g_level[p.pin] = level;
    for (Input const& in : INPUTS)
    {
        uint32_t const control = g_regs[ERU[in.unit] + 0x10u + in.channel * 4u];
        uint32_t const chosen = (g_regs[ERU[in.unit]] >> (in.channel * 4u + in.side * 2u)) & 3u;
        uint32_t edge = 1u << 3;
        if (level)
        {
            edge = 1u << 2;
        }
        if (in.pin != p.pin or was == level or chosen != in.index or ((control >> 8) & 3u) != in.side
            or (control & 1u) == 0u or (control & edge) == 0u)
        {
            continue;
        }
        uint32_t const out = (control >> 4) & 7u;
        if (((g_regs[ERU[in.unit] + 0x20u + out * 4u] >> 4) & 3u) == 1u)
        {
            g_pending[in.unit * 4u + out] = true;
        }
    }
}

bool model_line(int parent)
{
    bool const taken = g_enabled[parent - 1] and g_pending[parent - 1];
    if (taken)
    {
        g_pending[parent - 1] = false;
    }
    return taken;
}

void model_reset(uint32_t)
{
    g_regs.clear();
    g_level.clear();
    g_eru1_reset = true;
    g_eru1_gated = true;
    g_regs[ERU[0]] = 0x33u; // the inputs of channels 0 and 1, somebody else's
    for (Pin const& p : {ONE, TWO, FAR})
    {
        arch_pin_irq_close(p.channel, KOS_PIN_TRIGGER_NONE);
        g_pending[p.parent - 1] = false;
    }
}

void model_untouched()
{
    EXPECT_EQ(g_regs[ERU[0]] & 0xFFu, 0x33u);
}

#endif
