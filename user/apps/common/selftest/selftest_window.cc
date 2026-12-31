// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// kos_window_take and kos_window_release on the target: a window one thread takes is used by its
// sibling, on another core where there are two, and once given back it faults that sibling and is
// another task's at once.

#include "selftest.h"

#if KICKOS_SELFTEST_WINDOWS

namespace selftest
{
    namespace
    {
        // How many times the peer takes and gives back before the use that counts: past what any
        // board's region set, port set or range list holds.
        constexpr uint32_t WR_ROUNDS = 200;
        // Whether a load from the device found is harmless on this machine while the task has it.
        // One after the release always is: it faults before it reaches the device.
#if KICKOS_ARCH_SIM || defined(KICKOS_SELFTEST_SPARE_DEV) || defined(KICKOS_SELFTEST_EMULATED)
        constexpr bool WR_LOADS = true;
#else
        constexpr bool WR_LOADS = false;
#endif

        struct WrReport
        {
            kos_window dev;
            int32_t step; // the first step that failed, 0 for none
            int32_t rc;
        };

#if KICKOS_SELFTEST_PEER
        // What the peer and its sibling have reached: each waits for the other's next one.
        enum : uint32_t
        {
            WR_START,
            WR_TAKEN,
            WR_USED,
            WR_GONE
        };
        uint32_t g_wr_stage = WR_START;

        // Above one kernel core each of the two has a core of its own and stays on it with no
        // system call: a pass there would drop the translations the release has to drop.
        void wr_reach(uint32_t stage)
        {
            __atomic_store_n(&g_wr_stage, stage, __ATOMIC_RELEASE);
#if KICKOS_KERNEL_CORES == 1
            (void)kos_word_wake(&g_wr_stage, 1, 0);
#endif
        }

        void wr_await(uint32_t stage)
        {
            uint32_t now = __atomic_load_n(&g_wr_stage, __ATOMIC_ACQUIRE);
            while (now < stage)
            {
#if KICKOS_KERNEL_CORES == 1
                (void)kos_word_wait(&g_wr_stage, now, KOS_NEVER);
#endif
                now = __atomic_load_n(&g_wr_stage, __ATOMIC_ACQUIRE);
            }
        }

        void wr_load(kos_window const& w, bool held)
        {
#if KICKOS_HAVE_ASPACE && defined(__x86_64__)
            if (w.kind == KOS_WINDOW_PORTS)
            {
                uint8_t v = 0;
                uint16_t const port = static_cast<uint16_t>(reinterpret_cast<uintptr_t>(w.address));
                __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port) : "memory");
                return;
            }
#endif
            if (WR_LOADS or not held)
            {
                (void)*static_cast<uint32_t const volatile*>(w.address);
            }
        }

        Atomic<int32_t, Order::RELAXED> g_wr_got = -1;

        void wr_sibling(void*)
        {
            wr_await(WR_TAKEN);
            kos_window w = {};
            g_wr_got = kos_window_get(0, &w);
            if (g_wr_got == 0)
            {
                wr_load(w, true);
            }
            wr_reach(WR_USED);
#if KICKOS_KERNEL_CORES > 1
            // Loading all the while, so its core holds the translation the release has to drop.
            while (__atomic_load_n(&g_wr_stage, __ATOMIC_ACQUIRE) < WR_GONE)
            {
                wr_load(w, true);
            }
#endif
            wr_await(WR_GONE);
            wr_load(w, false);
        }

        // Takes the first device this board admits, or the second serial port.
        int wr_find(kos_window* dev, [[maybe_unused]] bool ports)
        {
            uint32_t place = 0;
#if KICKOS_HAVE_ASPACE && defined(__x86_64__)
            if (ports)
            {
                *dev = {reinterpret_cast<void*>(other_com()), 8u, 0u, KOS_WINDOW_PORTS, 0};
                return kos_window_take(dev, &place);
            }
#endif
#if defined(KICKOS_SELFTEST_SPARE_DEV)
            *dev = {reinterpret_cast<void*>(KICKOS_SELFTEST_SPARE_DEV), 0x1000u, 0u, KOS_WINDOW_DEVICE, 0};
            return kos_window_take(dev, &place);
#elif KICKOS_ARCH_SIM
            *dev = {reinterpret_cast<void*>(KICKOS_SELFTEST_DEV_BASE), 0x10000u, 0u, KOS_WINDOW_DEVICE, 0};
            return kos_window_take(dev, &place);
#else
            constexpr uint32_t WIN = 0x100u;
            constexpr uintptr_t DEV_SPAN = 0x100000u;
            int rc = -KOS_EINVAL;
            for (uintptr_t at = 0; at < DEV_SPAN and rc != 0; at += 2u * WIN)
            {
                *dev = {reinterpret_cast<void*>(KICKOS_SELFTEST_DEV_BASE + at), WIN, 0u, KOS_WINDOW_DEVICE, 0};
                rc = kos_window_take(dev, &place);
            }
            return rc;
#endif
        }

        void wr_step(WrReport* r, int32_t step, int32_t rc, int32_t want)
        {
            if (r->step == 0 and rc != want)
            {
                r->step = step;
                r->rc = rc;
            }
        }

        // What the peer ends with when a step past its report failed: this plus the step.
        constexpr int WR_LATE = 200;

#if KICKOS_HAVE_ASPACE && defined(__x86_64__)
        // Three ranges at once, given back from the middle and the front.
        void wr_ports_shift(WrReport* r)
        {
            uint16_t const com = other_com();
            kos_window const range[] = {{reinterpret_cast<void*>(com), 2u, 0u, KOS_WINDOW_PORTS, 0},
                                        {reinterpret_cast<void*>(com + 2u), 2u, 0u, KOS_WINDOW_PORTS, 0},
                                        {reinterpret_cast<void*>(com + 4u), 4u, 0u, KOS_WINDOW_PORTS, 0}};
            uint32_t place = 9;
            for (uint32_t i = 0; i < 3; i++)
            {
                wr_step(r, 20, kos_window_take(&range[i], &place), 0);
                wr_step(r, 21, static_cast<int32_t>(place), static_cast<int32_t>(i));
            }
            for (uint32_t gone : {1u, 0u})
            {
                wr_step(r, 22, kos_window_release(gone), 0);
                for (uint32_t i = 0; i < 3; i++)
                {
                    kos_window w = {};
                    if (i == gone)
                    {
                        wr_step(r, 23, kos_window_get(i, &w), -KOS_EBADF);
                        continue;
                    }
                    wr_step(r, 24, kos_window_get(i, &w), 0);
                    wr_step(r, 25, w.address == range[i].address and w.size == range[i].size, true);
                    if (r->step == 0)
                    {
                        wr_load(w, true);
                    }
                }
                wr_step(r, 26, kos_window_take(&range[gone], &place), 0);
                wr_step(r, 27, static_cast<int32_t>(place), static_cast<int32_t>(gone));
            }
            for (uint32_t i = 0; i < 3; i++)
            {
                wr_step(r, 28, kos_window_release(i), 0);
            }
        }
#endif

        // caps: E(SIGNAL)@0, its go N(WAIT)@1. `alone`: the thread that gives the window back is the
        // one that loads from it next, with no switch between that would load its regions again.
        int wr_peer(bool ports, bool alone)
        {
#if KICKOS_KERNEL_CORES > 1
            peer_seat(10, TAP_PIN_CORE);
#endif
            // Another peer of the program may have left them.
            g_wr_stage = WR_START;
            g_wr_got = -1;
            WrReport r = {};
            uint32_t place = 9;
#if KICKOS_HAVE_ASPACE && defined(__x86_64__)
            if (ports)
            {
                wr_ports_shift(&r);
            }
#endif
            wr_step(&r, 1, wr_find(&r.dev, ports), 0);
            for (uint32_t i = 0; i < WR_ROUNDS and r.step == 0; i++)
            {
                wr_step(&r, 2, kos_window_release(0), 0);
                place = 9;
                wr_step(&r, 3, kos_window_take(&r.dev, &place), 0);
                wr_step(&r, 4, static_cast<int32_t>(place), 0);
            }
            wr_step(&r, 5, kos_window_release(0), 0);
            wr_step(&r, 6, kos_window_release(0), -KOS_EBADF);
            (void)kos_send(child_cap(0), &r, sizeof(r), KOS_NEVER);
            // Its creator gives the window to another task meanwhile, which ends.
            peer_park(child_cap(1));
            if (alone)
            {
                kos_window w = {};
                wr_step(&r, 8, kos_window_take(&r.dev, &place), 0);
                wr_step(&r, 9, kos_window_get(place, &w), 0);
                if (r.step == 0)
                {
                    wr_load(w, true);
                    (void)kos_send(child_cap(0), &r, sizeof(r), KOS_NEVER);
                    wr_step(&r, 10, kos_window_release(place), 0);
                }
                if (r.step != 0)
                {
                    return WR_LATE + r.step;
                }
                wr_load(w, false);
                return 0;
            }
            kos::thread::Options options = {};
#if KICKOS_KERNEL_CORES > 1
            options.core_mask = 2u;
#endif
            auto const w = kos::thread::create(wr_sibling, nullptr, "wrS", 10, options);
            wr_step(&r, 7, w.valid(), true);
            wr_step(&r, 8, kos_window_take(&r.dev, &place), 0);
            if (r.step == 0)
            {
                wr_reach(WR_TAKEN);
                wr_await(WR_USED);
                wr_step(&r, 9, g_wr_got, 0);
                // The first load did not fault: the next one's fault is the release's.
                (void)kos_send(child_cap(0), &r, sizeof(r), KOS_NEVER);
                wr_step(&r, 10, kos_window_release(0), 0);
                // At once: any later kernel entry of the sibling's core could hide a stale map.
                wr_reach(WR_GONE);
                (void)w.join_for(std::chrono::microseconds{STALL_TOLERANT_US});
            }
            if (r.step != 0)
            {
                return WR_LATE + r.step;
            }
            return 0;
        }

        // Gives back the window its creator gave it.
        int wr_giver() // caps: E(SIGNAL)@0
        {
            WrReport r = {};
            wr_step(&r, 1, kos_window_release(0), 0);
            wr_step(&r, 2, kos_window_release(0), -KOS_EBADF);
            (void)kos_send(child_cap(0), &r, sizeof(r), KOS_NEVER);
            return 0;
        }
#endif

        struct WrCaps
        {
            kos_cap_t ep = KOS_CAP_NONE;
            kos_cap_t go = KOS_CAP_NONE;
        };

        // `role` run to its report, `dev` given it where not null: whether every step was good.
        bool wr_run(char const* role, WrCaps const& c, kos_window const* dev, kos_task_t* t,
                    WrReport* r)
        {
            kos_cap_grant const caps[] = {{c.ep, KOS_CAP_SIGNAL}, {c.go, KOS_CAP_WAIT}};
            PeerRun run(role);
            run.caps(caps, 2);
            if (dev != nullptr)
            {
                run.windows(dev, 1);
            }
            int const rc = run.start(t);
            if (rc != 0 or not report_await(c.ep, r, sizeof(*r)))
            {
                tap::diag("%s did not report (%d)", role, rc);
                return false;
            }
            if (r->step != 0)
            {
                tap::diag("%s: step %d answered %d", role, static_cast<int>(r->step),
                          static_cast<int>(r->rc));
            }
            return r->step == 0;
        }

        void wr_arm(char const* role)
        {
            WrCaps c;
            kos_task_t t = KOS_TASK_NONE;
            kos_task_t next = KOS_TASK_NONE;
            ArmHold hold;
            TAP_HOLD(hold.cap(&c.ep) and hold.cap(&c.go) and hold.task(&t) and hold.task(&next));
            TAP_CHECK(kos_endpoint_create(&c.ep) == 0 and kos_notify_create(&c.go) == 0);
            WrReport r = {};
            TAP_CHECK(wr_run(role, c, nullptr, &t, &r));
            kos_window const dev = r.dev;
            // The first peer lives on: the window came back at the release, not at a death.
            TAP_CHECK(wr_run("wrg", c, &dev, &next, &r));
            TAP_CHECK(peer_dead_status(next) == 0);
            TAP_CHECK(kos_notify(c.go) == 0);
            TAP_CHECK(report_await(c.ep, &r, sizeof(r)) and r.step == 0);
            int const status = peer_dead_status(t);
            tap::diag("%s: the load after the release ended its task with %d", role, status);
            TAP_CHECK(status == KOS_EXIT_FAULT);
        }
    }

    void t_window_take_release()
    {
        TAP_ASK(.tasks = 2, .endpoints = 1, .notifies = 1, .peer_workers = 1);
        wr_arm("wr");
        wr_arm("wra");
    }

#if KICKOS_HAVE_ASPACE && defined(__x86_64__)
    void t_window_take_ports()
    {
        TAP_ASK(.tasks = 2, .endpoints = 1, .notifies = 1, .peer_workers = 1);
        wr_arm("wrp");
    }
#endif

#if KICKOS_SELFTEST_PEER
    int peer_roles_window(int argc, char** argv)
    {
        if (argc == 2 and peer_is(argv[1], "wr"))
        {
            return wr_peer(false, false);
        }
        if (argc == 2 and peer_is(argv[1], "wra"))
        {
            return wr_peer(false, true);
        }
        if (argc == 2 and peer_is(argv[1], "wrp"))
        {
            return wr_peer(true, false);
        }
        if (argc == 2 and peer_is(argv[1], "wrg"))
        {
            return wr_giver();
        }
        return PEER_WHAT;
    }
#endif
}

#endif
