// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// KDIAG_FAULT_LINE_MAX is a STACK figure, not a taste: kprintf_fault's array is the largest
// term of the descent tests/static/check_trap_redzone.sh measures as EXITK, and as EXIT where
// no kernel block is carved. Cut small, it can start truncating a fault record silently, which
// is what this gate refuses. It runs the real formatter, and the host's 64-bit pointers make
// every %p wider here than on any target that enforces the classes.

#include <kickos/diag.h>
#include <kickos/libc/fmt.h>

#include <gtest/gtest.h>

#include <stdint.h>
#include <string>

namespace
{
    // Longer than any status_name a backend hands kickos_fault_record: "ESR_EL1", "MPESTS",
    // "si_code" and "vec:err" are the longest in arch/, at 7.
    char const* const kStatus = "0123456789ABCDEF";

    void* wild_ptr()
    {
        return reinterpret_cast<void*>(~static_cast<uintptr_t>(0));
    }

    // What kvsnprintf WOULD have written. A line that fits answers below the capacity; one that
    // truncated answers at or above it, which is the only way truncation is visible at all.
    int width(char const* fmt, ...)
    {
        char buf[KDIAG_FAULT_LINE_MAX];
        va_list ap;
        va_start(ap, fmt);
        int const n = kvsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        return n;
    }

    // The bound counts the NUL, so a line of exactly the capacity has already lost a byte.
    void expect_fits(int n)
    {
        EXPECT_LT(n, static_cast<int>(KDIAG_FAULT_LINE_MAX));
    }
}

// The fixed-shape records, at arguments no target can exceed.
TEST(FaultLine, every_fixed_record_fits_the_bound)
{
    expect_fits(width(KDIAG_F_FAULT_PC_LOST));
    expect_fits(width(KDIAG_F_FAULT_PC, wild_ptr()));
    expect_fits(width(KDIAG_F_FAULT_PC_STAT, wild_ptr(), kStatus, ~0ull));
    expect_fits(width(KDIAG_F_FAULT_NO_PC, kStatus, ~0ull));
    expect_fits(width(KDIAG_F_FAULT_PC_UNVERIFIED, wild_ptr(), kStatus, ~0ull));
    expect_fits(width(KDIAG_F_FAULT_NO_PC_BARE));
    expect_fits(width(KDIAG_F_FAULT_SVC_DROPPED));
    expect_fits(width(KDIAG_F_FAULT_AT_ENTRY, ~0u));
    expect_fits(width(KDIAG_F_FAULT_ADDR, wild_ptr()));
    expect_fits(width(KDIAG_F_FAULT_ADDR_UNIT, kStatus));
    expect_fits(width(KDIAG_F_FAULT_SP_LOST));
}

// A contained wild stack: every arch's banner, and the lines under it at the name bound.
TEST(FaultLine, the_contained_wild_stack_record_fits_the_bound)
{
    std::string const name(38, 'n');
    expect_fits(width("%s", KDIAG_F_RX_CONTAINED));
    expect_fits(width("%s", KDIAG_F_RV_CONTAINED));
    expect_fits(width(KDIAG_F_FAULT_SP, name.c_str(), kStatus, ~0ull));
    expect_fits(width(KDIAG_F_THREAD_CONTAINED, name.c_str()));
    expect_fits(width(KDIAG_F_FAULT_WILD_PSP, "frame crosses stack_hi", "handler", ~0u, ~0u, ~0u));
}

// The ARM dump's note on a frame at its stack's limit goes out through kprintf, whose bound is
// KICKOS_DIAG_LINE_MAX.
TEST(FaultLine, the_unverified_frame_note_fits_a_kprintf_line)
{
    EXPECT_LT(width(KDIAG_F_ARM_UNVERIFIED, ~0u, "PSP"), static_cast<int>(KICKOS_DIAG_LINE_MAX));
}

// The banner is the only fault line with an unbounded argument, so the bound spends its whole
// remainder on the thread name. 38 is that remainder in the longer of the two columns, and
// every thread name in the tree is six characters or fewer; tests/lib/gate.sh matches the
// banner by name, so this is what keeps that match from meeting a truncated line.
TEST(FaultLine, the_banner_holds_a_thirty_eight_character_thread_name)
{
    std::string const name(38, 'n');
    expect_fits(width(KDIAG_F_THREAD_FAULT, name.c_str()));
    expect_fits(width(KDIAG_F_INIT_FAULT, name.c_str()));
}

// A task's panic record: its banner at the same name bound, and its line at the longest message
// the kernel keeps, 63 bytes.
TEST(FaultLine, the_task_panic_record_fits_the_bound)
{
    std::string const name(38, 'n');
    expect_fits(width(KDIAG_F_TASK_PANIC, name.c_str()));
    std::string const msg(63, 'm');
    expect_fits(width(KDIAG_F_TASK_PANIC_MSG, msg.c_str()));
}

// The positive control: without it every assertion above passes on a formatter that silently
// reports the capacity instead of the true width.
TEST(FaultLine, a_name_past_the_bound_is_reported_as_truncated)
{
    std::string const name(4096, 'n');
    int const n = width(KDIAG_F_THREAD_FAULT, name.c_str());
    EXPECT_GT(n, static_cast<int>(KDIAG_FAULT_LINE_MAX));
}
