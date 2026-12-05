// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The v7-M reporter reads the frame unless the CFSR names an aborted stacking or unstacking,
// on whatever stack it sits. A chip-latched address labels only a bus fault the core holds no
// address for. A fault from Non-secure state is told by EXC_RETURN alone. A fault that preempted
// a handler is the thread's only as an imprecise BusFault over an entry still at its barrier.

#include KICKOS_V7M_FAULT_FRAME_H
#include KICKOS_ARM_EXC_RETURN_H
#include KICKOS_V7M_ENTRY_FAULT_H

#include <gtest/gtest.h>

namespace
{
    constexpr uint32_t MUNSTKERR = 1u << 3;
    constexpr uint32_t MSTKERR = 1u << 4;
    constexpr uint32_t MLSPERR = 1u << 5;
    constexpr uint32_t UNSTKERR = 1u << 11;
    constexpr uint32_t STKERR = 1u << 12;
    constexpr uint32_t LSPERR = 1u << 13;

    TEST(V7mFaultFrame, AStackingOrUnstackingAbortLeavesTheFrameUnread)
    {
        for (uint32_t bit : {MUNSTKERR, MSTKERR, UNSTKERR, STKERR})
        {
            EXPECT_FALSE(armv7m_fault_frame_readable(bit)) << bit;
            EXPECT_FALSE(armv7m_fault_frame_readable(bit | (1u << 1) | (1u << 16))) << bit;
        }
    }

    TEST(V7mFaultFrame, EveryOtherFaultReadsTheFrame)
    {
        EXPECT_TRUE(armv7m_fault_frame_readable(0u));
        EXPECT_TRUE(armv7m_fault_frame_readable(MLSPERR | LSPERR));
        uint32_t const others = ~(MUNSTKERR | MSTKERR | UNSTKERR | STKERR);
        for (uint32_t bit = 1u; bit != 0u; bit <<= 1)
        {
            if ((bit & others) != 0u)
            {
                EXPECT_TRUE(armv7m_fault_frame_readable(bit)) << bit;
            }
        }
    }

    constexpr uint32_t STKOF = 1u << 20;

    TEST(V7mFaultFrame, AStkofFrameAtTheLimitWasNeverStacked)
    {
        EXPECT_TRUE(armv7m_stkof_frame_clamped(STKOF, 0x38028068u, 0x38028068u));
        EXPECT_TRUE(armv7m_stkof_frame_clamped(STKOF | (1u << 1), 0x38028068u, 0x38028068u));
    }

    TEST(V7mFaultFrame, AStkofFrameAboveTheLimitOrAnotherFaultAtItIsStacked)
    {
        EXPECT_FALSE(armv7m_stkof_frame_clamped(STKOF, 0x38028070u, 0x38028068u));
        EXPECT_FALSE(armv7m_stkof_frame_clamped(STKOF, 0x38028060u, 0x38028068u));
        EXPECT_FALSE(armv7m_stkof_frame_clamped(0u, 0x38028068u, 0x38028068u));
        EXPECT_FALSE(armv7m_stkof_frame_clamped(MSTKERR, 0x38028068u, 0x38028068u));
    }

    constexpr uint32_t IACCVIOL = 1u << 0;
    constexpr uint32_t IBUSERR = 1u << 8;
    constexpr uint32_t PRECISERR = 1u << 9;
    constexpr uint32_t IMPRECISERR = 1u << 10;
    constexpr uint32_t BFARVALID = 1u << 15;
    constexpr uint32_t UNDEFINSTR = 1u << 16;
    constexpr uint32_t UNALIGNED = 1u << 24;
    constexpr uint32_t DIVBYZERO = 1u << 25;

    TEST(V7mFaultFrame, AChipAddressExplainsABusFaultWithNoCoreAddress)
    {
        EXPECT_TRUE(armv7m_chip_addr_explains(IMPRECISERR));
        EXPECT_TRUE(armv7m_chip_addr_explains(PRECISERR));
        EXPECT_FALSE(armv7m_chip_addr_explains(PRECISERR | BFARVALID));
        EXPECT_FALSE(armv7m_chip_addr_explains(IBUSERR));
        EXPECT_FALSE(armv7m_chip_addr_explains(0u));
    }

    TEST(V7mFaultFrame, AUsageOrMemManageFaultNeverTakesAChipAddress)
    {
        for (uint32_t usage : {UNDEFINSTR, UNALIGNED, DIVBYZERO})
        {
            EXPECT_FALSE(armv7m_chip_addr_explains(usage)) << usage;
            EXPECT_FALSE(armv7m_chip_addr_explains(usage | IMPRECISERR)) << usage;
        }
        EXPECT_FALSE(armv7m_chip_addr_explains(IACCVIOL | IMPRECISERR));
    }

    // Only a Secure handler entered from Non-secure state: S clear, ES set.
    TEST(V7mFaultFrame, OnlyASecureEntryFromNonSecureStateReadsAsNonSecure)
    {
        EXPECT_TRUE(kickos_arm_exc_return_from_nonsecure(0xFFFFFFBDu));
        EXPECT_TRUE(kickos_arm_exc_return_from_nonsecure(0xFFFFFFB9u));
        EXPECT_FALSE(kickos_arm_exc_return_from_nonsecure(0xFFFFFFFDu));
        EXPECT_FALSE(kickos_arm_exc_return_from_nonsecure(0xFFFFFFF1u));
        EXPECT_FALSE(kickos_arm_exc_return_from_nonsecure(0xFFFFFFBCu));
    }
    constexpr uint32_t ENTRY = 0x00002101u; // a vector word: Thumb bit set
    constexpr uint32_t AT = 0x00002100u;
    constexpr uint32_t THREAD_PSP = 0xFFFFFFFDu;
    constexpr uint32_t THREAD_PSP_FP = 0xFFFFFFEDu;
    constexpr uint32_t NPRIV = 1u;
    constexpr uint32_t FORCED = 1u << 30;

    bool entry_fault(uint32_t cfsr, uint32_t hfsr, uint32_t control, uint32_t ipsr, uint32_t pc,
                     uint32_t lr, uint32_t code)
    {
        return armv7m_entry_fault_is_threads(cfsr, hfsr, control, ipsr, pc, lr, ENTRY, code);
    }

    TEST(V7mFaultFrame, AnImpreciseFaultOverAnEntryBarrierIsTheThreads)
    {
        for (uint32_t ipsr : {11u, 14u, 15u, 16u, 255u})
        {
            for (uint32_t pc : {AT, AT + 4u})
            {
                for (uint32_t lr : {THREAD_PSP, THREAD_PSP_FP})
                {
                    EXPECT_TRUE(entry_fault(IMPRECISERR, 0u, NPRIV, ipsr, pc, lr,
                                            ARMV7M_ENTRY_BARRIER))
                        << ipsr << " " << pc << " " << lr;
                }
            }
        }
        EXPECT_TRUE(entry_fault(IMPRECISERR, 0u, NPRIV | 2u, 14u, AT, THREAD_PSP,
                                ARMV7M_ENTRY_BARRIER));
    }

    TEST(V7mFaultFrame, AnEntryFaultWithAnyOtherStatusIsNotTheThreads)
    {
        for (uint32_t cfsr : {0u, PRECISERR, PRECISERR | BFARVALID, IMPRECISERR | BFARVALID,
                              IMPRECISERR | UNDEFINSTR, IMPRECISERR | IACCVIOL,
                              IMPRECISERR | STKERR, IMPRECISERR | LSPERR, IBUSERR})
        {
            EXPECT_FALSE(entry_fault(cfsr, 0u, NPRIV, 11u, AT, THREAD_PSP, ARMV7M_ENTRY_BARRIER))
                << cfsr;
        }
        EXPECT_FALSE(
            entry_fault(IMPRECISERR, FORCED, NPRIV, 11u, AT, THREAD_PSP, ARMV7M_ENTRY_BARRIER));
    }

    TEST(V7mFaultFrame, AnEntryTakenFromPrivilegedCodeOrAHandlerIsNotTheThreads)
    {
        EXPECT_FALSE(entry_fault(IMPRECISERR, 0u, 0u, 11u, AT, THREAD_PSP, ARMV7M_ENTRY_BARRIER));
        EXPECT_FALSE(entry_fault(IMPRECISERR, 0u, 2u, 11u, AT, THREAD_PSP, ARMV7M_ENTRY_BARRIER));
        for (uint32_t lr : {0xFFFFFFF1u, 0xFFFFFFE1u, 0xFFFFFFF9u, 0xFFFFFFE9u, 0xFFFFFFBDu,
                            0x0000000Du, 0x0800210Du})
        {
            EXPECT_FALSE(entry_fault(IMPRECISERR, 0u, NPRIV, 11u, AT, lr, ARMV7M_ENTRY_BARRIER))
                << lr;
        }
    }

    TEST(V7mFaultFrame, AFaultPastTheBarrierOrOverAFaultVectorIsNotTheThreads)
    {
        for (uint32_t pc : {AT - 4u, AT + 2u, AT + 6u, AT + 8u, 0u})
        {
            EXPECT_FALSE(
                entry_fault(IMPRECISERR, 0u, NPRIV, 11u, pc, THREAD_PSP, ARMV7M_ENTRY_BARRIER))
                << pc;
        }
        for (uint32_t ipsr = 0u; ipsr < 11u; ipsr++)
        {
            EXPECT_FALSE(
                entry_fault(IMPRECISERR, 0u, NPRIV, ipsr, AT, THREAD_PSP, ARMV7M_ENTRY_BARRIER))
                << ipsr;
        }
    }

    // ISB SY, DMB SY, and the DSB's halfwords swapped: only the barrier itself opens the window.
    TEST(V7mFaultFrame, AnEntryThatDoesNotStartWithTheBarrierIsNotTheThreads)
    {
        for (uint32_t code : {0x8F6FF3BFu, 0x8F5FF3BFu, 0xF3BF8F4Fu, 0xB500BF00u, 0u})
        {
            EXPECT_FALSE(entry_fault(IMPRECISERR, 0u, NPRIV, 11u, AT, THREAD_PSP, code)) << code;
        }
    }
}
