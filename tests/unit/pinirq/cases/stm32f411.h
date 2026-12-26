// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// EXTI and the ports SYSCFG_EXTICR gives its lines (RM0383 Rev 4, 7.2.3 to 7.2.6, 10.3): IMR 00h, RTSR 08h,
// FTSR 0Ch, SWIER 10h and PR 14h. Figure 29 (10.2.2): an edge, or a bit written to SWIER, passes the
// gate of IMR on its way into PR, so a masked line latches nothing, and PR feeds the interrupt
// controller past no other gate. A 1 to PR clears its bit and the one of SWIER (10.3.5, 10.3.6).

#ifndef KICKOS_TESTS_UNIT_PINIRQ_CASES_STM32F411_H
#define KICKOS_TESTS_UNIT_PINIRQ_CASES_STM32F411_H

#include "../pin_case.h"

#include <map>

Pin const ONE = {0u * 16u + 5u, 5u, 23}; // PA5
Pin const TWO = {1u * 16u + 7u, 7u, 23}; // PB7
Pin const FAR = {7u * 16u + 1u, 1u, 7};  // PH1

namespace
{
    constexpr uintptr_t SYSCFG = 0x40013800u;
    constexpr uintptr_t EXTI = 0x40013C00u;
    constexpr uintptr_t APB2ENR = 0x40023844u;
    constexpr uint32_t OTHERS = (1u << 0) | (1u << 6) | (1u << 11);
    constexpr uint32_t OTHERS_PENDING = (1u << 0) | (1u << 11); // on no controller line of the three
    constexpr uintptr_t SWIER = EXTI + 0x10u;
    constexpr uintptr_t PR = EXTI + 0x14u;
    std::map<uintptr_t, uint32_t> g_regs;
    std::map<uint32_t, bool> g_level;

    uint32_t behind(int parent)
    {
        if (parent == 23)
        {
            return 0x3E0u;
        }
        if (parent == 40)
        {
            return 0xFC00u;
        }
        return 1u << (parent - 6);
    }
}

uint32_t kickos::pinreg::read(uintptr_t at)
{
    EXPECT_EQ(g_regs.count(at), 1u) << std::hex << at;
    return g_regs[at];
}

void kickos::pinreg::write(uintptr_t at, uint32_t value)
{
    ASSERT_EQ(g_regs.count(at), 1u) << std::hex << at;
    if (at == PR)
    {
        g_regs[PR] &= ~value;
        g_regs[SWIER] &= ~value;
        return;
    }
    if (at == SWIER)
    {
        g_regs[PR] |= value & ~g_regs[SWIER] & g_regs[EXTI];
    }
    if (at >= SYSCFG and at < SYSCFG + 0x400u)
    {
        EXPECT_NE(g_regs[APB2ENR] & (1u << 14), 0u) << "SYSCFG written with its clock off";
    }
    g_regs[at] = value;
}

void model_drive(Pin const& p, bool level)
{
    uint32_t const line = p.pin % 16u;
    uint32_t const port = (g_regs[SYSCFG + 8u + line / 4u * 4u] >> (line % 4u * 4u)) & 15u;
    bool const was = g_level[p.pin];
    g_level[p.pin] = level;
    if (port != p.pin / 16u or was == level)
    {
        return;
    }
    uintptr_t edge = EXTI + 0x0Cu;
    if (level)
    {
        edge = EXTI + 0x08u;
    }
    g_regs[PR] |= g_regs[edge] & g_regs[EXTI] & (1u << line);
}

bool model_line(int parent)
{
    return (g_regs[PR] & behind(parent)) != 0u;
}

void model_reset(uint32_t)
{
    g_level.clear();
    g_regs = {{EXTI, OTHERS}, {EXTI + 0x08u, OTHERS}, {EXTI + 0x0Cu, OTHERS}, {SWIER, 0u}, {PR, OTHERS_PENDING},
              {SYSCFG + 0x08u, 0x3333u}, {SYSCFG + 0x0Cu, 0x3333u}, {APB2ENR, 1u << 12}};
}

void model_untouched()
{
    EXPECT_EQ(g_regs[EXTI] & OTHERS, OTHERS);
    EXPECT_EQ(g_regs[EXTI + 0x08u] & OTHERS, OTHERS);
    EXPECT_EQ(g_regs[EXTI + 0x0Cu] & OTHERS, OTHERS);
    EXPECT_EQ(g_regs[PR] & OTHERS, OTHERS_PENDING) << "another line's flag was cleared";
    EXPECT_EQ(g_regs[SYSCFG + 0x08u] & 0xFF0Fu, 0x3303u);
    EXPECT_EQ(g_regs[SYSCFG + 0x0Cu] & 0x0F0Fu, 0x0303u);
    EXPECT_NE(g_regs[APB2ENR] & (1u << 12), 0u);
}

#endif
