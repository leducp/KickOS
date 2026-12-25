// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// kos::Mutex under the standard guards and kos::Semaphore, over the real user/src/mutex.cc and
// sem.cc. The kernel here answers a contended entry as a script says, and ends a killed thread at
// its next entry by ending the process with KILLED. A moved-from capability wrapper is here too.

#include <gtest/gtest.h>

#include <signal.h>
#include <stdlib.h>

#include <chrono>
#include <mutex>
#include <system_error>
#include <type_traits>
#include <utility>

#include <kickos/arch/arch.h>
#include <kickos/kos.h>

namespace
{
    using namespace std::chrono_literals;
    using std::chrono::nanoseconds;
    using std::chrono::steady_clock;
    using std::chrono::system_clock;

    constexpr uint32_t SELF = 7;
    constexpr uint32_t OTHER = 9;
    constexpr int64_t NOW_NS = 5000000;
    constexpr int KILLED = 42;
    // A contended entry that hands the word to a caller that waits, and answers a poll -KOS_EBUSY.
    constexpr int HAND_OVER = 1;

    int g_answer = 0;
    bool g_killed = false;
    uint32_t g_entries = 0;
    uint32_t g_polls = 0;
    uint32_t g_given_back = 0;
    uint64_t g_limit = 0;
    uintptr_t g_kind = 0;

    kos::Mutex g_a;
    kos::Mutex g_b;
    // g_a's word at the last entry that may wait.
    uint32_t g_a_at_wait = 0;
    kos::Semaphore g_sem;

    // What a guard and std::lock read of a Lockable and a TimedLockable.
    static_assert(std::is_same_v<decltype(g_a.lock()), void>);
    static_assert(std::is_same_v<decltype(g_a.unlock()), void>);
    static_assert(std::is_same_v<decltype(g_a.try_lock()), bool>);
    static_assert(std::is_same_v<decltype(g_a.try_lock_for(1ms)), bool>);
    static_assert(std::is_same_v<decltype(g_a.try_lock_until(steady_clock::now())), bool>);
    static_assert(std::is_same_v<decltype(g_a.try_lock_until(system_clock::now())), bool>);
    static_assert(std::is_same_v<decltype(g_sem.wait()), void>);
    static_assert(std::is_same_v<decltype(g_sem.try_wait()), bool>);
    static_assert(std::is_same_v<decltype(g_sem.wait_for(1ms)), bool>);
    static_assert(std::is_same_v<decltype(g_sem.wait_until(steady_clock::now())), bool>);
    static_assert(sizeof(kos::Mutex) == sizeof(kos_mutex_t));
    static_assert(sizeof(kos::Semaphore) == sizeof(kos_sem_t));

    class KosLocks : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            g_answer = -KOS_ENOSYS;
            g_killed = false;
            g_entries = 0;
            g_polls = 0;
            g_given_back = 0;
            g_a_at_wait = 0;
            g_limit = 0;
            g_kind = 0;
            g_a.native()->word = 0;
            g_b.native()->word = 0;
            g_sem.native()->word = 0;
        }

        // `m` held by another thread, the kernel answering `answer` to whoever waits for it.
        void held(kos::Mutex& m, int answer)
        {
            m.native()->word = OTHER;
            g_answer = answer;
        }
    };

    using KosLocksDeathTest = KosLocks;
    ::testing::KilledBySignal const STOPPED(SIGILL);
}

extern "C" int64_t kickos_monotonic_now(void)
{
    return NOW_NS;
}

namespace
{
    int g_closes = 0;
}

extern "C" int kos_handle_close(kos_cap_t)
{
    g_closes++;
    return 0;
}

extern "C" uint32_t kickos_self_lock_id(void)
{
    return SELF;
}

extern "C" void kos_yield(void)
{
    (void)arch_syscall(KOS_SYS_YIELD, 0, 0, 0, 0, 0);
}

extern "C" uintptr_t arch_syscall(uintptr_t nr, uintptr_t a0, uintptr_t a1, uintptr_t a2,
                                  uintptr_t a3, uintptr_t a4)
{
    if (nr == KOS_SYS_MUTEX_UNLOCK)
    {
        EXPECT_EQ(a1, 1u) << "an unlock of a word no thread waits on entered the kernel";
        g_given_back++;
        *reinterpret_cast<uint32_t*>(a0) = OTHER;
        return 0;
    }
    if (g_killed)
    {
        _Exit(KILLED);
    }
    g_entries++;
    if (nr == KOS_SYS_MUTEX_LOCK)
    {
        g_limit = kos_u64_join(static_cast<uint32_t>(a1), static_cast<uint32_t>(a2));
        g_kind = a3;
        if (g_limit == 0u)
        {
            g_polls++;
        }
        else
        {
            g_a_at_wait = g_a.native()->word;
        }
        if (g_answer == HAND_OVER)
        {
            if (g_limit == 0u)
            {
                return static_cast<uintptr_t>(-KOS_EBUSY);
            }
            *reinterpret_cast<uint32_t*>(a0) = SELF;
            return 0;
        }
    }
    else if (nr == KOS_SYS_WORD_WAIT)
    {
        g_limit = kos_u64_join(static_cast<uint32_t>(a2), static_cast<uint32_t>(a3));
        g_kind = a4;
    }
    else
    {
        ADD_FAILURE() << "syscall " << nr;
    }
    if (g_answer == -KOS_ECANCELED)
    {
        g_killed = true;
    }
    return static_cast<uintptr_t>(g_answer);
}

namespace
{
    TEST_F(KosLocks, the_standard_guards_hold_a_free_mutex_and_give_it_back)
    {
        {
            std::lock_guard<kos::Mutex> lock(g_a);
            EXPECT_EQ(g_a.native()->word, SELF);
        }
        EXPECT_EQ(g_a.native()->word, 0u);
        {
            std::scoped_lock lock(g_a, g_b);
            EXPECT_EQ(g_a.native()->word, SELF);
            EXPECT_EQ(g_b.native()->word, SELF);
        }
        EXPECT_EQ(g_a.native()->word, 0u);
        EXPECT_EQ(g_b.native()->word, 0u);
        EXPECT_EQ(g_entries, 0u);
    }

    TEST_F(KosLocks, a_timed_guard_owns_a_free_mutex_and_gives_it_back)
    {
        {
            std::unique_lock<kos::Mutex> lock(g_a, 10ms);
            EXPECT_TRUE(lock.owns_lock());
        }
        EXPECT_EQ(g_a.native()->word, 0u);
        {
            std::unique_lock<kos::Mutex> lock(g_a, steady_clock::now() + 1h);
            EXPECT_TRUE(lock.owns_lock());
        }
        EXPECT_EQ(g_a.native()->word, 0u);
        {
            std::unique_lock<kos::Mutex> lock(g_a, std::try_to_lock);
            EXPECT_TRUE(lock.owns_lock());
        }
        EXPECT_EQ(g_a.native()->word, 0u);
    }

    TEST_F(KosLocks, a_timed_guard_does_not_own_a_mutex_another_thread_kept)
    {
        held(g_a, -KOS_ETIMEDOUT);
        {
            std::unique_lock<kos::Mutex> lock(g_a, 10ms);
            EXPECT_FALSE(lock.owns_lock());
            EXPECT_EQ(g_limit, static_cast<uint64_t>(NOW_NS + 10000000));
        }
        {
            std::unique_lock<kos::Mutex> lock(g_a, system_clock::time_point(3ms));
            EXPECT_FALSE(lock.owns_lock());
            EXPECT_EQ(g_kind, static_cast<uintptr_t>(KOS_LIMIT_REALTIME));
        }
        g_answer = -KOS_EBUSY;
        {
            std::unique_lock<kos::Mutex> lock(g_a, std::try_to_lock);
            EXPECT_FALSE(lock.owns_lock());
        }
        EXPECT_EQ(g_a.native()->word, OTHER) << "a guard that held nothing unlocked";
    }

    // std::lock gives back what it holds before it waits for the one it could not take.
    TEST_F(KosLocks, lock_takes_two_mutexes_when_the_second_is_held)
    {
        held(g_b, HAND_OVER);
        g_a_at_wait = OTHER;
        std::lock(g_a, g_b);
        EXPECT_EQ(g_polls, 1u);
        EXPECT_EQ(g_entries, 2u) << "one try of the second mutex, then one wait for it";
        EXPECT_EQ(g_a_at_wait, 0u) << "it waited with the first mutex held";
        EXPECT_EQ(g_a.native()->word, SELF);
        EXPECT_EQ(g_b.native()->word, SELF);
        g_a.unlock();
        g_b.unlock();

        held(g_b, -KOS_EBUSY);
        EXPECT_EQ(std::try_lock(g_a, g_b), 1);
        EXPECT_EQ(g_a.native()->word, 0u);
    }

    TEST_F(KosLocks, a_zero_or_negative_duration_is_a_try)
    {
        EXPECT_TRUE(g_a.try_lock_for(0ms));
        g_a.unlock();
        EXPECT_TRUE(g_a.try_lock_for(-1ms));
        g_a.unlock();
        EXPECT_TRUE(g_a.try_lock_until(steady_clock::time_point::min()));
        g_a.unlock();

        held(g_a, -KOS_ETIMEDOUT);
        EXPECT_FALSE(g_a.try_lock_for(0ms));
        EXPECT_LE(g_limit, static_cast<uint64_t>(NOW_NS));
        EXPECT_FALSE(g_a.try_lock_for(-1ms));
        EXPECT_LE(g_limit, static_cast<uint64_t>(NOW_NS));
        EXPECT_FALSE(g_a.try_lock_for(nanoseconds::min()));
        EXPECT_EQ(g_limit, 0u) << "a deadline before the clock's origin";
        EXPECT_FALSE(g_a.try_lock_for(std::chrono::hours{-3000000}));
        EXPECT_EQ(g_limit, 0u);

        EXPECT_FALSE(g_sem.wait_for(0ms));
        EXPECT_FALSE(g_sem.wait_for(nanoseconds::min()));
        g_sem.post();
        EXPECT_TRUE(g_sem.wait_for(-1ms));
    }

    TEST_F(KosLocks, a_duration_too_long_to_count_is_no_limit)
    {
        held(g_a, -KOS_ETIMEDOUT);
        (void)g_a.try_lock_for(std::chrono::hours{3000000});
        EXPECT_EQ(g_limit, KOS_LIMIT_NONE);
        (void)g_a.try_lock_for(nanoseconds::max() - 1ns);
        EXPECT_EQ(g_limit, KOS_LIMIT_NONE);
        (void)g_a.try_lock_for(std::chrono::duration<double>{1e30});
        EXPECT_EQ(g_limit, KOS_LIMIT_NONE);
        (void)g_a.try_lock_until(steady_clock::time_point::max());
        EXPECT_EQ(g_limit, KOS_LIMIT_NONE);
    }

    TEST_F(KosLocks, a_try_of_a_mutex_the_caller_holds_is_false_at_once)
    {
        g_a.lock();
        EXPECT_FALSE(g_a.try_lock());
        EXPECT_FALSE(g_a.try_lock_for(1h));
        EXPECT_EQ(g_entries, 0u);
        g_a.unlock();
        EXPECT_EQ(g_a.native()->word, 0u);
    }

    TEST_F(KosLocks, the_c_calls_answer_the_codes_on_native)
    {
        EXPECT_EQ(kos_mutex_unlock(g_a.native()), -KOS_EPERM);
        g_a.lock();
        EXPECT_EQ(kos_mutex_lock(g_a.native(), KOS_NEVER), -KOS_EDEADLK);
        g_a.unlock();
        held(g_a, -KOS_EOWNERDEAD);
        EXPECT_EQ(kos_mutex_lock(g_a.native(), KOS_POLL), -KOS_EOWNERDEAD);
    }

    TEST_F(KosLocks, a_semaphore_answers_whether_a_unit_was_taken)
    {
        EXPECT_FALSE(g_sem.try_wait());
        g_answer = -KOS_ETIMEDOUT;
        EXPECT_FALSE(g_sem.wait_for(1ms));
        EXPECT_FALSE(g_sem.wait_until(steady_clock::time_point(1h)));
        g_sem.native()->word = 0;
        g_sem.post();
        g_sem.post();
        g_sem.post();
        EXPECT_TRUE(g_sem.try_wait());
        EXPECT_TRUE(g_sem.wait_for(1ms));
        g_sem.wait();
        EXPECT_EQ(g_sem.native()->word, 0u);
    }

    // The std::errc `call` throws, or 0 where it returns.
    template <class Call>
    int thrown_by(Call call)
    {
        try
        {
            call();
        }
        catch (std::system_error const& e)
        {
            return e.code().value();
        }
        return 0;
    }

    int refusal_of(kos::Mutex& m)
    {
        return thrown_by([&m] { m.lock(); });
    }

    TEST_F(KosLocks, a_lock_throws_what_std_mutex_throws)
    {
        g_a.lock();
        EXPECT_EQ(refusal_of(g_a), static_cast<int>(std::errc::resource_deadlock_would_occur));
        held(g_b, -KOS_EDEADLK);
        EXPECT_EQ(refusal_of(g_b), static_cast<int>(std::errc::resource_deadlock_would_occur));
        held(g_b, -KOS_EFAULT);
        EXPECT_EQ(refusal_of(g_b), static_cast<int>(std::errc::bad_address));
        held(g_b, -KOS_EINVAL);
        EXPECT_EQ(refusal_of(g_b), static_cast<int>(std::errc::invalid_argument));
        EXPECT_FALSE(g_b.try_lock_for(1ms));
        EXPECT_EQ(g_given_back, 0u);
    }

    TEST_F(KosLocks, a_dead_holders_mutex_is_refused_and_given_back_dead)
    {
        held(g_a, -KOS_EOWNERDEAD);
        EXPECT_EQ(refusal_of(g_a), static_cast<int>(std::errc::owner_dead));
        EXPECT_EQ(refusal_of(g_a), static_cast<int>(std::errc::owner_dead));
        EXPECT_FALSE(g_a.try_lock());
        EXPECT_FALSE(g_a.try_lock_for(1ms));
        EXPECT_FALSE(g_a.try_lock_until(steady_clock::time_point(1h)));
        EXPECT_FALSE(g_a.try_lock_until(system_clock::time_point(1h)));
        EXPECT_EQ(g_given_back, 6u);
    }

    TEST_F(KosLocks, an_unlock_by_a_thread_that_does_not_hold_it_throws)
    {
        int const not_permitted = static_cast<int>(std::errc::operation_not_permitted);
        EXPECT_EQ(thrown_by([] { g_a.unlock(); }), not_permitted);
        g_a.native()->word = OTHER;
        EXPECT_EQ(thrown_by([] { g_a.unlock(); }), not_permitted);
        EXPECT_EQ(g_a.native()->word, OTHER);
    }

    TEST_F(KosLocksDeathTest, a_refused_wait_or_post_stops)
    {
        g_answer = -KOS_EFAULT;
        EXPECT_EXIT(g_sem.wait(), STOPPED, "");
        EXPECT_FALSE(g_sem.wait_for(1ms));
        g_sem.native()->word = KOS_SEM_COUNT_MAX;
        EXPECT_EXIT(g_sem.post(), STOPPED, "");
    }

    TEST_F(KosLocksDeathTest, a_thread_killed_while_it_waits_ends_there)
    {
        held(g_a, -KOS_ECANCELED);
        ::testing::ExitedWithCode const ended(KILLED);
        EXPECT_EXIT(g_a.lock(), ended, "");
        EXPECT_EXIT((void)g_a.try_lock_for(1ms), ended, "");
        EXPECT_EXIT(g_sem.wait(), ended, "");
        EXPECT_EXIT((void)g_sem.wait_for(1ms), ended, "");
    }

    template <class Cap>
    void a_moved_from_wrapper_names_nothing()
    {
        g_closes = 0;
        {
            Cap first = Cap::adopt(5u);
            Cap second = std::move(first);
            EXPECT_FALSE(first.valid());
            EXPECT_EQ(first.error(), -KOS_EBADF);
            EXPECT_EQ(second.handle(), 5u);
            EXPECT_EQ(second.error(), 0);

            Cap third = Cap::adopt(6u);
            third = std::move(second);
            EXPECT_EQ(g_closes, 1) << "the capability the assignment replaced";
            EXPECT_EQ(second.error(), -KOS_EBADF);
            EXPECT_EQ(third.handle(), 5u);
        }
        EXPECT_EQ(g_closes, 2) << "the moved capability closes once";
    }

    TEST(KosOwnedCap, a_moved_from_irq_names_nothing)
    {
        a_moved_from_wrapper_names_nothing<kos::Irq>();
    }

    TEST(KosOwnedCap, a_moved_from_notification_names_nothing)
    {
        a_moved_from_wrapper_names_nothing<kos::Notification>();
    }
}
