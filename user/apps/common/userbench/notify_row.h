// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A notification raised by one thread for another, and a wait that finds nothing.

#ifndef KICKOS_USER_APPS_COMMON_USERBENCH_NOTIFY_ROW_H
#define KICKOS_USER_APPS_COMMON_USERBENCH_NOTIFY_ROW_H

#include "clock.h"

#include <kickos/kos.h>

namespace bench
{
    constexpr uint32_t NOTE_BIT = 1u << 0; // an unbadged capability's
    constexpr uint8_t NOTE_WAITER_PRIO = 15;

    struct NotePair
    {
        kos_cap_t note = KOS_CAP_NONE;
        uint64_t volatile raised = 0;
        uint64_t volatile parks = 0;
        Series wake = {};
        bool volatile timed = false; // the waiter samples its wakes
        uint32_t volatile woken = 0;
        int32_t volatile rc = 0;
    };

    inline void note_waiter(void* arg)
    {
        NotePair* const p = static_cast<NotePair*>(arg);
        p->rc = kos_notify_bind(p->note);
        while (p->rc == 0)
        {
            p->parks = stamp();
            if (kos_notify_wait(NOTE_BIT, KOS_NEVER, nullptr) != 0)
            {
                return; // cancelled
            }
            uint64_t const now = stamp();
            if (p->timed)
            {
                p->wake.add(span_ns(p->raised, now));
            }
            p->woken = p->woken + 1u;
        }
    }

    struct NotePoll
    {
        kos_cap_t note;
        uint32_t n;
        Series series;
        int32_t rc;
    };

    inline void note_poller(void* arg)
    {
        NotePoll* const p = static_cast<NotePoll*>(arg);
        p->rc = kos_notify_bind(p->note);
        if (p->rc != 0)
        {
            return;
        }
        for (uint32_t i = 0; i < p->n; i++)
        {
            uint64_t const t0 = stamp();
            p->rc = kos_notify_wait(NOTE_BIT, KOS_POLL, nullptr);
            uint64_t const t1 = stamp();
            p->series.add(span_ns(t0, t1));
        }
    }

    // `n` samples a row. "wake": from before the raise to the waiter running past its wait. "wake
    // back": from the waiter entering its next wait to the raiser running past its raise. "poll":
    // one KOS_POLL wait with no bit up.
    inline void notify_rows(uint32_t* storage, uint32_t kept, uint32_t n, uint32_t tare,
                            uint32_t cores)
    {
        static NotePair pair;
        if (cores != 0u)
        {
            (void)kos_thread_affinity(kos_thread_self(), cores);
        }
        int const made = kos_notify_create(&pair.note);
        kos::thread::Handle w;
        if (made == 0)
        {
            w = kos::thread::create(note_waiter, &pair, "nwait", NOTE_WAITER_PRIO,
                                    {.core_mask = cores});
        }
        // Above this thread, the waiter has parked by now.
        if (made != 0 or not w.valid() or pair.rc != 0)
        {
            kos::print("  notify: SKIP (no notification or no waiter)\n");
        }
        else
        {
            char tail[48];
            ksnprintf(tail, sizeof(tail), " [tare %u ns]", static_cast<unsigned>(tare));

            uint32_t const before = pair.woken;
            pair.wake = series(storage, kept);
            pair.timed = true;
            for (uint32_t i = 0; i < n; i++)
            {
                pair.raised = stamp();
                (void)kos_notify(pair.note);
            }
            pair.timed = false;
            series_print("notify wake", &pair.wake, tare, tail);

            Series back = series(storage, kept);
            for (uint32_t i = 0; i < n; i++)
            {
                (void)kos_notify(pair.note);
                uint64_t const now = stamp();
                back.add(span_ns(pair.parks, now));
            }
            series_print("notify wake back", &back, tare, tail);
            if (pair.woken - before != 2u * n)
            {
                kos::print("  notify: FAIL (a raise did not wake the waiter at once)\n");
            }
        }
        if (w.valid())
        {
            (void)w.cancel(KOS_CANCEL_KILL);
            (void)w.join();
        }
        if (made == 0)
        {
            static NotePoll poll;
            poll = {pair.note, n, series(storage, kept), 0};
            w = kos::thread::create(note_poller, &poll, "npoll", NOTE_WAITER_PRIO,
                                    {.core_mask = cores});
            if (w.valid())
            {
                (void)w.join();
                char tail[48];
                ksnprintf(tail, sizeof(tail), " [tare %u ns]", static_cast<unsigned>(tare));
                series_print("notify poll", &poll.series, tare, tail);
                if (poll.rc != -KOS_EAGAIN)
                {
                    kos::print("  notify: FAIL (the poll did not answer -KOS_EAGAIN)\n");
                }
            }
            (void)kos_handle_close(pair.note);
        }
        if (cores != 0u)
        {
            (void)kos_thread_affinity(kos_thread_self(), 0);
        }
    }
}

#endif
