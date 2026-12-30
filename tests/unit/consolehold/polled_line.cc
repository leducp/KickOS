// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A console written outside its ring, once a driver's death reclaimed it or where no ring is
// armed: each wire byte of a thread's line is its own masked span, and an interrupt's kernel line
// arriving inside that line is dropped rather than written into it. A reclaimed console takes no
// user line, so its thread's line is the kernel's.

#include "held_fixture.h"

using namespace heldfix;

namespace
{
    constexpr uint32_t kRing = 256u;
    std::string const kLine = "a task's line on a polled console\n";

    void write_user_line()
    {
        consoleseam::g_current = thread(1);
        EXPECT_EQ(kickos::kconsole_write_user(kLine.data(), kLine.size(), true),
                  static_cast<int>(kLine.size()));
    }
}

TEST(ConsolePolledLine, AReclaimedConsoleMasksOneByteOfAThreadsLineAtATime)
{
    run_isolated([]() {
        consoleseam::reset(kRing);
        publish();
        task_ends();
        ASSERT_EQ(consoleseam::g_reclaims, 1u) << "premise: the console was not reclaimed";
        consoleseam::reset_masked_pushes();
        consoleseam::g_current = thread(1);
        kickos::kputs(kLine.c_str());
        EXPECT_EQ(consoleseam::wire(), kReclaimed + kLine);
        EXPECT_EQ(consoleseam::max_masked_pushes(), 1u)
            << "a masked span carried more than one byte of the task's line";
    });
}

TEST(ConsolePolledLine, AnUnarmedRingMasksOneByteOfATasksLineAtATime)
{
    run_isolated([]() {
        consoleseam::reset(kRing);
        console_tx_disarm();
        write_user_line();
        EXPECT_EQ(consoleseam::wire(), kLine);
        EXPECT_EQ(consoleseam::max_masked_pushes(), 1u)
            << "a masked span carried more than one byte of the task's line";
    });
}

TEST(ConsolePolledLine, AnInterruptsLineInsideATasksLineIsDropped)
{
    run_isolated([]() {
        consoleseam::reset(kRing);
        console_tx_disarm();
        consoleseam::run_in_gap(consoleseam::gap_count() + 8u, []() {
            ringleaves::g_in_isr = true;
            kickos::kprintf("isr line\n");
            ringleaves::g_in_isr = false;
        });
        write_user_line();
        ASSERT_TRUE(consoleseam::seat_fired()) << "premise: no interrupt landed inside the line";
        EXPECT_EQ(consoleseam::wire(), kLine) << "the interrupt's line landed inside the task's";
        kickos::kprintf("isr line\n");
        EXPECT_EQ(consoleseam::wire(), kLine + "isr line\n");
    });
}

// The line is its writer's until it ends, and a slain writer never ends it.
TEST(ConsolePolledLine, AThreadSlainInsideItsLineLeavesTheConsoleToTheNext)
{
    run_isolated([]() {
        consoleseam::reset(kRing);
        console_tx_disarm();
        consoleseam::run_in_gap(consoleseam::gap_count() + 8u, []() {
            std::string const cut = consoleseam::wire();
            ASSERT_FALSE(cut.empty()) << "premise: the writer was not inside its line";
            ASSERT_LT(cut.size(), kLine.size()) << "premise: the writer was not inside its line";
            kickos::kconsole_slain();
            consoleseam::g_current = thread(2);
            kickos::kputs("next\n");
            EXPECT_EQ(consoleseam::wire(), cut + "next\n") << "the slain writer kept the console";
            consoleseam::g_current = thread(1);
        });
        write_user_line();
        ASSERT_TRUE(consoleseam::seat_fired()) << "premise: nothing ran inside the line";
    });
}

namespace
{
    std::string const kRecord = "KickOS: APM HP_APM_M1 refused master 16 mode 0 at 0x40810000\n";
    int g_record_took = -1;

    void isr_record()
    {
        ringleaves::g_in_isr = true;
        g_record_took = kickos::kconsole_isr_record(kRecord.data(), kRecord.size());
        ringleaves::g_in_isr = false;
    }
}

TEST(ConsolePolledLine, AnInterruptsRecordInsideATasksLineIsDroppedAndSaysSo)
{
    run_isolated([]() {
        consoleseam::reset(kRing);
        console_tx_disarm();
        g_record_took = -1;
        consoleseam::run_in_gap(consoleseam::gap_count() + 8u, isr_record);
        write_user_line();
        ASSERT_TRUE(consoleseam::seat_fired()) << "premise: no interrupt landed inside the line";
        EXPECT_EQ(consoleseam::wire(), kLine) << "the interrupt's record landed inside the task's line";
        EXPECT_EQ(g_record_took, 0);
    });
}

// An armed ring too full for an interrupt's record drops it: written polled, it would hold
// interrupts off for the whole line.
TEST(ConsolePolledLine, AnInterruptsRecordAFullRingRefusesIsDroppedNotPolled)
{
    run_isolated([]() {
        constexpr uint32_t SMALL_RING = 64u;
        std::string const filler(40u, 'f');
        consoleseam::reset(SMALL_RING);
        consoleseam::set_slot_free(0);
        consoleseam::g_current = thread(1);
        kickos::kputs((filler + "\n").c_str());
        g_record_took = -1;
        isr_record();
        EXPECT_EQ(g_record_took, 0);
        EXPECT_EQ(consoleseam::wire().find(kRecord), std::string::npos) << "the interrupt wrote its record polled";
    });
}

TEST(ConsolePolledLine, AnInterruptsRecordGoesIntoAnArmedRing)
{
    run_isolated([]() {
        consoleseam::reset(kRing);
        g_record_took = -1;
        isr_record();
        EXPECT_EQ(g_record_took, static_cast<int>(kRecord.size()));
    });
}

// No ring to queue an interrupt's record in: it is dropped and says so, never written at the device
// from the interrupt.
TEST(ConsolePolledLine, AnInterruptsRecordOnAnUnarmedRingIsDroppedNotPolled)
{
    run_isolated([]() {
        consoleseam::reset(kRing);
        console_tx_disarm();
        g_record_took = -1;
        isr_record();
        EXPECT_EQ(g_record_took, 0);
        EXPECT_EQ(consoleseam::wire(), "") << "the interrupt wrote its record polled";
    });
}

// With no TX interrupt behind the ring, the interrupt sends what finds a slot free, and makes room by
// it: a node that prints nothing more still shows the line.
TEST(ConsolePolledLine, AnInterruptsRecordOnARingWithNoTxInterruptLeavesWhileSlotsAreFree)
{
    run_isolated([]() {
        consoleseam::reset(kRing, -1);
        g_record_took = -1;
        isr_record();
        EXPECT_EQ(g_record_took, static_cast<int>(kRecord.size()));
        EXPECT_EQ(consoleseam::wire(), kRecord);
    });
}

TEST(ConsolePolledLine, AnInterruptsRecordOnABusyChannelWithNoTxInterruptWaitsForTheNextLine)
{
    run_isolated([]() {
        consoleseam::reset(kRing, -1);
        consoleseam::set_slot_free(0);
        g_record_took = -1;
        isr_record();
        EXPECT_EQ(g_record_took, static_cast<int>(kRecord.size()));
        EXPECT_EQ(consoleseam::wire(), "") << "the interrupt pushed into a busy channel";
        consoleseam::set_slot_free(1);
        kickos::kputs("next\n");
        EXPECT_EQ(consoleseam::wire(), kRecord + "next\n");
    });
}

TEST(ConsolePolledLine, AnInterruptsRecordOnAReclaimedConsoleIsDroppedNotPolled)
{
    run_isolated([]() {
        consoleseam::reset(kRing);
        publish();
        task_ends();
        ASSERT_EQ(consoleseam::g_reclaims, 1u) << "premise: the console was not reclaimed";
        g_record_took = -1;
        isr_record();
        EXPECT_EQ(g_record_took, 0);
        EXPECT_EQ(consoleseam::wire(), kReclaimed) << "the interrupt wrote its record polled";
    });
}
