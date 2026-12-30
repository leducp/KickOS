// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Both ways the sim reads and changes the FS base (arch/sim/sim_fs_base.h): by the CPU's own
// instructions, and by the system call it takes where Linux or the CPU offers none.

#include <sim_fs_base.h>

#include <gtest/gtest.h>

namespace
{
    using kickos::sim::fs_base_get;
    using kickos::sim::fs_base_instructions;
    using kickos::sim::fs_base_set;

    uintptr_t word_at_base()
    {
        uintptr_t word = 0;
        __asm__ volatile("movq %%fs:0, %0" : "=r"(word) : : "memory");
        return word;
    }

    // Nothing between the two sets may call the C library, whose thread state is away.
    void there_and_back(bool instructions)
    {
        uintptr_t block[2] = {0x5EA7u, 0};
        uintptr_t const mine = fs_base_get(instructions);
        fs_base_set(instructions, reinterpret_cast<uintptr_t>(block));
        uintptr_t const read = fs_base_get(instructions);
        uintptr_t const word = word_at_base();
        fs_base_set(instructions, mine);
        EXPECT_EQ(mine, word_at_base()) << "the C library's word at its base is its own address";
        EXPECT_EQ(read, reinterpret_cast<uintptr_t>(block));
        EXPECT_EQ(word, 0x5EA7u);
    }
}

TEST(SimFsBase, the_system_call_reads_and_changes_it)
{
    there_and_back(false);
}

TEST(SimFsBase, the_instructions_read_and_change_it)
{
    if (not fs_base_instructions())
    {
        GTEST_LOG_(INFO) << "this PC gives a process no FS base instruction";
        return;
    }
    there_and_back(true);
}
