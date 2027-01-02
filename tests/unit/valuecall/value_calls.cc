// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The library's side of a call that answers a value in the result registers: a bad word is refused
// or faults before the kernel is entered, so the kernel never makes a capability nobody hears of.

#include <gtest/gtest.h>

#include <functional>
#include <string>
#include <vector>

#include <stdio.h>
#include <sys/mman.h>

#include <kickos/arch/arch.h>
#include <kickos/lock_id.h>
#include <kickos/sys.h>

namespace
{
    constexpr uint32_t UNTOUCHED = 0xA5A5A5A5u;
    constexpr uint32_t ANSWER = 0x80010003u; // a live handle may have bit 31 set

    uint32_t* g_word = nullptr;
    uint32_t g_at_trap = 0;
    uint64_t g_result = 0;
    int g_traps = 0;

    struct Call
    {
        char const* name;
        bool mints;
        std::function<int(uint32_t*)> make;
        bool optional = false; // a null word asks for no value
    };

    Call const CALLS[] = {
        {"endpoint_create", true, [](uint32_t* w) { return kos_endpoint_create(w); }},
        {"endpoint_badge", true, [](uint32_t* w) { return kos_endpoint_badge(1, 2, w); }},
        {"notify_create", true, [](uint32_t* w) { return kos_notify_create(w); }},
        {"notify_badge", true, [](uint32_t* w) { return kos_notify_badge(1, 2, w); }},
        {"irq_claim", true, [](uint32_t* w) { return kos_irq_claim(3, 0, w); }},
        {"watch_task", true, [](uint32_t* w) { return kos_watch(KOS_WATCH_TASK, KOS_TASK_DEAD, 1, 2, w); },
         true},
        {"frame_create", true, [](uint32_t* w) { return kos_frame_create(4096, w); }},
        {"aspace_self", true, [](uint32_t* w) { return kos_aspace_self(w); }},
        {"mem_count", false, [](uint32_t* w) { return kos_mem_count(KOS_MEM_FRAMES_FREE, w); }},
        {"amp_count", false, [](uint32_t* w) { return kos_amp_count(0, KOS_AMP_COUNT_SENT, w); }},
    };

    void PrintTo(Call const& c, std::ostream* os)
    {
        *os << c.name;
    }

    class ValueCall : public ::testing::TestWithParam<Call>
    {
      protected:
        void SetUp() override
        {
            word_[0] = UNTOUCHED;
            word_[1] = UNTOUCHED;
            g_word = word_;
            g_traps = 0;
        }

        uint32_t word_[2];
    };

    // The calls that create something, and so store KOS_CAP_NONE first.
    class ValueMint : public ValueCall
    {
    };

    TEST_P(ValueCall, the_value_of_the_high_half_lands_in_the_word)
    {
        g_result = kos_u64_join(0, ANSWER);
        EXPECT_EQ(GetParam().make(word_), 0);
        EXPECT_EQ(word_[0], ANSWER);
        EXPECT_EQ(word_[1], UNTOUCHED);
        EXPECT_EQ(g_traps, 1);
    }

    TEST_P(ValueCall, a_refusal_leaves_no_capability_and_no_count)
    {
        g_result = static_cast<uint64_t>(-KOS_EMFILE);
        EXPECT_EQ(GetParam().make(word_), -KOS_EMFILE);
        uint32_t left = UNTOUCHED;
        if (GetParam().mints)
        {
            left = KOS_CAP_NONE;
        }
        EXPECT_EQ(word_[0], left);
    }

    TEST_P(ValueCall, a_misaligned_word_is_refused_without_a_trap_and_a_null_one_where_the_value_is_asked_for)
    {
        g_result = kos_u64_join(0, ANSWER);
        int null_word = -KOS_EINVAL;
        if (GetParam().optional)
        {
            null_word = 0;
        }
        EXPECT_EQ(GetParam().make(nullptr), null_word);
        EXPECT_EQ(g_traps, static_cast<int>(GetParam().optional));
        g_traps = 0;
        uintptr_t const off = reinterpret_cast<uintptr_t>(word_) + 2u;
        EXPECT_EQ(GetParam().make(reinterpret_cast<uint32_t*>(off)), -KOS_EINVAL);
        EXPECT_EQ(g_traps, 0);
        EXPECT_EQ(word_[0], UNTOUCHED);
        EXPECT_EQ(word_[1], UNTOUCHED);
    }

    // The trap prints, so a silent death is one the kernel had no part in.
    TEST_P(ValueMint, a_word_the_caller_cannot_write_kills_it_before_the_trap)
    {
        void* const page = mmap(nullptr, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        ASSERT_NE(page, MAP_FAILED);
        g_word = static_cast<uint32_t*>(page);
        EXPECT_EXIT((void)GetParam().make(g_word), ::testing::KilledBySignal(SIGSEGV), "^$");
        munmap(page, 4096);
    }

    INSTANTIATE_TEST_SUITE_P(Each, ValueCall, ::testing::ValuesIn(CALLS),
                             [](::testing::TestParamInfo<Call> const& p)
                             { return std::string{p.param.name}; });

    std::vector<Call> mints()
    {
        std::vector<Call> out;
        for (Call const& c : CALLS)
        {
            if (c.mints)
            {
                out.push_back(c);
            }
        }
        return out;
    }

    INSTANTIATE_TEST_SUITE_P(Each, ValueMint, ::testing::ValuesIn(mints()),
                             [](::testing::TestParamInfo<Call> const& p)
                             { return std::string{p.param.name}; });

    class TaskState : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            g_word = &g_at_trap;
            g_traps = 0;
        }
    };

    TEST_F(TaskState, any_status_an_ended_task_left_lands_beside_the_bits)
    {
        int status = 11;
        g_result = kos_u64_join(KOS_TASK_ENDED | KOS_TASK_DEAD, static_cast<uint32_t>(-7));
        EXPECT_EQ(kos_task_state(1, &status), KOS_TASK_ENDED | KOS_TASK_DEAD);
        EXPECT_EQ(status, -7);
        EXPECT_EQ(kos_task_state(1, nullptr), KOS_TASK_ENDED | KOS_TASK_DEAD);
    }

    TEST_F(TaskState, a_task_that_runs_and_a_refusal_leave_the_status_alone)
    {
        int status = 11;
        g_result = kos_u64_join(KOS_TASK_LIVE, 0);
        EXPECT_EQ(kos_task_state(1, &status), KOS_TASK_LIVE);
        g_result = static_cast<uint64_t>(-KOS_EBADF);
        EXPECT_EQ(kos_task_state(1, &status), -KOS_EBADF);
        EXPECT_EQ(status, 11);
        g_traps = 0;
        EXPECT_EQ(kos_task_state(1, reinterpret_cast<int*>(1u)), -KOS_EINVAL);
        EXPECT_EQ(g_traps, 0);
    }

    class ThreadJoin : public TaskState
    {
    };

    TEST_F(ThreadJoin, any_status_an_ended_thread_left_lands_beside_the_answer)
    {
        int status = 11;
        g_result = kos_u64_join(0u, static_cast<uint32_t>(-KOS_EPERM));
        EXPECT_EQ(kos_thread_join(1, &status, KOS_NEVER), 0);
        EXPECT_EQ(status, -KOS_EPERM);
        EXPECT_EQ(kos_thread_join(1, nullptr, KOS_NEVER), 0);
    }

    TEST_F(ThreadJoin, a_refusal_leaves_the_status_alone_and_a_misaligned_one_never_traps)
    {
        int status = 11;
        g_result = static_cast<uint64_t>(-KOS_ETIMEDOUT);
        EXPECT_EQ(kos_thread_join(1, &status, KOS_POLL), -KOS_ETIMEDOUT);
        EXPECT_EQ(status, 11);
        g_traps = 0;
        EXPECT_EQ(kos_thread_join(1, reinterpret_cast<int*>(1u), KOS_NEVER), -KOS_EINVAL);
        EXPECT_EQ(g_traps, 0);
    }
}

extern "C"
{
    // The cell a thread's libc state ends in holds it (user/src/newlib_reent.cc).
    uint32_t kickos_self_lock_id(void)
    {
        return 0;
    }

    uint64_t kickos_host_clock(void)
    {
        return 0;
    }

    uint64_t arch_syscall64(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
    {
        g_traps++;
        g_at_trap = *g_word;
        fputs("TRAPPED", stderr);
        return g_result;
    }

    uintptr_t arch_syscall(uintptr_t nr, uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3,
                           uintptr_t a4)
    {
        return static_cast<uintptr_t>(arch_syscall64(nr, a0, a1, a2, a3, a4));
    }
}
