// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Which stacks tls_stack_admissible takes: any size larger than the carve, at the ABI's alignment.

#include <gtest/gtest.h>

#include <stddef.h>
#include <stdint.h>

#include <kickos/config/system.h>
#include <kickos/tls.h>

#include "tlscarve_config.h"

// A minimal non-empty layout: this case reads only whether a block is ADMITTED, so the
// smallest pair that makes tls_block_size() non-zero is all it needs. Adjacent, no gap.
asm(".pushsection .data.kickos_tlscarve,\"aw\",@progbits\n"
    ".balign 16\n"
    ".globl __kickos_tdata_start\n"
    "__kickos_tdata_start:\n"
    ".byte 0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88\n"
    ".globl __kickos_tdata_end\n"
    ".globl __kickos_tbss_start\n"
    "__kickos_tdata_end:\n"
    "__kickos_tbss_start:\n"
    ".zero 8\n"
    ".globl __kickos_tbss_end\n"
    "__kickos_tbss_end:\n"
    ".popsection\n");

TEST(TlsCarveSeat, the_carve_is_non_empty_here)
{
    // A zero-size carve admits every stack.
    ASSERT_NE(kickos::tls_block_size(0), 0u);
}

TEST(TlsCarveSeat, a_size_that_is_no_power_of_two_is_admitted_on_the_ABI_alignment_alone)
{
    uintptr_t const base = 0x40320000u + KICKOS_STACK_ALIGN;
    EXPECT_TRUE(kickos::tls_stack_admissible(base, 3u * 4096u, 0));
    EXPECT_TRUE(kickos::tls_stack_admissible(base, 1040u, 0));
}

TEST(TlsCarveSeat, the_ABI_alignment_is_required)
{
    static_assert(KICKOS_STACK_ALIGN > 1, "there would be nothing to require");
    EXPECT_FALSE(kickos::tls_stack_admissible(0x40321000u + 1u, 3u * 4096u, 0));
}

TEST(TlsCarveSeat, a_block_no_larger_than_the_carve_is_refused)
{
    size_t const block = kickos::tls_block_size(0);
    EXPECT_FALSE(kickos::tls_stack_admissible(0x40321000u, block, 0));
    EXPECT_TRUE(kickos::tls_stack_admissible(0x40321000u, block + KICKOS_STACK_ALIGN, 0));
}
