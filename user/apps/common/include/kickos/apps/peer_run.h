// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Waiting for a peer task's end.

#ifndef KICKOS_APPS_PEER_RUN_H
#define KICKOS_APPS_PEER_RUN_H

#include <stdint.h>

#include <kickos/kos.h>
#include <kickos/sys.h>

namespace kickos::apps
{
    // kos_task_kill, and the task's death through a KOS_WATCH_TASK watch armed first, raising
    // `notify_cap`'s badge bit `bit`, waited on until `until`: 0 once dead, or the kill's refusal.
    // The watch's refusal, or the wait's -KOS_ETIMEDOUT or -KOS_ECANCELED, leaves the task slain all
    // the same. Its DEAD is the only thing that may raise `bit` during the call.
    inline int slay_until_dead(kos_task_t task, kos_monotonic_t until, kos_cap_t notify_cap,
                               uint32_t bit)
    {
        kos_cap_t watch = KOS_CAP_NONE;
        int rc = kos_watch(KOS_WATCH_TASK, KOS_TASK_DEAD, task, notify_cap, &watch);
        int const slain = kos_task_kill(task);
        if (slain != 0)
        {
            rc = slain;
        }
        // The slay's hold goes at the death, so a state read is the death's test, and a bit an
        // earlier call left pending only ends one wait.
        while (rc == 0 and kos_task_state(task, nullptr) >= 0)
        {
            uint32_t bits = 0;
            rc = kos_notify_wait(notify_cap, 1u << bit, until, &bits);
        }
        // Gone with the task's record already where it died.
        (void)kos_handle_close(watch);
        return rc;
    }

    // The same through a notification of its own: where it cannot make one, the task is slain all
    // the same and the answer is that refusal.
    inline int slay_until_dead(kos_task_t task, kos_monotonic_t until)
    {
        kos_cap_t note = KOS_CAP_NONE;
        int rc = kos_notify_create(&note);
        if (rc != 0)
        {
            int const slain = kos_task_kill(task);
            if (slain != 0)
            {
                rc = slain;
            }
            return rc;
        }
        int const dead = slay_until_dead(task, until, note, 0u);
        (void)kos_handle_close(note);
        return dead;
    }

    // The value of a hex argument as `%p` prints it, with or without the 0x.
    inline uintptr_t hex_arg(char const* text)
    {
        if (text[0] == '0' and (text[1] == 'x' or text[1] == 'X'))
        {
            text = text + 2;
        }
        uintptr_t value = 0;
        for (; *text != '\0'; text++)
        {
            unsigned digit = 0;
            if (*text >= '0' and *text <= '9')
            {
                digit = static_cast<unsigned>(*text - '0');
            }
            else if (*text >= 'a' and *text <= 'f')
            {
                digit = static_cast<unsigned>(*text - 'a') + 10u;
            }
            else if (*text >= 'A' and *text <= 'F')
            {
                digit = static_cast<unsigned>(*text - 'A') + 10u;
            }
            value = (value << 4) | digit;
        }
        return value;
    }

    // Waits until `task` is dead and answers its status, or a negative kos_task_state error, or
    // -KOS_ETIMEDOUT once `bound` has passed.
    template <class Rep, class Period>
    int wait_dead(kos_task_t task, int* status, std::chrono::duration<Rep, Period> bound)
    {
        kos_monotonic_t const until = kos::after(bound);
        while (true)
        {
            int const state = kos_task_state(task, status);
            if (state < 0)
            {
                return state;
            }
            if ((state & KOS_TASK_DEAD) != 0)
            {
                return 0;
            }
            if (kos_monotonic_now().ns >= until.ns)
            {
                return -KOS_ETIMEDOUT;
            }
            kos::sleep_for(std::chrono::milliseconds{1});
        }
    }
}

#endif
