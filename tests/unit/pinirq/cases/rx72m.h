// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The ICU's external pin interrupts (R01UH0804EJ0120 Rev.1.20, 15.2.9, 15.7.4) and PmnPFS.ISEL. Vector 64 + n is
// IRQn's: its IR latches an edge whatever its enable (15.2.2), goes down as an edge is accepted (15.2.1), and
// follows the pin where IRQCRn detects the low level. PmnPFS is written while the pin's PMR bit is 0 (23.4.2 (1)).

#ifndef KICKOS_TESTS_UNIT_PINIRQ_CASES_RX72M_H
#define KICKOS_TESTS_UNIT_PINIRQ_CASES_RX72M_H

#include "../pin_case.h"

#include <kickos/arch/arch.h>

#include <map>

#define PIN_OWN_LINE 1

Pin const ONE = {7u, 15u, 79};           // P07
Pin const TWO = {1u * 8u + 0u, 0u, 64};  // P10
Pin const FAR = {13u * 8u + 5u, 5u, 69}; // PD5

namespace
{
    constexpr uintptr_t IRQCR0 = 0x00087500u;
    constexpr uintptr_t PFS = 0x0008C140u; // P00PFS, a byte a pin
    constexpr uintptr_t PWPR = 0x0008C11Fu;
    constexpr uintptr_t PMR = 0x0008C060u; // PORT0's, a byte a port and a bit a pin
    constexpr uint32_t PSEL = 0x0Au;
    std::map<uintptr_t, uint32_t> g_regs;
    Detector g_irq[16];
    bool g_enabled[16];
    std::map<uint32_t, bool> g_level; // of each pin, fed to an IRQn or not

    uint32_t trigger_of(uint32_t n)
    {
        constexpr uint32_t OF[4] = {KOS_PIN_TRIGGER_LOW, KOS_PIN_TRIGGER_FALL, KOS_PIN_TRIGGER_RISE, KOS_PIN_TRIGGER_BOTH};
        return OF[(g_regs[IRQCR0 + n] >> 2) & 3u];
    }

    bool request(uint32_t n)
    {
        return g_irq[n].latched or g_irq[n].stands(trigger_of(n));
    }
}

uint32_t kickos::pinreg::read8(uintptr_t at)
{
    return g_regs[at];
}

void kickos::pinreg::write8(uintptr_t at, uint32_t value)
{
    if (at == PWPR)
    {
        if ((g_regs[PWPR] & 0x80u) != 0u)
        {
            value &= 0x80u; // B0WI set: PFSWE takes no write
        }
        g_regs[PWPR] = value;
        return;
    }
    if (at >= PMR and at < PMR + 0x18u)
    {
        g_regs[at] = value;
        return;
    }
    if (at >= PFS)
    {
        uint32_t const pin = static_cast<uint32_t>(at - PFS);
        EXPECT_EQ(g_regs[PMR + pin / 8u] & (1u << (pin % 8u)), 0u) << "PmnPFS written while its pin is a peripheral's";
        EXPECT_EQ(g_regs[PWPR], 0x40u) << "PmnPFS written while protected is not written";
        if (g_regs[PWPR] != 0x40u)
        {
            return;
        }
    }
    else
    {
        ASSERT_LT(at - IRQCR0, 16u) << std::hex << at;
        EXPECT_FALSE(g_enabled[at - IRQCR0]) << "IRQCR written with the interrupt enabled";
        EXPECT_EQ(value & ~0xCu, 0u);
    }
    g_regs[at] = value;
    for (Pin const& p : {ONE, TWO, FAR})
    {
        if (at == PFS + p.pin and (value & 0x40u) != 0u)
        {
            g_irq[p.channel].drive(g_level[p.pin], trigger_of(p.channel));
        }
    }
}

extern "C"
{
    void arch_irq_mask(int line)
    {
        g_enabled[line - 64] = false;
    }

    void arch_irq_unmask(int line)
    {
        g_enabled[line - 64] = true;
    }

    void arch_irq_clear_pending(int line)
    {
        g_irq[line - 64].latched = false;
    }
}

void model_drive(Pin const& p, bool level)
{
    g_level[p.pin] = level;
    if ((g_regs[PFS + p.pin] & 0x40u) != 0u)
    {
        g_irq[p.channel].drive(level, trigger_of(p.channel));
    }
}

bool model_line(int parent)
{
    uint32_t const n = static_cast<uint32_t>(parent - 64);
    if (not g_enabled[n] or not request(n))
    {
        return false;
    }
    g_irq[n].latched = false; // accepted
    return true;
}

void model_reset(uint32_t)
{
    g_regs.clear();
    g_level.clear();
    g_regs[PWPR] = 0x80u;
    for (Pin const& p : {ONE, TWO, FAR})
    {
        g_regs[PFS + p.pin] = PSEL;
        g_regs[PMR + p.pin / 8u] = 0xFFu; // every pin a peripheral's, which hears its IRQn beside it (Table 23.47)
        arch_pin_irq_close(p.channel, KOS_PIN_TRIGGER_NONE);
        g_irq[p.channel] = {};
    }
}

void model_untouched()
{
    EXPECT_EQ(g_regs[PWPR], 0x80u) << "PmnPFS is left unprotected";
    for (Pin const& p : {ONE, TWO, FAR})
    {
        EXPECT_EQ(g_regs[PFS + p.pin] & ~0x40u, PSEL);
        EXPECT_EQ(g_regs[PMR + p.pin / 8u], 0xFFu) << "a pin was left off its peripheral";
    }
}

#endif
