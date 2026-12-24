// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The mutex word: where it may live, what the kernel's contended entry takes from it, and the
// waits a removed mapping ends; and the condition variable on the plain word pair.

#include "selftest.h"

namespace selftest
{
    namespace
    {
        constexpr int32_t WORD_UNSET = -99;
        // How many times a kill staging restages: above one kernel core the kill can land before
        // the park, ending the worker at the wait's entry, which is a staging that did not take.
        constexpr int WORD_STAGE_TRIES = 8;

        uint32_t word_pin()
        {
#if KICKOS_KERNEL_CORES > 1
            return TAP_PIN_CORE;
#else
            return 0;
#endif
        }

        // Ordered against a pinned main by priority alone, through `windows`.
        kos::thread::Handle word_spawn(void (*entry)(void*), void* arg, char const* name,
                                       uint8_t prio, kos_cap_grant const* caps, uint8_t count,
                                       kos_window const* windows = nullptr,
                                       uint16_t window_count = 0)
        {
            return kos::thread::create(entry, arg, name, prio, KOS_POLICY_FIFO, 0ns, nullptr, 0,
                                       windows, window_count, caps, count, 0, nullptr, word_pin());
        }

        void word_witness(void*) {}

        // True once every thread above TAP_PRIO_AFTER on main's core has parked or ended: a
        // witness below them and below main runs only then.
        bool word_parked()
        {
            kos::thread::Handle w = word_spawn(word_witness, nullptr, "wordw", TAP_PRIO_AFTER,
                                               nullptr, 0);
            if (not w.valid())
            {
                return false;
            }
            return thread_end(&w) == 0;
        }

#if KICKOS_HAVE_ASPACE
        kos_mutex_t* word_at(uintptr_t va)
        {
            return reinterpret_cast<kos_mutex_t*>(va);
        }
#endif
    }

    // --- A static word contended parks ------------------------------------------------------
    // App statics are writable by every thread of main's task on every board, the sim's host
    // image and a flat board's image included, so the contended entry admits the word.
    kos_mutex_t g_wsp_m = KOS_MUTEX_INIT;
    Atomic<int32_t, Order::RELAXED> g_wsp_rc{WORD_UNSET};
    void wsp_contender(void*)
    {
        int32_t const rc = kos_mutex_lock(&g_wsp_m, after_us(STALL_TOLERANT_US));
        g_wsp_rc = rc;
        if (rc == 0)
        {
            (void)kos_mutex_unlock(&g_wsp_m);
        }
    }
    void t_mutex_static_parks()
    {
        TAP_ASK(.workers = 2);
        g_wsp_m.word = 0;
        g_wsp_rc = WORD_UNSET;
        kos::thread::Handle c;
        ArmHold hold;
        TAP_HOLD(hold.owned(&g_wsp_m) and hold.thread(&c));
        TAP_CHECK(kos_mutex_lock(&g_wsp_m, KOS_POLL) == 0);
        c = word_spawn(wsp_contender, nullptr, "wspC", TAP_PRIO_PARKS, nullptr, 0);
        TAP_CHECK(c.valid() and word_parked());
        int32_t const before = g_wsp_rc;
        TAP_CHECK(kos_mutex_unlock(&g_wsp_m) == 0);
        TAP_CHECK(hold.joined());
        TAP_CHECK(before == WORD_UNSET);
        TAP_CHECK(g_wsp_rc == 0);
        TAP_CHECK(g_wsp_m.word == 0);
    }

    // Nothing posts it: a wait on it ends only by a cancel or a death.
    kos_sem_t g_word_park = KOS_SEM_INIT(0);

    // --- An uncontended lock, unlock, post and wait is no death point -------------------------
    // A thread a kill broke out of its park takes and gives back a free mutex word, and posts a
    // unit to a semaphore word and takes it back, with no kernel entry; it dies at the syscall
    // after.
    kos_mutex_t g_wkp_m = KOS_MUTEX_INIT;
    kos_sem_t g_wkp_sem = KOS_SEM_INIT(0);
    Atomic<int32_t, Order::RELAXED> g_wkp_wait{WORD_UNSET};
    Atomic<int32_t, Order::RELAXED> g_wkp_locked{WORD_UNSET};
    Atomic<int32_t, Order::RELAXED> g_wkp_unlocked{WORD_UNSET};
    Atomic<int32_t, Order::RELAXED> g_wkp_posted{WORD_UNSET};
    Atomic<int32_t, Order::RELAXED> g_wkp_taken{WORD_UNSET};
    void wkp_worker(void*)
    {
        kos_sem_post(&g_done);
        g_wkp_wait = kos_sem_wait(&g_word_park, KOS_NEVER);
        g_wkp_locked = kos_mutex_lock(&g_wkp_m, KOS_NEVER);
        g_wkp_unlocked = kos_mutex_unlock(&g_wkp_m);
        g_wkp_posted = kos_sem_post(&g_wkp_sem);
        g_wkp_taken = kos_sem_wait(&g_wkp_sem, KOS_NEVER);
        kos_exit(0); // the death point
    }
    void t_mutex_kill_pending()
    {
        TAP_ASK(.workers = 1);
        kos::thread::Handle killed;
        ArmHold hold;
        TAP_HOLD(hold.thread(&killed));
        TAP_CHECK(kos_sem_init(&g_word_park, 0) == 0);
        g_wkp_m.word = 0;
        g_wkp_wait = WORD_UNSET;
        for (int attempt = 0; attempt < WORD_STAGE_TRIES and g_wkp_wait != -KOS_ECANCELED;
             attempt++)
        {
            g_wkp_locked = WORD_UNSET;
            g_wkp_unlocked = WORD_UNSET;
            g_wkp_posted = WORD_UNSET;
            g_wkp_taken = WORD_UNSET;
            TAP_CHECK(kos_sem_init(&g_wkp_sem, 0) == 0);
            killed = kos::thread::create_caps(wkp_worker, nullptr, "wkpk", 10, nullptr, 0);
            TAP_CHECK(killed.valid());
            TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
            TAP_CHECK(killed.cancel(KOS_CANCEL_KILL) == 0);
            TAP_CHECK(thread_end(&killed) == 0);
        }
        if (g_wkp_wait != -KOS_ECANCELED)
        {
            TAP_SKIP_VACUOUS("the park was never reached in %d stagings", WORD_STAGE_TRIES);
            return;
        }
        TAP_CHECK(g_wkp_locked == 0);
        TAP_CHECK(g_wkp_unlocked == 0);
        TAP_CHECK(g_wkp_m.word == 0);
        TAP_CHECK(g_wkp_posted == 0);
        TAP_CHECK(g_wkp_taken == 0);
        TAP_CHECK(g_wkp_sem.word == 0);
    }

    // --- A killed thread's post hands its unit over -------------------------------------------
    // The poster takes the only unit, then parks; a peer parks on the empty word. Woken by a
    // kill, the poster posts: the post enters the kernel to hand the unit to the peer, and that
    // entry is no death point. The poster dies at its next entry.
    kos_sem_t g_wkh_sem = KOS_SEM_INIT(1);
    Atomic<int32_t, Order::RELAXED> g_wkh_took{WORD_UNSET};
    Atomic<int32_t, Order::RELAXED> g_wkh_wait{WORD_UNSET};
    Atomic<int32_t, Order::RELAXED> g_wkh_posted{WORD_UNSET};
    Atomic<int32_t, Order::RELAXED> g_wkh_peer{WORD_UNSET};
    void wkh_poster(void*)
    {
        g_wkh_took = kos_sem_wait(&g_wkh_sem, KOS_POLL);
        kos_sem_post(&g_done);
        g_wkh_wait = kos_sem_wait(&g_word_park, KOS_NEVER);
        g_wkh_posted = kos_sem_post(&g_wkh_sem);
        kos_exit(0); // the death point
    }
    void wkh_peer(void*)
    {
        g_wkh_peer = kos_sem_wait(&g_wkh_sem, after_us(STALL_TOLERANT_US));
    }
    void t_sem_killed_poster()
    {
        // The poster, the peer, and word_parked's witness beside them.
        TAP_ASK(.workers = 3);
        kos::thread::Handle poster;
        kos::thread::Handle peer;
        ArmHold hold;
        TAP_HOLD(hold.thread(&poster) and hold.thread(&peer));
        TAP_CHECK(kos_sem_init(&g_word_park, 0) == 0);
        TAP_CHECK(kos_sem_init(&g_wkh_sem, 1) == 0);
        g_wkh_took = WORD_UNSET;
        g_wkh_wait = WORD_UNSET;
        g_wkh_posted = WORD_UNSET;
        g_wkh_peer = WORD_UNSET;
        poster = word_spawn(wkh_poster, nullptr, "wkhP", TAP_PRIO_PARKS, nullptr, 0);
        TAP_CHECK(poster.valid());
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
        TAP_CHECK(g_wkh_took == 0);
        peer = word_spawn(wkh_peer, nullptr, "wkhQ", TAP_PRIO_PARKS, nullptr, 0);
        TAP_CHECK(peer.valid() and word_parked());
        uint32_t const contended = g_wkh_sem.word;
        TAP_CHECK(poster.cancel(KOS_CANCEL_KILL) == 0);
        TAP_CHECK(hold.joined());
        tap::diag("killed poster: word 0x%x before, park %ld, post %ld, peer %ld",
                  static_cast<unsigned>(contended), static_cast<long>(g_wkh_wait.load()),
                  static_cast<long>(g_wkh_posted.load()), static_cast<long>(g_wkh_peer.load()));
        TAP_CHECK(contended == KOS_WORD_WAITERS);
        TAP_CHECK(g_wkh_wait == -KOS_ECANCELED);
        TAP_CHECK(g_wkh_posted == 0);
        TAP_CHECK(g_wkh_peer == 0);
        TAP_CHECK(g_wkh_sem.word == 0);
    }

    // --- A holder slain holding a word nobody waited on -------------------------------------
    // Its id stays in the word. The next take answers the death once, and a thread now holding
    // the dead holder's slot, at a new generation, does not stand in for it.
    kos_mutex_t g_wsh_m = KOS_MUTEX_INIT;
    kos_sem_t g_wsh_park = KOS_SEM_INIT(0);
    void wsh_holder(void*)
    {
        (void)kos_mutex_lock(&g_wsh_m, KOS_NEVER);
        kos_sem_post(&g_done);
        (void)kos_sem_wait(&g_wsh_park, KOS_NEVER);
    }
    void wsh_reuser(void*)
    {
        (void)kos_sem_wait(&g_wsh_park, KOS_NEVER);
    }
    void t_mutex_slain_holder()
    {
        TAP_ASK(.workers = 2);
        kos::thread::Handle holder;
        kos::thread::Handle reuser;
        g_wsh_m.word = 0;
        ArmHold hold;
        TAP_HOLD(hold.owned(&g_wsh_m) and hold.thread(&holder) and hold.thread(&reuser));
        TAP_CHECK(kos_sem_init(&g_wsh_park, 0) == 0);
        holder = kos::thread::create_caps(wsh_holder, nullptr, "wshH", 10, nullptr, 0);
        TAP_CHECK(holder.valid());
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
        kos_thread_t const dead = holder.id();
        TAP_CHECK(holder.cancel(KOS_CANCEL_SLAY) == 0);
        TAP_CHECK(holder.join_for(std::chrono::microseconds{STALL_TOLERANT_US}) == 0);
        holder = kos::thread::Handle();
        // The lowest exited slot is the one the slay just emptied.
        reuser = kos::thread::create_caps(wsh_reuser, nullptr, "wshR", 10, nullptr, 0);
        TAP_CHECK(reuser.valid());
        bool const reused = (reuser.id() & 0xFFFFu) == (dead & 0xFFFFu);
        int const first = kos_mutex_lock(&g_wsh_m, KOS_POLL);
        int const unlocked = kos_mutex_unlock(&g_wsh_m);
        int const second = kos_mutex_lock(&g_wsh_m, KOS_POLL);
        int const released = kos_mutex_unlock(&g_wsh_m);
        kos_sem_post(&g_wsh_park);
        TAP_CHECK(hold.joined());
        tap::diag("slain holder: slot reused %d, first take %d, second %d",
                  static_cast<int>(reused), first, second);
        TAP_CHECK(first == -KOS_EOWNERDEAD);
        TAP_CHECK(unlocked == 0);
        TAP_CHECK(second == 0);
        TAP_CHECK(released == 0);
        TAP_CHECK(g_wsh_m.word == 0);
        TAP_SKIP_UNLESS(reused, "the slain holder's slot went to no new thread");
    }

    // --- A dead holder's mutex given back unrepaired ----------------------------------------
    // Two threads wait through std::mutex's take when the holder is slain: each is told in its
    // turn, holding nothing, and so is main after them, until main repairs through the C call.
    kos_mutex_t g_wdt_m = KOS_MUTEX_INIT;
    kos_sem_t g_wdt_park = KOS_SEM_INIT(0);
    constexpr int WDT_WAITERS = 2;
    constexpr uint32_t WDT_PARK_US = 5000;
    Atomic<int32_t, Order::RELAXED> g_wdt_rc[WDT_WAITERS];
    void wdt_holder(void*)
    {
        (void)kos_mutex_lock(&g_wdt_m, KOS_NEVER);
        kos_sem_post(&g_done);
        (void)kos_sem_wait(&g_wdt_park, KOS_NEVER);
    }
    void wdt_waiter(void* arg)
    {
        kos_sem_post(&g_done);
        g_wdt_rc[reinterpret_cast<uintptr_t>(arg)] =
            kickos_mutex_take(&g_wdt_m, KOS_NEVER.ns, KOS_LIMIT_MONOTONIC);
    }
    void t_mutex_dead_told()
    {
        TAP_ASK(.workers = 3);
        kos::thread::Handle holder;
        kos::thread::Handle waiters[WDT_WAITERS];
        g_wdt_m.word = 0;
        ArmHold hold;
        TAP_HOLD(hold.owned(&g_wdt_m) and hold.thread(&holder) and hold.thread(&waiters[0])
                 and hold.thread(&waiters[1]));
        TAP_CHECK(kos_sem_init(&g_wdt_park, 0) == 0);
        holder = kos::thread::create_caps(wdt_holder, nullptr, "wdtH", 10, nullptr, 0);
        TAP_CHECK(holder.valid());
        TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
        for (int i = 0; i < WDT_WAITERS; i++)
        {
            g_wdt_rc[i] = WORD_UNSET;
            waiters[i] = kos::thread::create_caps(
                wdt_waiter, reinterpret_cast<void*>(static_cast<uintptr_t>(i)), "wdtW", 11, nullptr, 0);
            TAP_CHECK(waiters[i].valid());
            TAP_CHECK(kos_sem_wait(&g_done, after_us(STALL_TOLERANT_US)) == 0);
        }
        kos::sleep_for(std::chrono::microseconds{WDT_PARK_US});
        uint32_t const contended = __atomic_load_n(&g_wdt_m.word, __ATOMIC_RELAXED);
        TAP_CHECK(holder.cancel(KOS_CANCEL_SLAY) == 0);
        TAP_CHECK(hold.joined());
        int const later = kickos_mutex_take(&g_wdt_m, KOS_NEVER.ns, KOS_LIMIT_MONOTONIC);
        int const tried = kickos_mutex_take(&g_wdt_m, KOS_POLL.ns, KOS_LIMIT_MONOTONIC);
        int const repairing = kos_mutex_lock(&g_wdt_m, KOS_NEVER);
        int const unlocked = kos_mutex_unlock(&g_wdt_m);
        int const after = kickos_mutex_take(&g_wdt_m, KOS_NEVER.ns, KOS_LIMIT_MONOTONIC);
        int const released = kos_mutex_unlock(&g_wdt_m);
        tap::diag("dead told: word 0x%x, waiters %ld %ld, later %d, try %d, repair %d, after %d",
                  static_cast<unsigned>(contended), static_cast<long>(g_wdt_rc[0].load()),
                  static_cast<long>(g_wdt_rc[1].load()), later, tried, repairing, after);
        TAP_CHECK((contended & KOS_WORD_WAITERS) != 0);
        TAP_CHECK(g_wdt_rc[0] == -KOS_EOWNERDEAD and g_wdt_rc[1] == -KOS_EOWNERDEAD);
        TAP_CHECK(later == -KOS_EOWNERDEAD and tried == -KOS_EOWNERDEAD);
        TAP_CHECK(repairing == -KOS_EOWNERDEAD and unlocked == 0);
        TAP_CHECK(after == 0 and released == 0);
        TAP_CHECK(g_wdt_m.word == 0);
    }

    // --- A condition variable ---------------------------------------------------------------
    // Waiters above main park in the wait; main then sets the predicate under the mutex and
    // signals or broadcasts, so each waiter takes the mutex back from main.
    constexpr int CV_WAITERS = 3;
    constexpr int32_t CV_NOT_HELD = -98;
    constexpr uint32_t CV_TIMEOUT_US = 20000;
    kos_cond_t g_cv = KOS_COND_INIT;
    kos_mutex_t g_cv_m = KOS_MUTEX_INIT;
    // Written under g_cv_m.
    uint32_t g_cv_go = 0;
    Atomic<int32_t, Order::RELAXED> g_cv_rc[CV_WAITERS];

    void cv_reset()
    {
        g_cv = KOS_COND_INIT;
        g_cv_m = KOS_MUTEX_INIT;
        g_cv_go = 0;
        for (int i = 0; i < CV_WAITERS; i++)
        {
            g_cv_rc[i] = WORD_UNSET;
        }
    }

    void* cv_arg(int i)
    {
        return reinterpret_cast<void*>(static_cast<uintptr_t>(i));
    }

    void cv_waiter(void* arg)
    {
        uintptr_t const me = reinterpret_cast<uintptr_t>(arg);
        int32_t rc = kos_mutex_lock(&g_cv_m, KOS_NEVER);
        while (rc == 0 and g_cv_go == 0)
        {
            rc = kos_cond_wait(&g_cv, &g_cv_m, after_us(STALL_TOLERANT_US));
        }
        if ((g_cv_m.word & ~KOS_WORD_WAITERS) != kickos_self_lock_id())
        {
            rc = CV_NOT_HELD;
        }
        else
        {
            (void)kos_mutex_unlock(&g_cv_m);
        }
        g_cv_rc[me] = rc;
    }

    // Under the mutex, so the woken waiters retake it from main.
    void cv_release(bool all)
    {
        TAP_CHECK(kos_mutex_lock(&g_cv_m, KOS_POLL) == 0);
        g_cv_go = 1;
        if (all)
        {
            TAP_CHECK(kos_cond_broadcast(&g_cv) == 0);
        }
        else
        {
            TAP_CHECK(kos_cond_signal(&g_cv) == 0);
        }
        TAP_CHECK(kos_mutex_unlock(&g_cv_m) == 0);
    }

    void t_cond_signal_wakes()
    {
        TAP_ASK(.workers = 2);
        cv_reset();
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.thread(&w));
        w = word_spawn(cv_waiter, cv_arg(0), "cvS", TAP_PRIO_PARKS, nullptr, 0);
        TAP_CHECK(w.valid() and word_parked());
        uint32_t const parked = g_cv.word;
        cv_release(false);
        TAP_CHECK(hold.joined());
        tap::diag("signal: word 0x%x parked, waiter %ld", static_cast<unsigned>(parked),
                  static_cast<long>(g_cv_rc[0].load()));
        TAP_CHECK(parked == KOS_WORD_WAITERS);
        TAP_CHECK(g_cv_rc[0] == 0);
        TAP_CHECK(g_cv.word == 1u);
        TAP_CHECK(g_cv_m.word == 0);
    }

    void t_cond_broadcast_all()
    {
        TAP_ASK(.workers = 4);
        cv_reset();
        kos::thread::Handle w[CV_WAITERS];
        ArmHold hold;
        TAP_HOLD(hold.thread(&w[0]) and hold.thread(&w[1]) and hold.thread(&w[2]));
        for (int i = 0; i < CV_WAITERS; i++)
        {
            w[i] = word_spawn(cv_waiter, cv_arg(i), "cvB", TAP_PRIO_PARKS, nullptr, 0);
            TAP_CHECK(w[i].valid());
        }
        TAP_CHECK(word_parked());
        uint32_t const parked = g_cv.word;
        cv_release(true);
        TAP_CHECK(hold.joined());
        tap::diag("broadcast: word 0x%x parked, waiters %ld %ld %ld",
                  static_cast<unsigned>(parked), static_cast<long>(g_cv_rc[0].load()),
                  static_cast<long>(g_cv_rc[1].load()), static_cast<long>(g_cv_rc[2].load()));
        TAP_CHECK(parked == KOS_WORD_WAITERS);
        for (int i = 0; i < CV_WAITERS; i++)
        {
            TAP_CHECK(g_cv_rc[i] == 0);
        }
        TAP_CHECK(g_cv.word == 1u);
    }

    // The expired waiter leaves its bit set for the next signal to clear.
    void t_cond_timed_wait()
    {
        cv_reset();
        TAP_CHECK(kos_cond_wait(&g_cv, &g_cv_m, KOS_POLL) == -KOS_EPERM);
        TAP_CHECK(kos_mutex_lock(&g_cv_m, KOS_POLL) == 0);
        kos_monotonic_t const t0 = kos_monotonic_now();
        int const rc = kos_cond_wait(&g_cv, &g_cv_m, after_us(CV_TIMEOUT_US));
        uint64_t const waited_us = kos_between(t0, kos_monotonic_now()).ns / 1000u;
        uint32_t const holder = g_cv_m.word;
        TAP_CHECK(kos_mutex_unlock(&g_cv_m) == 0);
        uint32_t const left = g_cv.word;
        TAP_CHECK(kos_cond_signal(&g_cv) == 0);
        tap::diag("timed wait: %d after %lu us, word 0x%x", rc, static_cast<unsigned long>(waited_us),
                  static_cast<unsigned>(left));
        TAP_CHECK(rc == -KOS_ETIMEDOUT);
        TAP_CHECK(waited_us >= CV_TIMEOUT_US);
        TAP_CHECK(waited_us < STALL_TOLERANT_US);
        TAP_CHECK(holder == kickos_self_lock_id());
        TAP_CHECK(left == KOS_WORD_WAITERS);
        TAP_CHECK(g_cv.word == 1u);
    }

    // The killed waiter dies at its re-take's entry, never holding the mutex, and a later
    // waiter on the same condition is signalled as usual.
    void cv_killed(void*)
    {
        (void)kos_mutex_lock(&g_cv_m, KOS_NEVER);
        g_cv_rc[0] = kos_cond_wait(&g_cv, &g_cv_m, KOS_NEVER);
        kos_exit(0);
    }
    void t_cond_killed_waiter()
    {
        TAP_ASK(.workers = 2);
        cv_reset();
        kos::thread::Handle k;
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.thread(&k) and hold.thread(&w));
        k = word_spawn(cv_killed, nullptr, "cvK", TAP_PRIO_PARKS, nullptr, 0);
        TAP_CHECK(k.valid() and word_parked());
        uint32_t const parked = g_cv.word;
        TAP_CHECK(k.cancel(KOS_CANCEL_KILL) == 0);
        TAP_CHECK(k.join_for(std::chrono::microseconds{STALL_TOLERANT_US}) == 0);
        uint32_t const left = g_cv_m.word;
        w = word_spawn(cv_waiter, cv_arg(1), "cvW", TAP_PRIO_PARKS, nullptr, 0);
        TAP_CHECK(w.valid() and word_parked());
        cv_release(false);
        TAP_CHECK(hold.joined());
        tap::diag("killed waiter: word 0x%x parked, mutex 0x%x after, killed %ld, next %ld",
                  static_cast<unsigned>(parked), static_cast<unsigned>(left),
                  static_cast<long>(g_cv_rc[0].load()), static_cast<long>(g_cv_rc[1].load()));
        TAP_CHECK(parked == KOS_WORD_WAITERS);
        TAP_CHECK(g_cv_rc[0] == WORD_UNSET);
        TAP_CHECK(left == 0);
        TAP_CHECK(g_cv_rc[1] == 0);
        TAP_CHECK(g_cv.word == 1u);
    }

#if KICKOS_MEMORY_ENFORCED
    // --- A forged holder in memory only main's task reaches ----------------------------------
    // The word names a live thread of another task, which cannot write main's block: the
    // kernel takes the id for a dead holder's, and boosts nobody. A worker of main's task takes
    // the lock, so its grant of the block dies with it and no descriptor of main's outlives the
    // arm.
    constexpr uint32_t WFO_WAIT_US = 500000;
#if KICKOS_SELFTEST_PEER
    int wfo_victim() // caps: E(SIGNAL)@0, its release N(WAIT)@1
    {
        peer_seat(TAP_PRIO_PARKS, word_pin());
        uint32_t const id = kickos_self_lock_id();
        (void)kos_send(child_cap(0), &id, sizeof(id), KOS_NEVER);
        peer_park(child_cap(1));
        return 0;
    }
#endif
    struct WfoTake
    {
        kos_mutex_t* m;
        uint32_t id;
        int32_t granted;
        int rc;
        uint64_t took_us;
        int unlocked;
        uint32_t left;
    };
    WfoTake g_wfo = {};
    void wfo_taker(void*)
    {
        g_wfo.granted = st_self_grant(g_wfo.m, 64, 0);
        if (g_wfo.granted != 0)
        {
            return;
        }
        g_wfo.m->word = g_wfo.id;
        kos_monotonic_t const t0 = kos_monotonic_now();
        g_wfo.rc = kos_mutex_lock(g_wfo.m, after_us(WFO_WAIT_US));
        g_wfo.took_us = kos_between(t0, kos_monotonic_now()).ns / 1000u;
        g_wfo.unlocked = kos_mutex_unlock(g_wfo.m);
        g_wfo.left = g_wfo.m->word;
    }
    void t_mutex_forged_foreign()
    {
        TAP_ASK(.workers = 2, .tasks = 1, .endpoints = 1, .notifies = 1);
        void* const blk = st_ram<WFO_RAM, 0>();
        TAP_CHECK(blk != nullptr);
#if KICKOS_HAVE_ASPACE
        // A worker's transient stack can share the block's leaf table, which its grant keeps.
        TAP_CHECK(st_self_grant(blk, 64, 0) == 0);
#endif
        kos_cap_t ep = KOS_CAP_NONE;
        kos_cap_t park = KOS_CAP_NONE;
        kos_task_t t = KOS_TASK_NONE;
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.cap(&ep) and hold.cap(&park) and hold.task(&t) and hold.thread(&w));
        TAP_CHECK(kos_endpoint_create(&ep) == 0 and kos_notify_create(&park) == 0);
        kos_cap_grant const caps[2] = {{ep, KOS_CAP_SIGNAL}, {park, KOS_CAP_WAIT}};
        TAP_CHECK(PeerRun("wfo").caps(caps, 2).start(&t) == 0);
        uint32_t id = 0;
        TAP_CHECK(report_await(ep, &id, sizeof(id)));
        TAP_CHECK(id != 0);
        g_wfo = {static_cast<kos_mutex_t*>(blk), id, -1, WORD_UNSET, 0, -1, 1u};
        w = kos::thread::create_caps(wfo_taker, nullptr, "wfoT", TAP_PRIO_PARKS, nullptr, 0,
                                     KOS_POLICY_FIFO, 0ns, KOS_AUTH_MEMORY, nullptr, nullptr, 0,
                                     word_pin());
        TAP_CHECK(w.valid());
        TAP_CHECK(hold.joined());
        (void)kos_notify(park);
        TAP_CHECK(g_wfo.granted == 0);
        TAP_CHECK(g_wfo.rc == -KOS_EOWNERDEAD);
        // No park, so no boost: the answer came before the deadline it would have waited out.
        TAP_CHECK(g_wfo.took_us < WFO_WAIT_US);
        TAP_CHECK(g_wfo.unlocked == 0 and g_wfo.left == 0);
    }
#endif

#if KICKOS_HAVE_ASPACE
    // --- A word on a worker's stack, shared with its siblings ---------------------------------
    // A stack the kernel allocated is mapped task-wide and never granted. Its owner holds a word
    // on it while main waits, then waits on it while main holds it.
    kos_mutex_t* volatile g_wst_word = nullptr;
    Atomic<int32_t, Order::RELAXED> g_wst_released{0};
    Atomic<int32_t, Order::RELAXED> g_wst_rc{WORD_UNSET};
    Atomic<int32_t, Order::RELAXED> g_wst_main_out{0};
    constexpr uint64_t WST_POLL_NS = 1000000ull;
    void wst_owner(void*)
    {
        kos_mutex_t on_stack = KOS_MUTEX_INIT;
        if (kos_mutex_lock(&on_stack, KOS_POLL) != 0)
        {
            return;
        }
        g_wst_word = &on_stack;
        while ((__atomic_load_n(&on_stack.word, __ATOMIC_RELAXED) & KOS_WORD_WAITERS) == 0)
        {
            kos_sleep_for(kos_ns(WST_POLL_NS));
        }
        g_wst_released = 1;
        (void)kos_mutex_unlock(&on_stack);
        // Handed to main, which runs below this thread: this waits on main.
        int32_t const rc = kos_mutex_lock(&on_stack, after_us(STALL_TOLERANT_US));
        g_wst_rc = rc;
        if (rc == 0)
        {
            (void)kos_mutex_unlock(&on_stack);
        }
        // main still reaches the word: this frame must outlive it.
        while (g_wst_main_out == 0)
        {
            kos_sleep_for(kos_ns(WST_POLL_NS));
        }
        g_wst_word = nullptr;
    }
    void t_mutex_stack_word()
    {
        TAP_ASK(.workers = 3);
        g_wst_word = nullptr;
        g_wst_released = 0;
        g_wst_rc = WORD_UNSET;
        g_wst_main_out = 0;
        kos::thread::Handle w;
        ArmHold hold;
        TAP_HOLD(hold.thread(&w));
        w = word_spawn(wst_owner, nullptr, "wstO", TAP_PRIO_PARKS, nullptr, 0);
        TAP_CHECK(w.valid() and word_parked());
        kos_mutex_t* const m = g_wst_word;
        TAP_CHECK(m != nullptr);
        int const took = kos_mutex_lock(m, after_us(STALL_TOLERANT_US));
        int32_t const released = g_wst_released;
        bool const owner_waits = word_parked();
        int32_t const before = g_wst_rc;
        int const gave = kos_mutex_unlock(m);
        g_wst_main_out = 1;
        TAP_CHECK(hold.joined());
        TAP_CHECK(took == 0 and released == 1); // main waited on the owner's stack word
        TAP_CHECK(owner_waits and before == WORD_UNSET and gave == 0);
        TAP_CHECK(g_wst_rc == 0); // and the owner waited on main
    }

    // What a thread of another task saw of a word it reached through a memory window.
    struct WordRep
    {
        int32_t rc;
        uint32_t id;
        uintptr_t base;
    };
    // Reaches the word at `base`, 0 for none, and reports, unlocking what it took.
    void word_take_at(kos_cap_t ep, uintptr_t base, kos_monotonic_t until, uint32_t forge)
    {
        WordRep rep = {WORD_UNSET, kickos_self_lock_id(), base};
        if (base != 0)
        {
            kos_mutex_t* const m = word_at(base);
            if (forge != 0)
            {
                m->word = forge;
            }
            rep.rc = kos_mutex_lock(m, until);
            if (rep.rc == 0 or rep.rc == -KOS_EOWNERDEAD)
            {
                (void)kos_mutex_unlock(m);
            }
        }
        (void)kos_send(ep, &rep, sizeof(rep), KOS_NEVER);
    }
    // word_take_at the first window's base.
    void word_window_take(kos_cap_t ep, kos_monotonic_t until, uint32_t forge)
    {
        kos_window at = {};
        if (kos_window_get(0, &at) != 0)
        {
            at.base = 0;
        }
        word_take_at(ep, at.base, until, forge);
    }

    // --- One word through a parent's reservation and a child's window ------------------------
    // The window sits at a kernel-chosen address in the child's space, and the two addresses
    // name one word: the child waits on the parent and is handed it.
#if KICKOS_SELFTEST_PEER
    int wwi_child() // caps: E(SIGNAL)@0
    {
        peer_seat(TAP_PRIO_PARKS, word_pin());
        uint32_t const seated = 1;
        (void)kos_send(child_cap(0), &seated, sizeof(seated), KOS_NEVER);
        word_window_take(child_cap(0), after_us(STALL_TOLERANT_US), 0);
        return 0;
    }
#endif
    void t_mutex_window_shared()
    {
        TAP_ASK(.workers = 2, .tasks = 1, .endpoints = 1);
        size_t const g = arena_granule();
        void* const blk = st_ram<WWI_RAM, 0>();
        TAP_CHECK(blk != nullptr and g != 0);
        TAP_CHECK(st_self_grant(blk, g, 0) == 0);
        kos_mutex_t* const m = static_cast<kos_mutex_t*>(blk);
        m->word = 0;
        kos_cap_t ep = KOS_CAP_NONE;
        kos_task_t t = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.owned(m) and hold.cap(&ep) and hold.task(&t));
        TAP_CHECK(kos_endpoint_create(&ep) == 0);
        TAP_CHECK(kos_mutex_lock(m, KOS_POLL) == 0);
        kos_window const w = {reinterpret_cast<uintptr_t>(blk), static_cast<uint32_t>(g),
                              KOS_WINDOW_MEMORY, 0};
        kos_cap_grant const caps[1] = {{ep, KOS_CAP_SIGNAL}};
        TAP_CHECK(PeerRun("wwi").caps(caps, 1).windows(&w, 1).start(&t) == 0);
        uint32_t seated = 0;
        TAP_CHECK(report_await(ep, &seated, sizeof(seated)) and word_parked());
        // The child is parked on the word, so this unlock hands it over.
        int const unlocked = kos_mutex_unlock(m);
        WordRep rep = {WORD_UNSET, 0, 0};
        TAP_CHECK(report_await(ep, &rep, sizeof(rep)));
        TAP_CHECK(peer_dead_status(t) == 0);
        tap::diag("window word: main 0x%lx, child 0x%lx, child's take %ld",
                  static_cast<unsigned long>(reinterpret_cast<uintptr_t>(blk)),
                  static_cast<unsigned long>(rep.base), static_cast<long>(rep.rc));
        TAP_CHECK(rep.base != 0 and rep.base != reinterpret_cast<uintptr_t>(blk));
        TAP_CHECK(unlocked == 0);
        TAP_CHECK(rep.rc == 0);
        TAP_CHECK(m->word == 0);
    }

    // --- One frame run mapped at two addresses, a waiter through each ------------------------
    constexpr uint32_t WFA_WAIT_US = 1000000;
    uintptr_t g_wfa_va[2] = {0, 0};
    Atomic<int32_t, Order::RELAXED> g_wfa_rc0{WORD_UNSET};
    Atomic<int32_t, Order::RELAXED> g_wfa_rc1{WORD_UNSET};
    void wfa_waiter(void* arg)
    {
        uintptr_t const i = reinterpret_cast<uintptr_t>(arg);
        kos_mutex_t* const m = word_at(g_wfa_va[i]);
        int32_t const rc = kos_mutex_lock(m, after_us(WFA_WAIT_US));
        if (rc == 0)
        {
            (void)kos_mutex_unlock(m);
        }
        if (i == 0)
        {
            g_wfa_rc0 = rc;
        }
        else
        {
            g_wfa_rc1 = rc;
        }
    }
    void t_mutex_frame_two_addresses()
    {
        TAP_ASK(.workers = 3);
        size_t const g = ASPACE_GRANULE;
        kos_cap_t frame = KOS_CAP_NONE;
        kos_cap_t space = KOS_CAP_NONE;
        kos_cap_t spot = KOS_CAP_NONE;
        uintptr_t va = 0;
        kos::thread::Handle w0;
        kos::thread::Handle w1;
        g_wfa_rc0 = WORD_UNSET;
        g_wfa_rc1 = WORD_UNSET;
        ArmHold hold;
        TAP_HOLD(hold.mapped(&frame, &space, &va) and hold.cap(&spot) and hold.thread(&w0)
                 and hold.thread(&w1));
        TAP_CHECK(kos_frame_create(g, &frame) == 0 and kos_aspace_self(&space) == 0);
        // A second run held unmapped keeps its own address free for the second mapping.
        TAP_CHECK(kos_frame_create(g, &spot) == 0);
        uintptr_t second = 0;
        TAP_CHECK(kos_frame_map(spot, space, &second, 0) == 0
                  and kos_frame_unmap(spot, space, second) == 0);
        TAP_CHECK(kos_frame_map(frame, space, &va, 0) == 0 and va != 0);
        TAP_CHECK(map_at(frame, space, second, 0) == 0);
        g_wfa_va[0] = va;
        g_wfa_va[1] = second;
        kos_mutex_t* const m = word_at(va);
        m->word = 0;
        int const taken = kos_mutex_lock(m, KOS_POLL);
        w0 = word_spawn(wfa_waiter, reinterpret_cast<void*>(uintptr_t{0}), "wfa0",
                        TAP_PRIO_PARKS, nullptr, 0);
        w1 = word_spawn(wfa_waiter, reinterpret_cast<void*>(uintptr_t{1}), "wfa1",
                        TAP_PRIO_PARKS, nullptr, 0);
        bool const parked = word_parked();
        int const unlocked = kos_mutex_unlock(m);
        bool const joined = hold.joined();
        uint32_t const left = m->word;
        int const unmapped = kos_frame_unmap(frame, space, second);
        TAP_CHECK(taken == 0 and w0.valid() and w1.valid() and parked and unlocked == 0
                  and joined);
        TAP_CHECK(unmapped == 0);
        // Each served in turn: one record for the one word, whichever address named it.
        TAP_CHECK(g_wfa_rc0 == 0);
        TAP_CHECK(g_wfa_rc1 == 0);
        TAP_CHECK(left == 0);
    }

    // --- Two tasks whose windows land at one address -----------------------------------------
    // A victim task holds its word with a waiter parked; a forger task's window over another
    // block lands at the same address and names the victim's holder. The forger's frame is not
    // the victim's, so it takes its own word as a dead holder's, and the victim's waiter is
    // still the one served.
    constexpr uint32_t WTW_WAIT_US = 1000000;
    // The holder's release, in the victim's block beside its word.
    constexpr uintptr_t WTW_RELEASE_AT = 8;
    kos_sem_t* wtw_release(uintptr_t block)
    {
        return reinterpret_cast<kos_sem_t*>(block + WTW_RELEASE_AT);
    }
#if KICKOS_SELFTEST_PEER
    // The word through its holder's window, which its task's space maps.
    void wtw_waiter(void* base) // caps: E(SIGNAL)@0
    {
        word_take_at(child_cap(0), reinterpret_cast<uintptr_t>(base), after_us(WTW_WAIT_US), 0);
    }
    // The victim's holder, its task's entry, with its waiter beside it.
    int wtw_holder() // caps: E(SIGNAL)@0
    {
        peer_seat(TAP_PRIO_PARKS, word_pin());
        WordRep rep = {WORD_UNSET, kickos_self_lock_id(), 0};
        kos_window at = {};
        if (kos_window_get(0, &at) == 0)
        {
            rep.base = at.base;
            rep.rc = kos_mutex_lock(word_at(at.base), KOS_POLL);
        }
        // Parks on the held word once this thread waits on main's receive.
        kos_cap_grant const caps[1] = {{child_cap(0), KOS_CAP_SIGNAL}};
        kos::thread::Handle const w =
            word_spawn(wtw_waiter, reinterpret_cast<void*>(at.base), "wtwW", TAP_PRIO_PARKS, caps, 1);
        if (not w.valid())
        {
            rep.rc = w.error();
        }
        (void)kos_send(child_cap(0), &rep, sizeof(rep), KOS_NEVER);
        (void)kos_sem_wait(wtw_release(at.base), KOS_NEVER);
        if (rep.rc == 0)
        {
            (void)kos_mutex_unlock(word_at(at.base));
        }
        // The task's entry: its end would slay the waiter before that reports.
        (void)kos_sem_wait(wtw_release(at.base), KOS_NEVER);
        return 0;
    }
    int wtw_forger(char const* id) // caps: E(SIGNAL)@0
    {
        peer_seat(TAP_PRIO_PARKS + 1, word_pin());
        word_window_take(child_cap(0), after_us(WTW_WAIT_US), static_cast<uint32_t>(peer_word(id)));
        return 0;
    }
#endif
    void t_mutex_window_forged()
    {
        TAP_ASK(.workers = 1, .tasks = 2, .endpoints = 1, .peer_workers = 1);
        size_t const g = arena_granule();
        void* const vblk = st_ram<WTW_RAM, 0>();
        void* const fblk = st_ram<WTW_RAM, 1>();
        TAP_CHECK(vblk != nullptr and fblk != nullptr and g != 0);
        TAP_CHECK(st_self_grant(vblk, g, 0) == 0 and st_self_grant(fblk, g, 0) == 0);
        static_cast<kos_mutex_t*>(vblk)->word = 0;
        static_cast<kos_mutex_t*>(fblk)->word = 0;
        kos_cap_t ep = KOS_CAP_NONE;
        kos_sem_t* const release = wtw_release(reinterpret_cast<uintptr_t>(vblk));
        kos_task_t victim = KOS_TASK_NONE;
        kos_task_t forger = KOS_TASK_NONE;
        ArmHold hold;
        TAP_HOLD(hold.cap(&ep) and hold.task(&victim) and hold.task(&forger));
        TAP_CHECK(kos_endpoint_create(&ep) == 0 and kos_sem_init(release, 0) == 0);
        kos_window const vwin = {reinterpret_cast<uintptr_t>(vblk), static_cast<uint32_t>(g),
                                 KOS_WINDOW_MEMORY, 0};
        kos_window const fwin = {reinterpret_cast<uintptr_t>(fblk), static_cast<uint32_t>(g),
                                 KOS_WINDOW_MEMORY, 0};
        kos_cap_grant const caps[1] = {{ep, KOS_CAP_SIGNAL}};
        // The holder passes the endpoint on to its waiter.
        kos_cap_grant const holder_caps[1] = {{ep, KOS_CAP_SIGNAL | KOS_CAP_TRANSFER}};
        TAP_CHECK(PeerRun("wtwholder").caps(holder_caps, 1).windows(&vwin, 1).start(&victim) == 0);
        WordRep held = {WORD_UNSET, 0, 0};
        TAP_CHECK(report_await(ep, &held, sizeof(held)));
        TAP_CHECK(held.rc == 0 and held.id != 0);
        // The victim's waiter parks on its word before main resumes.
        TAP_CHECK(word_parked());
        // Above the victim's waiter, so a record it shared would hand the victim's word to it.
        PeerHex const id = peer_hex(held.id);
        TAP_CHECK(PeerRun("wtwforger", id.s).caps(caps, 1).windows(&fwin, 1).start(&forger) == 0);
        WordRep forged = {WORD_UNSET, 0, 0};
        bool const heard_forged = report_await(ep, &forged, sizeof(forged));
        kos_sem_post(release);
        WordRep served = {WORD_UNSET, 0, 0};
        bool const heard_served = report_await(ep, &served, sizeof(served));
        kos_sem_post(release);
        TAP_CHECK(peer_dead_status(victim) == 0 and peer_dead_status(forger) == 0);
        tap::diag("windows: victim 0x%lx, forger 0x%lx; forger %ld, victim's waiter %ld",
                  static_cast<unsigned long>(held.base), static_cast<unsigned long>(forged.base),
                  static_cast<long>(forged.rc), static_cast<long>(served.rc));
        TAP_CHECK(heard_forged and heard_served);
        TAP_SKIP_UNLESS(forged.base == held.base,
                        "the two tasks' windows did not land at one address");
        TAP_CHECK(forged.rc == -KOS_EOWNERDEAD);
        TAP_CHECK(served.rc == 0);
        TAP_CHECK(static_cast<kos_mutex_t*>(vblk)->word == 0);
    }

    // --- A removed mapping ends the waits through it -----------------------------------------
    constexpr uint32_t WRL_WAIT_US = 1000000;
    Atomic<int32_t, Order::RELAXED> g_wrl_rc{WORD_UNSET};
    void wrl_waiter(void* arg)
    {
        g_wrl_rc = kos_mutex_lock(static_cast<kos_mutex_t*>(arg), after_us(WRL_WAIT_US));
    }
    // A frame capability's mapping unmapped by a sibling of the waiter.
    void t_mutex_unmap_ends_wait()
    {
        TAP_ASK(.workers = 2);
        kos_cap_t frame = KOS_CAP_NONE;
        kos_cap_t space = KOS_CAP_NONE;
        uintptr_t va = 0;
        kos::thread::Handle w;
        g_wrl_rc = WORD_UNSET;
        ArmHold hold;
        TAP_HOLD(hold.mapped(&frame, &space, &va) and hold.thread(&w));
        TAP_CHECK(kos_frame_create(ASPACE_GRANULE, &frame) == 0 and kos_aspace_self(&space) == 0);
        TAP_CHECK(kos_frame_map(frame, space, &va, 0) == 0 and va != 0);
        kos_mutex_t* const m = word_at(va);
        m->word = 0;
        TAP_CHECK(kos_mutex_lock(m, KOS_POLL) == 0);
        w = word_spawn(wrl_waiter, m, "wrlU", TAP_PRIO_PARKS, nullptr, 0);
        TAP_CHECK(w.valid() and word_parked());
        int32_t const parked = g_wrl_rc;
        int const unmapped = kos_frame_unmap(frame, space, va);
        if (unmapped == 0)
        {
            va = 0;
        }
        TAP_CHECK(hold.joined());
        TAP_CHECK(parked == WORD_UNSET and unmapped == 0);
        TAP_CHECK(g_wrl_rc == -KOS_EFAULT);
    }

    // A reservation retyped uncached by a sibling of the waiter: a self-grant cannot narrow the
    // rights, so the memory type is what it takes.
    void t_mutex_retype_ends_wait()
    {
        TAP_ASK(.workers = 2);
        size_t const g = arena_granule();
        void* const blk = st_ram<WRT_RAM, 0>();
        TAP_CHECK(blk != nullptr and g != 0);
        TAP_CHECK(st_self_grant(blk, g, 0) == 0);
        kos_mutex_t* const m = static_cast<kos_mutex_t*>(blk);
        m->word = 0;
        kos::thread::Handle w;
        g_wrl_rc = WORD_UNSET;
        ArmHold hold;
        TAP_HOLD(hold.thread(&w));
        TAP_CHECK(kos_mutex_lock(m, KOS_POLL) == 0);
        w = word_spawn(wrl_waiter, m, "wrlR", TAP_PRIO_PARKS, nullptr, 0);
        TAP_CHECK(w.valid() and word_parked());
        int32_t const parked = g_wrl_rc;
        // Unmeasured: the retype ends the wait, so the waiter's exit would land in the window.
        int const retyped = kos_mem_self_grant(blk, g, KOS_MEM_NOCACHE);
        bool const joined = hold.joined();
        int const restored = kos_mem_self_grant(blk, g, 0);
        (void)kos_mutex_unlock(m);
        TAP_SKIP_UNLESS(retyped != -KOS_ENOTSUP, "this chip maps no uncached memory");
        TAP_CHECK(joined and parked == WORD_UNSET);
        TAP_CHECK(retyped == 0 and restored == 0);
        TAP_CHECK(g_wrl_rc == -KOS_EFAULT);
    }
#endif

#if KICKOS_SELFTEST_PEER
    int peer_roles_word(int argc, char** argv)
    {
#if KICKOS_MEMORY_ENFORCED
        if (argc == 2 and peer_is(argv[1], "wfo"))
        {
            return wfo_victim();
        }
#endif
#if KICKOS_HAVE_ASPACE
        if (argc == 2 and peer_is(argv[1], "wwi"))
        {
            return wwi_child();
        }
        if (argc == 2 and peer_is(argv[1], "wtwholder"))
        {
            return wtw_holder();
        }
        if (argc == 3 and peer_is(argv[1], "wtwforger"))
        {
            return wtw_forger(argv[2]);
        }
#endif
        (void)argc;
        (void)argv;
        return PEER_WHAT;
    }
#endif
}
