// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The XMC4800 USIC SSC engine (system/driver/xmc4800/spi_usic.cc) over a model of its
// channel: the receive buffer is two words deep, a read of RBUF releases the older one (RM
// 18.2.6.1), and stopping the protocol leaves it alone. The fake kos_notify_wait plays the line: a
// case decides how long a word takes to raise its receive event, that the line goes silent from
// some word on, or that the thread dies there. A silent line must end the transfer -KOS_EIO with
// the channel stopped and its chip select idle; a word at the slowest clock setting and the longest
// delays must still complete; a driver opened after one that died must receive its own words alone.
//
// What this cannot witness: the bound's margin over a real word on silicon (xmc4800-relax).

#include <kickos/driver/held_line.h>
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

#include <vector>

namespace ru = kickos::xmc::reg::usic;

namespace
{
    constexpr uint32_t PERIPH_HZ = 144000000u;
    constexpr uint32_t CCR_RUNNING = ru::CCR_MODE_SSC | ru::CCR_RIEN | ru::CCR_AIEN;
    constexpr uint32_t RX_FLAGS = ru::PSR_RIF | ru::PSR_AIF;
    constexpr uint32_t NEVER = UINT32_MAX;
    // The fake clock, which the waits move.
    constexpr int64_t START_NS = 1000000;
    int64_t g_now = START_NS;

    // FDR.STEP = 8 and BRG.PDIV = 1023: 144 MHz * 8 / 1024 / (2 * 1024), 549.3 Hz.
    constexpr uint32_t SLOW_STEP = 8u;
    constexpr uint32_t SLOW_FDR = ru::FDR_DM_FRACTIONAL | SLOW_STEP;
    constexpr uint32_t SLOW_BRG = 1023u << ru::BRG_PDIV_SHIFT;
    constexpr int32_t SLOW_RATE = 549;

    // Eight bits plus four slave-select delays of 4 x 32 shift clocks each, at the exact rate.
    constexpr uint64_t SLOW_WORD_US = (520ull * 1000000ull * (2097152ull / SLOW_STEP) + PERIPH_HZ - 1u) / PERIPH_HZ;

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

    constexpr char DEVICE[] = "/raw/usic0/ch1";
    constexpr kos_cap_t NOTE = 0x51;
    constexpr uint32_t EVENTS = 1u << 2;

    // The frames MSLS brackets, each as its words, and whether the last one is still open.
    std::vector<std::vector<uint32_t>> g_frames;

    // The one place of the task's window list that holds a window.
    constexpr uint32_t PLACE = 1u;

    uint32_t g_word_us = 0;
    uint32_t g_silent_from = NEVER;
    bool g_lands_late = false;
    // A notify bit the line raised after its wait expired, which the next wait takes at once.
    bool g_banked = false;

    // How many waits a bit of no word of the channel ends first, each a millisecond on.
    uint32_t g_strays = 0;

    uint32_t g_words = 0;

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
            g_frames.clear();
            g_dies = false;
            g_word_us = 0;
            g_silent_from = NEVER;
            g_lands_late = false;
            g_banked = false;
            g_strays = 0;
            g_now = START_NS;
            g_words = 0;

            kickos::test::g_window = {PLACE, BASE, WINDOW_SIZE, KOS_WINDOW_DEVICE, DEVICE};
            ASSERT_EQ(open_bus(&bus_), 0);
            ASSERT_GT(open_device(&dev_), 0);
        }

        int32_t open_bus(struct kos_spi_bus* b)
        {
            struct kos_spi_bus_config cfg = {};
            cfg.event.notification = NOTE;
            cfg.event.bits = EVENTS;
            return kos_spi_bus_open_window(b, PLACE, DEVICE, &cfg);
        }

        int32_t open_device(struct kos_spi_device* d)
        {
            struct kos_spi_device_config dcfg = {};
            dcfg.word_bits = 8u;
            int32_t const rc = kos_spi_device_open(d, &bus_, &dcfg);
            if (rc != 0)
            {
                return rc;
            }
            return static_cast<int32_t>(d->hz); // the rate, for the cases to check
        }

        int32_t transfer(struct kos_spi_device* d, unsigned char* buf, uint32_t len,
                         kos_monotonic_t until = KOS_NEVER)
        {
            return kos_spi_transfer(d, buf, buf, len, until);
        }

        kos_monotonic_t in_ms(int64_t ms)
        {
            return kos_after(kos_monotonic_now(), kos_ms(ms));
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
        word(ru::off::PSR) &= ~(value & (RX_FLAGS | ru::PSR_MSLS));
    }
    // A word starts a frame when it is marked first or when none is open, and FEM keeps one open past the
    // word unless it is marked last (RM 18.4.3.6).
    // Without a chip select each word is a frame (SCTR.FLE), whose trailing delay keeps MSLS set after the
    // receive event (RM 18.4.3.2).
    if (reg == ru::off::TBUF0 and (word(ru::off::PCR) & ru::PCR_FEM) == 0u)
    {
        g_frames.push_back({value});
        word(ru::off::PSR) |= ru::PSR_MSLS;
    }
    if (reg == ru::off::TBUF0 and (word(ru::off::PCR) & ru::PCR_FEM) != 0u)
    {
        if ((word(ru::off::PSR) & ru::PSR_MSLS) == 0u or (word(ru::off::TCSR) & ru::TCSR_SOF) != 0u)
        {
            g_frames.push_back({});
        }
        g_frames.back().push_back(value);
        word(ru::off::PSR) |= ru::PSR_MSLS;
        if ((word(ru::off::TCSR) & ru::TCSR_EOF) != 0u)
        {
            word(ru::off::PSR) &= ~ru::PSR_MSLS;
        }
    }
}

uint16_t kickos::driver::held_line(char const*)
{
    return 1u;
}

extern "C"
{
    int64_t kickos_monotonic_now(void)
    {
        return g_now;
    }

    int kos_notify_wait(kos_cap_t notify, uint32_t mask, kos_monotonic_t until, uint32_t*)
    {
        EXPECT_EQ(notify, NOTE);
        EXPECT_EQ(mask, EVENTS);
        if (g_banked)
        {
            g_banked = false;
            return 0;
        }
        if (until.ns == kos_monotonic_t(KOS_POLL).ns)
        {
            return -KOS_EAGAIN;
        }
        if (g_strays != 0u)
        {
            g_strays--;
            g_now += 1000000;
            return 0;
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
            g_now = until.ns;
            return -KOS_ETIMEDOUT;
        }
        if (int64_t{g_word_us} * 1000 > until.ns - g_now)
        {
            g_now = until.ns;
            return -KOS_ETIMEDOUT;
        }
        g_now += int64_t{g_word_us} * 1000;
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
    EXPECT_EQ(word(ru::off::FMR), ru::FMR_MTDV_CLEAR) << "a word not yet shifted was dropped";
    EXPECT_EQ(word(ru::off::PSCR) & ru::PSCR_MSLS, ru::PSCR_MSLS) << "the chip select is idle";
}

TEST_F(UsicStall, a_transfer_running_at_its_deadline_stops_there)
{
    g_word_us = 300u;
    unsigned char buf[100] = {};
    kos_monotonic_t const until = in_ms(2);
    EXPECT_EQ(transfer(&dev_, buf, sizeof(buf), until), -KOS_ETIMEDOUT);
    EXPECT_EQ(g_words, 7u) << "six words, and the one in the shifter";
    EXPECT_EQ(g_now, until.ns);
    EXPECT_EQ(word(ru::off::CCR), 0u) << "the shift clock and the receive sources are off";
    EXPECT_EQ(word(ru::off::PSCR) & ru::PSCR_MSLS, ru::PSCR_MSLS) << "the chip select is idle";

    g_word_us = 500u;
    g_words = 0u;
    EXPECT_EQ(transfer(&dev_, buf, sizeof(buf), in_ms(2)), -KOS_ETIMEDOUT);
    EXPECT_EQ(g_words, 4u) << "none starts at the deadline";
    EXPECT_EQ(transfer(&dev_, buf, 4u, in_ms(3)), 0);
}

TEST_F(UsicStall, a_transfer_with_no_bytes_to_send_or_to_keep)
{
    unsigned char buf[2] = {0x11u, 0x22u};
    ASSERT_EQ(kos_spi_transfer(&dev_, nullptr, buf, 2u, KOS_NEVER), 0);
    EXPECT_EQ(buf[0], 0u);
    EXPECT_EQ(buf[1], 0u);
    unsigned char const sent[2] = {0x33u, 0x44u};
    ASSERT_EQ(kos_spi_transfer(&dev_, sent, nullptr, 2u, KOS_NEVER), 0);
    EXPECT_EQ(g_frames, (std::vector<std::vector<uint32_t>>{{0u, 0u}, {0x33u, 0x44u}}));
    EXPECT_TRUE(g_rbuf.empty()) << "a byte dropped is read all the same";
}

TEST_F(UsicStall, a_chip_select_is_found_by_its_name_in_the_board_file)
{
    uint8_t cs = 0u;
    ASSERT_EQ(kos_spi_cs_find(&bus_, "selo3", &cs), 0);
    EXPECT_EQ(cs, 1u) << "its place in the row, not its line";
    EXPECT_EQ(kos_spi_cs_find(&bus_, "selo1", &cs), -KOS_ENOENT);
    EXPECT_EQ(cs, KOS_SPI_CS_NONE);
}

// Another line of the module, or whatever else the task watches.
TEST_F(UsicStall, a_bit_that_is_no_word_s_ends_no_wait_and_puts_no_bound_off)
{
    g_strays = 3u;
    unsigned char buf[2] = {0xA1u, 0xB2u};
    EXPECT_EQ(transfer(&dev_, buf, sizeof(buf)), 0);
    EXPECT_EQ(buf[0], 0xA1u);
    EXPECT_EQ(buf[1], 0xB2u);

    g_strays = 100000u;
    EXPECT_EQ(transfer(&dev_, buf, sizeof(buf)), -KOS_EIO);
    EXPECT_GT(g_strays, 99000u) << "one word's bound, of about ten strays";
}

TEST_F(UsicStall, a_transaction_is_one_frame_and_a_transfer_alone_another)
{
    unsigned char a[2] = {1u, 2u};
    unsigned char b[3] = {3u, 4u, 5u};
    ASSERT_EQ(kos_spi_begin(&dev_, in_ms(100)), 0);
    ASSERT_EQ(transfer(&dev_, a, 2u), 0);
    EXPECT_NE(word(ru::off::PSR) & ru::PSR_MSLS, 0u) << "held between two transfers";
    ASSERT_EQ(transfer(&dev_, b, 3u), 0);
    ASSERT_EQ(kos_spi_end(&dev_), 0);
    EXPECT_EQ(word(ru::off::PSR) & ru::PSR_MSLS, 0u);
    ASSERT_EQ(transfer(&dev_, a, 1u), 0);
    ASSERT_EQ(transfer(&dev_, a, 1u), 0);
    EXPECT_EQ(g_frames, (std::vector<std::vector<uint32_t>>{{1u, 2u, 3u, 4u, 5u}, {1u}, {1u}}));
}

TEST_F(UsicStall, a_selected_transfer_after_one_with_no_chip_select_starts_its_own_frame)
{
    struct kos_spi_device_config cfg = {};
    cfg.cs = KOS_SPI_CS_NONE;
    struct kos_spi_device none;
    ASSERT_EQ(kos_spi_device_open(&none, &bus_, &cfg), 0);
    unsigned char a[2] = {1u, 2u};
    unsigned char b[2] = {3u, 4u};
    ASSERT_EQ(transfer(&none, a, 2u), 0);
    ASSERT_EQ(transfer(&dev_, b, 2u), 0);
    EXPECT_EQ(g_frames, (std::vector<std::vector<uint32_t>>{{1u}, {2u}, {3u, 4u}}));
}

TEST_F(UsicStall, a_chip_select_is_a_line_the_board_names)
{
    struct kos_spi_device_config cfg = {};
    struct kos_spi_device d;
    ASSERT_EQ(kos_spi_device_open(&d, &bus_, &cfg), 0);
    EXPECT_EQ(d.prog[1] >> 16, 1u << 0) << "SELO0";
    cfg.cs = 1u;
    ASSERT_EQ(kos_spi_device_open(&d, &bus_, &cfg), 0);
    EXPECT_EQ(d.prog[1] >> 16, 1u << 3) << "SELO3";
    cfg.cs = 2u;
    EXPECT_EQ(kos_spi_device_open(&d, &bus_, &cfg), -KOS_ENOTSUP) << "past the row";
    cfg.cs = KOS_SPI_CS_NONE;
    ASSERT_EQ(kos_spi_device_open(&d, &bus_, &cfg), 0);
    EXPECT_EQ(d.prog[1], ru::PCR_MSLSEN);
}

TEST_F(UsicStall, the_transfer_after_a_stall_restarts_the_channel)
{
    g_silent_from = 0u;
    unsigned char lost[1] = {0x5Au};
    ASSERT_EQ(transfer(&dev_, lost, sizeof(lost)), -KOS_EIO);
    ASSERT_EQ(word(ru::off::CCR), 0u);

    g_silent_from = NEVER;
    unsigned char buf[2] = {0xC3u, 0x3Cu};
    EXPECT_EQ(transfer(&dev_, buf, sizeof(buf)), 0);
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
        EXPECT_EQ(transfer(&dev_, buf, sizeof(buf)), 0);
        EXPECT_EQ(buf[0], 0x11u) << "round " << round;
        EXPECT_EQ(buf[1], 0x22u) << "round " << round;
        EXPECT_EQ(buf[2], 0x33u) << "round " << round;
    }
}

TEST_F(UsicStall, a_word_whose_event_races_the_expiry_is_still_progress)
{
    g_lands_late = true;
    unsigned char buf[2] = {0xA1u, 0xB2u};

    EXPECT_EQ(transfer(&dev_, buf, sizeof(buf)), 0);
    EXPECT_EQ(word(ru::off::CCR), CCR_RUNNING);
    EXPECT_EQ(buf[0], 0xA1u);
    EXPECT_EQ(buf[1], 0xB2u) << "the second word is read after its own event, not the first's late bit";
    ASSERT_TRUE(g_banked) << "the second's late bit is left";
    g_lands_late = false;
    unsigned char next[1] = {0xC3u};
    EXPECT_EQ(transfer(&dev_, next, sizeof(next)), 0);
    EXPECT_EQ(next[0], 0xC3u) << "and no word of the next transfer";
}

TEST_F(UsicStall, a_word_at_the_slowest_clock_and_the_longest_delays_still_completes)
{
    word(ru::off::FDR) = SLOW_FDR;
    word(ru::off::BRG) = SLOW_BRG;
    struct kos_spi_device slow;
    ASSERT_EQ(open_device(&slow), SLOW_RATE);
    g_word_us = static_cast<uint32_t>(SLOW_WORD_US);
    unsigned char buf[1] = {0x96u};

    EXPECT_EQ(transfer(&slow, buf, sizeof(buf)), 0);
    EXPECT_EQ(buf[0], 0x96u);
}
