// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The sensor task for QEMU `virt` on A53 cores, which owns its device, where the XMC's is a
// client of a bus service. Its measurement is the PL031 clock's seconds count. The composition
// grants the PL031's page; this task holds no authority.
//
// A window's `address` is where it is mapped IN THIS TASK: on a translating
// board that is wherever the task's address space put the page, not the physical address the
// grant named, and on an MPU board it is the physical address itself. So this source never
// writes a physical address down, and the same code is right on both classes.

#include <kickos/kos.h>
#include <kickos/sys.h>

#include "sample.h"

#include <stdint.h>

namespace
{
    constexpr uintptr_t RTCDR = 0x000; // PL031 data register: seconds since it started
}

int main(int, char**)
{
    // Each lookup finds by name what the composition gave this task, and says why it does not.
    struct kos_window rtc_window;
    struct kos_window shared;
    kos_cap_t served = KOS_CAP_NONE;
    if (kos_find_device("/raw/rtc", &rtc_window) != 0 or kos_find_memory("/shm/history", &shared) != 0
        or kos_find_served("/svc/sensor", &served) != 0 or rtc_window.size <= RTCDR
        or shared.size < sizeof(history))
    {
        return 0;
    }
    auto const rtc = static_cast<unsigned char volatile*>(rtc_window.address);
    auto const hist = static_cast<history*>(shared.address);

    struct kos_reply_recv_opts opts;
    kos_reply_t reply = KOS_REPLY_NONE;
    struct sample s = {};
    while (true)
    {
        kos_reply_recv_opts_init(&opts, served, 0u, KOS_NEVER);
        int32_t const n = kos_reply_recv(reply, &s, kos_call_lens_pack(sizeof(s), 0u), &opts);
        reply = KOS_REPLY_NONE;
        if (kos::serve_transaction_failed(n))
        {
            continue;
        }
        if (n < 0)
        {
            return 0;
        }
        reply = opts.info.reply_to;
        s.value = *reinterpret_cast<uint32_t volatile const*>(rtc + RTCDR);
        history_append(hist, s.value);
    }
}
