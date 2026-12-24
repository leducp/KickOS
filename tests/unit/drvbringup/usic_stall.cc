// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The XMC4800 USIC SSC engine (system/driver/xmc4800/xmcssc/spi_usic.cc) over a model of its
// channel: the receive buffer is two words deep, a read of RBUF releases the older one (RM
// 18.2.6.1), and stopping the protocol leaves it alone. The fake kos_notify_wait plays the line: a
// case decides how long a word takes to raise its receive event, that the line goes silent from
// some word on, or that the thread dies there. A silent line must end the transfer -KOS_EIO with
// the channel stopped and its chip select idle; a word at the slowest clock setting and the longest
// delays must still complete; a driver opened after one that died must receive its own words alone.
//
// What this cannot witness: the bound's margin over a real word on silicon (xmc4800-relax).

#include <kickos/driver/spi.h>
#include <kickos/sys.h>
#include <kickos/sys/errno.h>

#include <regs/usic.h>

#include "window_fake.h"

#include <gtest/gtest.h>

#include <deque>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace ru = kickos::xmc::reg::usic;

namespace
{
    constexpr uint32_t PERIPH_HZ = 144000000u;
    constexpr uint32_t CCR_RUNNING = ru::CCR_MODE_SSC | ru::CCR_RIEN | ru::CCR_AIEN;
    constexpr uint32_t RX_FLAGS = ru::PSR_RIF | ru::PSR_AIF;
    constexpr uint32_t NEVER = UINT32_MAX;
    // The fake clock, which never moves.
    constexpr int64_t NOW_NS = 1000000;

    // FDR.STEP = 1 and BRG.PDIV = 1023: 144 MHz / 1024 / (2 * 1024), 68.66 Hz.
    constexpr uint32_t SLOW_FDR = ru::FDR_DM_FRACTIONAL | 1u;
    constexpr uint32_t SLOW_BRG = 1023u << ru::BRG_PDIV_SHIFT;
    constexpr int32_t SLOW_RATE = 68;

    // Eight bits plus four slave-select delays of 4 x 32 shift clocks each, at the exact rate.
    constexpr uint64_t SLOW_WORD_US = (520ull * 1000000ull * 2097152ull + PERIPH_HZ - 1u) / PERIPH_HZ;

    // The channel's registers but RBUF, at the address the window names.
    constexpr uintptr_t BASE = 0x40030200u;
    constexpr uint32_t WINDOW_SIZE = 0x200u;
    constexpr size_t RBUF_DEPTH = 2u;
    uint32_t g_window[WINDOW_SIZE / 4u];
    std::deque<uint32_t> g_rbuf;

    // The thread that waits is cancelled.
    struct Death
    {
    };
    bool g_dies = false;

    // The one place of the calling thread's spawn list that holds a window.
    constexpr uint32_t PLACE = 1u;

    uint32_t g_word_us = 0;
    uint32_t g_silent_from = NEVER;
    bool g_lands_late = false;
    // A notify bit the line raised after its wait expired, which the next wait takes at once.
    bool g_banked = false;

    uint32_t g_words = 0;
    uint32_t g_polls = 0;
    uint32_t g_ccr_at_poll = 0;
    uint32_t g_fmr_at_poll = 0;
    uint32_t g_pscr_at_poll = 0;

    uint32_t& word(uintptr_t offset)
    {
        return g_window[offset / 4u];
    }

    class UsicStall : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            memset(g_window, 0, sizeof(g_window));
            g_rbuf.clear();
            g_dies = false;
            g_word_us = 0;
            g_silent_from = NEVER;
            g_lands_late = false;
            g_banked = false;
            g_words = 0;
            g_polls = 0;
            g_ccr_at_poll = 0;
            g_fmr_at_poll = 0;
            g_pscr_at_poll = 0;

            kickos::test::g_window = {PLACE, BASE, WINDOW_SIZE, KOS_WINDOW_DEVICE, nullptr};
            ASSERT_EQ(open_bus(&bus_), 0);
            ASSERT_GT(open_device(&dev_), 0);
        }

        int32_t open_bus(struct kos_spi_bus* b)
        {
            struct kos_spi_bus_config cfg = {};
            cfg.irq = 3;
            cfg.notify = 4;
            cfg.notify_bit = 0u;
            cfg.irq_index = 1u;
            return kos_spi_bus_open_window(b, PLACE, nullptr, &cfg);
        }

        int32_t open_device(struct kos_spi_device* d)
        {
            struct kos_spi_device_config dcfg = {};
            dcfg.word_bits = 8u;
            dcfg.cs_policy = KOS_BUS_CS_HW;
            return kos_spi_device_open(d, &bus_, &dcfg);
        }

        int32_t transfer(struct kos_spi_device* d, unsigned char* buf, uint32_t len)
        {
            struct kos_bus_seg seg = {static_cast<uint16_t>(len), 0u, 0u};
            return kos_spi_transfer(d, &seg, 1u, buf, len);
        }

        struct kos_spi_bus bus_;
        struct kos_spi_device dev_;
    };
}

uint32_t mmio_read(uintptr_t addr, uint32_t width)
{
    EXPECT_EQ(width, 4u);
    uintptr_t const reg = addr - BASE;
    if (reg != ru::off::RBUF)
    {
        return word(reg);
    }
    if (g_rbuf.empty())
    {
        return 0u;
    }
    uint32_t const oldest = g_rbuf.front();
    g_rbuf.pop_front();
    return oldest;
}

void mmio_write(uintptr_t addr, uint32_t width, uint32_t value)
{
    EXPECT_EQ(width, 4u);
    uintptr_t const reg = addr - BASE;
    word(reg) = value;
    if (reg == ru::off::PSCR)
    {
        word(ru::off::PSR) &= ~(value & RX_FLAGS);
    }
}

extern "C"
{
    int kos_notify_bind(kos_cap_t)
    {
        return 0;
    }

    int64_t kickos_monotonic_now(void)
    {
        return NOW_NS;
    }

    int kos_notify_wait(uint32_t, kos_monotonic_t until, uint32_t*)
    {
        if (g_banked)
        {
            g_banked = false;
            return 0;
        }
        if (until.ns <= NOW_NS)
        {
            g_polls++;
            g_ccr_at_poll = word(ru::off::CCR);
            g_fmr_at_poll = word(ru::off::FMR);
            g_pscr_at_poll = word(ru::off::PSCR);
            return -KOS_ETIMEDOUT;
        }

        uint32_t const w = g_words++;
        if (w >= g_silent_from)
        {
            if (until.ns == KOS_NEVER.ns)
            {
                fprintf(stderr, "a wait with no bound on a silent line never returns\n");
                fflush(stderr);
                _Exit(1);
            }
            return -KOS_ETIMEDOUT;
        }
        if (int64_t{g_word_us} * 1000 > until.ns - NOW_NS)
        {
            return -KOS_ETIMEDOUT;
        }
        if (g_rbuf.size() < RBUF_DEPTH)
        {
            g_rbuf.push_back(word(ru::off::TBUF0)); // the engine's internal loop-back
        }
        word(ru::off::PSR) |= ru::PSR_AIF;
        if (g_dies)
        {
            throw Death{};
        }
        if (g_lands_late)
        {
            g_banked = true;
            return -KOS_ETIMEDOUT;
        }
        return 0;
    }

    int kos_irq_ack(kos_cap_t)
    {
        return 0;
    }

    uint32_t kos_periph_clock_hz(uint32_t window)
    {
        EXPECT_EQ(window, PLACE);
        return PERIPH_HZ;
    }

    int kos_periph_enable(uint32_t window)
    {
        EXPECT_EQ(window, PLACE);
        return 0;
    }

    int kos_periph_reg_write(uint32_t window, uint32_t offset, uint32_t value)
    {
        EXPECT_EQ(window, PLACE);
        word(offset) = value;
        return 0;
    }
}

TEST_F(UsicStall, a_silent_line_ends_the_transfer_with_eio_and_the_channel_stopped)
{
    g_silent_from = 1u;
    unsigned char buf[3] = {0x11u, 0x22u, 0x33u};

    EXPECT_EQ(transfer(&dev_, buf, sizeof(buf)), -KOS_EIO);

    EXPECT_EQ(g_words, 2u) << "the transfer gave up on the first silent word";
    EXPECT_EQ(word(ru::off::CCR), 0u) << "the shift clock and the receive sources are off";
    ASSERT_EQ(g_polls, 1u) << "a bit banked after the expiry was drained";
    EXPECT_EQ(g_ccr_at_poll, 0u) << "after the stop";
    EXPECT_EQ(g_fmr_at_poll, ru::FMR_MTDV_CLEAR) << "a word not yet shifted was dropped";
    EXPECT_EQ(g_pscr_at_poll & ru::PSCR_MSLS, ru::PSCR_MSLS) << "the chip select is idle";
}

TEST_F(UsicStall, the_transfer_after_a_stall_restarts_the_channel)
{
    g_silent_from = 0u;
    unsigned char lost[1] = {0x5Au};
    ASSERT_EQ(transfer(&dev_, lost, sizeof(lost)), -KOS_EIO);
    ASSERT_EQ(word(ru::off::CCR), 0u);

    g_silent_from = NEVER;
    unsigned char buf[2] = {0xC3u, 0x3Cu};
    EXPECT_EQ(transfer(&dev_, buf, sizeof(buf)), 2);
    EXPECT_EQ(word(ru::off::CCR), CCR_RUNNING);
    EXPECT_EQ(buf[0], 0xC3u);
    EXPECT_EQ(buf[1], 0x3Cu);
}

TEST_F(UsicStall, a_driver_opened_after_one_that_died_inside_a_word_receives_its_own_words)
{
    unsigned char last[1] = {0x5Au};
    g_dies = true;
    EXPECT_THROW(transfer(&dev_, last, sizeof(last)), Death);
    g_dies = false;

    ASSERT_EQ(open_bus(&bus_), 0);
    ASSERT_GT(open_device(&dev_), 0);
    for (int round = 0; round < 2; round++)
    {
        unsigned char buf[3] = {0x11u, 0x22u, 0x33u};
        EXPECT_EQ(transfer(&dev_, buf, sizeof(buf)), 3);
        EXPECT_EQ(buf[0], 0x11u) << "round " << round;
        EXPECT_EQ(buf[1], 0x22u) << "round " << round;
        EXPECT_EQ(buf[2], 0x33u) << "round " << round;
    }
}

TEST_F(UsicStall, a_word_whose_event_races_the_expiry_is_still_progress)
{
    g_lands_late = true;
    unsigned char buf[2] = {0xA1u, 0xB2u};

    EXPECT_EQ(transfer(&dev_, buf, sizeof(buf)), 2);
    EXPECT_EQ(word(ru::off::CCR), CCR_RUNNING);
    EXPECT_EQ(buf[0], 0xA1u);
    EXPECT_EQ(buf[1], 0xB2u) << "the second word is read after its own event, not the first's late bit";
    EXPECT_FALSE(g_banked) << "no late bit is left for the next transfer";
}

TEST_F(UsicStall, a_word_at_the_slowest_clock_and_the_longest_delays_still_completes)
{
    word(ru::off::FDR) = SLOW_FDR;
    word(ru::off::BRG) = SLOW_BRG;
    struct kos_spi_device slow;
    ASSERT_EQ(open_device(&slow), SLOW_RATE);
    g_word_us = static_cast<uint32_t>(SLOW_WORD_US);
    unsigned char buf[1] = {0x96u};

    EXPECT_EQ(transfer(&slow, buf, sizeof(buf)), 1);
    EXPECT_EQ(buf[0], 0x96u);
}
