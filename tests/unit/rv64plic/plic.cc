// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The QEMU RV64 `virt` chip's PLIC glue (arch/riscv/chip/virt_rv64/plic.h), the line functions
// its arch_rv_hw_* hooks forward to included, over a model of the controller as the RISC-V PLIC
// Specification 1.0.0 states it: a gateway forwards one request and then none until its source
// is completed, and forwards again a level source still asserted at its completion (1.2); a
// claim takes the best pending source the context has enabled, whatever the threshold (chapter
// 8); a completion for a source the context has disabled is ignored and one for a source nobody
// claimed is not refused (chapter 9). The model refuses an access outside the registers the
// part has.

#include "arch/riscv/chip/virt_rv64/plic.h"

#include <gtest/gtest.h>

#include <stdint.h>

namespace
{
    namespace plic = kickos::virt_rv64::plic;

    constexpr uintptr_t BASE = 0x0C000000u;
    constexpr uint32_t SOURCES = 95u;
    constexpr uint32_t WORDS = SOURCES / 32u + 1u;
    constexpr uint32_t CONTEXTS = 8u;
    constexpr uint32_t LINES = 12u;
    constexpr uint32_t CTX = 3u;
    constexpr uint32_t PEER = 1u;
    constexpr uint32_t UART = 10u;
    constexpr uint32_t STRAY = 40u;

    struct Model
    {
        uint32_t priority[SOURCES + 1u] = {};
        uint32_t enable[CONTEXTS][WORDS] = {};
        uint32_t threshold[CONTEXTS] = {};
        bool level[SOURCES + 1u] = {};
        bool pending[SOURCES + 1u] = {};
        // The gateway forwarded a request and has seen no completion since.
        bool waiting[SOURCES + 1u] = {};
        uint32_t writes = 0;
        uint32_t reads = 0;

        // Claimed and not completed: the gateway forwards nothing.
        bool claimed(uint32_t source) const
        {
            return waiting[source] and not pending[source];
        }

        bool enabled(uint32_t context, uint32_t source) const
        {
            return (enable[context][source / 32u] & (1u << (source % 32u))) != 0u;
        }

        void settle()
        {
            for (uint32_t s = 1; s <= SOURCES; s++)
            {
                if (level[s] and not waiting[s])
                {
                    pending[s] = true;
                    waiting[s] = true;
                }
            }
        }

        void assert_line(uint32_t source, bool high)
        {
            level[source] = high;
            settle();
        }

        uint32_t best(uint32_t context, uint32_t above) const
        {
            uint32_t found = 0;
            for (uint32_t s = 1; s <= SOURCES; s++)
            {
                if (pending[s] and enabled(context, s) and priority[s] > above
                    and (found == 0u or priority[s] > priority[found]))
                {
                    found = s;
                }
            }
            return found;
        }

        // The context's external interrupt pending bit.
        bool eip(uint32_t context) const
        {
            return best(context, threshold[context]) != 0u;
        }
    };

    Model g_plic;
    uint32_t g_owed = 0;

    class Plic : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            g_plic = Model{};
            plic::init(BASE, CTX, LINES, SOURCES);
            g_plic.writes = 0;
            g_plic.reads = 0;
            g_owed = 0;
        }
    };
}

uint32_t mmio_read(uintptr_t addr, uint32_t width)
{
    EXPECT_EQ(width, 4u);
    uintptr_t const at = addr - BASE;
    g_plic.reads++;
    if (at >= plic::CONTEXT)
    {
        uint32_t const context = static_cast<uint32_t>((at - plic::CONTEXT) / plic::CONTEXT_STRIDE);
        uintptr_t const reg = (at - plic::CONTEXT) % plic::CONTEXT_STRIDE;
        EXPECT_LT(context, CONTEXTS);
        if (reg == plic::THRESHOLD)
        {
            return g_plic.threshold[context];
        }
        EXPECT_EQ(reg, plic::CLAIM);
        // A claim is not held to the threshold (chapter 8).
        uint32_t const source = g_plic.best(context, 0u);
        g_plic.pending[source] = false;
        return source;
    }
    if (at >= plic::ENABLE)
    {
        uint32_t const context = static_cast<uint32_t>((at - plic::ENABLE) / plic::ENABLE_STRIDE);
        uint32_t const word =
            static_cast<uint32_t>(((at - plic::ENABLE) % plic::ENABLE_STRIDE) / 4u);
        EXPECT_LT(context, CONTEXTS);
        EXPECT_LT(word, WORDS) << "an enable word the part does not have";
        return g_plic.enable[context][word];
    }
    ADD_FAILURE() << "a read at offset " << at;
    return 0u;
}

void mmio_write(uintptr_t addr, uint32_t width, uint32_t value)
{
    EXPECT_EQ(width, 4u);
    uintptr_t const at = addr - BASE;
    g_plic.writes++;
    if (at >= plic::CONTEXT)
    {
        uint32_t const context = static_cast<uint32_t>((at - plic::CONTEXT) / plic::CONTEXT_STRIDE);
        uintptr_t const reg = (at - plic::CONTEXT) % plic::CONTEXT_STRIDE;
        ASSERT_LT(context, CONTEXTS);
        if (reg == plic::THRESHOLD)
        {
            g_plic.threshold[context] = value;
            return;
        }
        ASSERT_EQ(reg, plic::CLAIM);
        if (value >= 1u and value <= SOURCES and g_plic.enabled(context, value))
        {
            g_plic.waiting[value] = false;
            g_plic.settle();
        }
        return;
    }
    if (at >= plic::ENABLE)
    {
        uint32_t const context = static_cast<uint32_t>((at - plic::ENABLE) / plic::ENABLE_STRIDE);
        uint32_t const word =
            static_cast<uint32_t>(((at - plic::ENABLE) % plic::ENABLE_STRIDE) / 4u);
        ASSERT_LT(context, CONTEXTS);
        ASSERT_LT(word, WORDS) << "an enable word the part does not have";
        g_plic.enable[context][word] = value;
        return;
    }
    uint32_t const source = static_cast<uint32_t>(at / 4u);
    ASSERT_GE(source, 1u) << "source 0 does not exist";
    ASSERT_LE(source, SOURCES) << "a priority the part does not have";
    g_plic.priority[source] = value;
}

namespace
{
    // The interrupt as the kernel runs it: the take, then the generic ISR's mask.
    int interrupt()
    {
        int const line = plic::line_take(BASE, CTX, LINES, &g_owed);
        if (line != 0)
        {
            plic::line_mask(BASE, CTX, LINES, line);
        }
        return line;
    }

    // The kernel's rearm of a level line: the discard, then the unmask.
    void rearm_level(int line)
    {
        plic::line_clear_pending(BASE, CTX, LINES, &g_owed, line);
        plic::line_unmask(BASE, CTX, LINES, &g_owed, line);
    }

    constexpr int UART_LINE = static_cast<int>(UART);
    constexpr int OTHER_LINE = 3;

    TEST_F(Plic, a_take_completes_nothing)
    {
        plic::line_unmask(BASE, CTX, LINES, &g_owed, UART_LINE);
        g_plic.assert_line(UART, true);
        g_plic.writes = 0;
        EXPECT_EQ(plic::line_take(BASE, CTX, LINES, &g_owed), UART_LINE);
        EXPECT_EQ(g_plic.writes, 0u);
        EXPECT_TRUE(g_plic.claimed(UART));
        EXPECT_EQ(g_owed, 1u << UART);
        EXPECT_FALSE(g_plic.eip(CTX)) << "a claimed source re-enters nothing, masked or not";
    }

    TEST_F(Plic, a_level_line_interrupts_again_after_each_rearm)
    {
        plic::line_unmask(BASE, CTX, LINES, &g_owed, UART_LINE);
        for (int burst = 0; burst < 3; burst++)
        {
            g_plic.assert_line(UART, true);
            ASSERT_TRUE(g_plic.eip(CTX)) << "burst " << burst;
            ASSERT_EQ(interrupt(), UART_LINE) << "burst " << burst;
            g_plic.assert_line(UART, false);
            rearm_level(UART_LINE);
            EXPECT_FALSE(g_plic.claimed(UART)) << "the completion was ignored";
            EXPECT_TRUE(g_plic.enabled(CTX, UART));
            EXPECT_EQ(g_owed, 0u);
            EXPECT_FALSE(g_plic.eip(CTX)) << "a quieted device interrupts no more";
        }
    }

    TEST_F(Plic, an_edge_line_interrupts_again_after_each_unmask)
    {
        plic::line_unmask(BASE, CTX, LINES, &g_owed, UART_LINE);
        for (int burst = 0; burst < 3; burst++)
        {
            g_plic.assert_line(UART, true);
            ASSERT_TRUE(g_plic.eip(CTX)) << "burst " << burst;
            ASSERT_EQ(interrupt(), UART_LINE) << "burst " << burst;
            g_plic.assert_line(UART, false);
            plic::line_unmask(BASE, CTX, LINES, &g_owed, UART_LINE);
            EXPECT_FALSE(g_plic.claimed(UART)) << "the completion was ignored";
            EXPECT_EQ(g_owed, 0u);
            EXPECT_FALSE(g_plic.eip(CTX));
        }
    }

    // A claim the handler did not mask, as one taken on a core the line is not routed to.
    TEST_F(Plic, a_rearm_of_a_line_left_unmasked_completes_it)
    {
        plic::line_unmask(BASE, CTX, LINES, &g_owed, UART_LINE);
        g_plic.assert_line(UART, true);
        ASSERT_EQ(plic::line_take(BASE, CTX, LINES, &g_owed), UART_LINE);
        g_plic.assert_line(UART, false);
        rearm_level(UART_LINE);
        EXPECT_FALSE(g_plic.claimed(UART));
        EXPECT_TRUE(g_plic.enabled(CTX, UART));
        g_plic.assert_line(UART, true);
        EXPECT_TRUE(g_plic.eip(CTX));
    }

    TEST_F(Plic, a_rearm_completes_its_own_line_alone)
    {
        g_plic.priority[OTHER_LINE] = 1u;
        plic::line_unmask(BASE, CTX, LINES, &g_owed, UART_LINE);
        plic::line_unmask(BASE, CTX, LINES, &g_owed, OTHER_LINE);
        g_plic.assert_line(UART, true);
        g_plic.assert_line(OTHER_LINE, true);
        ASSERT_EQ(interrupt(), OTHER_LINE) << "lowest source first";
        ASSERT_EQ(interrupt(), UART_LINE);
        EXPECT_EQ(g_owed, (1u << UART) | (1u << OTHER_LINE));
        g_plic.assert_line(UART, false);
        g_plic.assert_line(OTHER_LINE, false);
        rearm_level(UART_LINE);
        EXPECT_EQ(g_owed, 1u << OTHER_LINE);
        EXPECT_FALSE(g_plic.claimed(UART));
        EXPECT_TRUE(g_plic.claimed(OTHER_LINE)) << "its driver has not rearmed it";
        plic::line_unmask(BASE, CTX, LINES, &g_owed, OTHER_LINE);
        EXPECT_EQ(g_owed, 0u);
        EXPECT_FALSE(g_plic.claimed(OTHER_LINE));
    }

    // Completing before the driver has quieted the device, as a handler that completes in the
    // interrupt does.
    TEST_F(Plic, completing_at_the_interrupt_delivers_a_quieted_level_source_once_more)
    {
        plic::gate(BASE, CTX, UART, true);
        g_plic.assert_line(UART, true);
        uintptr_t const claim = BASE + plic::CONTEXT + plic::CONTEXT_STRIDE * CTX + plic::CLAIM;
        ASSERT_EQ(mmio_read(claim, 4u), UART);
        mmio_write(claim, 4u, UART);
        plic::gate(BASE, CTX, UART, false);
        g_plic.assert_line(UART, false);
        plic::gate(BASE, CTX, UART, true);
        EXPECT_TRUE(g_plic.eip(CTX))
            << "the model forwards a source still asserted at its completion";
    }

    TEST_F(Plic, a_source_asserted_again_by_the_rearm_is_delivered)
    {
        plic::line_unmask(BASE, CTX, LINES, &g_owed, UART_LINE);
        g_plic.assert_line(UART, true);
        ASSERT_EQ(interrupt(), UART_LINE);
        rearm_level(UART_LINE);
        EXPECT_TRUE(g_plic.eip(CTX));
        EXPECT_EQ(interrupt(), UART_LINE);
    }

    TEST_F(Plic, a_clear_of_a_masked_line_completes_it_and_leaves_it_masked)
    {
        plic::line_unmask(BASE, CTX, LINES, &g_owed, UART_LINE);
        g_plic.assert_line(UART, true);
        ASSERT_EQ(interrupt(), UART_LINE);
        plic::line_clear_pending(BASE, CTX, LINES, &g_owed, UART_LINE);
        EXPECT_FALSE(g_plic.claimed(UART)) << "written while disabled, the completion is ignored";
        EXPECT_FALSE(g_plic.enabled(CTX, UART));
        EXPECT_FALSE(g_plic.eip(CTX)) << "a masked line does not interrupt";
    }

    TEST_F(Plic, a_clear_with_nothing_owed_writes_nothing)
    {
        plic::line_unmask(BASE, CTX, LINES, &g_owed, UART_LINE);
        g_plic.writes = 0;
        plic::line_clear_pending(BASE, CTX, LINES, &g_owed, UART_LINE);
        EXPECT_EQ(g_plic.writes, 0u);
    }

    TEST_F(Plic, a_line_the_controller_does_not_carry_reaches_no_register)
    {
        g_plic.writes = 0;
        for (int line : {-1, 0, static_cast<int>(LINES), 31})
        {
            plic::line_unmask(BASE, CTX, LINES, &g_owed, line);
            plic::line_clear_pending(BASE, CTX, LINES, &g_owed, line);
            plic::line_mask(BASE, CTX, LINES, line);
        }
        EXPECT_EQ(g_plic.writes, 0u);
        EXPECT_EQ(g_plic.reads, 0u);
    }

    TEST_F(Plic, a_take_with_nothing_pending_answers_0)
    {
        plic::gate(BASE, CTX, UART, true);
        g_plic.writes = 0;
        EXPECT_EQ(plic::line_take(BASE, CTX, LINES, &g_owed), 0);
        EXPECT_EQ(g_plic.writes, 0u);
        EXPECT_EQ(g_owed, 0u);
    }

    TEST_F(Plic, a_gate_moves_its_source_s_bit_in_its_context_alone)
    {
        plic::gate(BASE, CTX, UART, true);
        plic::gate(BASE, CTX, STRAY, true);
        EXPECT_EQ(g_plic.enable[CTX][0], 1u << UART);
        EXPECT_EQ(g_plic.enable[CTX][1], 1u << (STRAY - 32u));
        EXPECT_EQ(g_plic.enable[PEER][0], 0u);
        plic::gate(BASE, CTX, UART, false);
        EXPECT_EQ(g_plic.enable[CTX][0], 0u);
        EXPECT_EQ(g_plic.enable[CTX][1], 1u << (STRAY - 32u));
    }

    TEST(PlicInit, what_ran_before_leaves_no_source_live)
    {
        g_plic = Model{};
        for (uint32_t word = 0; word < WORDS; word++)
        {
            g_plic.enable[CTX][word] = 0xFFFFFFFFu;
            g_plic.enable[PEER][word] = 0xFFFFFFFFu;
        }
        for (uint32_t s = 1; s <= SOURCES; s++)
        {
            g_plic.priority[s] = 7u;
        }
        g_plic.threshold[CTX] = 7u;
        g_plic.assert_line(STRAY, true);
        g_plic.assert_line(LINES, true);
        // A kernel line claimed and never completed.
        g_plic.assert_line(UART, true);
        ASSERT_EQ(mmio_read(BASE + plic::CONTEXT + plic::CONTEXT_STRIDE * PEER + plic::CLAIM, 4u),
                  UART);
        g_plic.assert_line(UART, false);
        ASSERT_TRUE(g_plic.claimed(UART));

        plic::init(BASE, CTX, LINES, SOURCES);

        EXPECT_FALSE(g_plic.claimed(UART)) << "its gateway forwards nothing for good";

        for (uint32_t word = 0; word < WORDS; word++)
        {
            EXPECT_EQ(g_plic.enable[CTX][word], 0u) << "word " << word;
            EXPECT_EQ(g_plic.enable[PEER][word], 0xFFFFFFFFu) << "a peer's context is its own";
        }
        for (uint32_t s = 1; s <= SOURCES; s++)
        {
            uint32_t want = 0u;
            if (s < LINES)
            {
                want = 1u;
            }
            EXPECT_EQ(g_plic.priority[s], want) << "source " << s;
        }
        EXPECT_EQ(g_plic.threshold[CTX], 0u);
        EXPECT_FALSE(g_plic.eip(CTX));
    }

    // A source no line carries, enabled behind the kernel's back.
    TEST_F(Plic, a_stray_source_is_completed_and_then_gated_off)
    {
        for (uint32_t stray : {STRAY, LINES})
        {
            g_plic.priority[stray] = 1u;
            plic::gate(BASE, CTX, stray, true);
            g_plic.assert_line(stray, true);
            ASSERT_TRUE(g_plic.eip(CTX));
            EXPECT_EQ(plic::take(BASE, CTX, LINES), 0u);
            EXPECT_FALSE(g_plic.enabled(CTX, stray));
            EXPECT_FALSE(g_plic.eip(CTX)) << "left enabled, a level source re-enters for good";
            g_plic.assert_line(stray, false);
            EXPECT_FALSE(g_plic.claimed(stray)) << "gated before its completion";
        }
    }
}
