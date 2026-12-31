// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The restart witness's sensor, beside its app and
// health checker. Each instance first asks for a thread above its declared priority and, above
// one core, for one on a core it was not declared on, and says how each was answered. It then serves five readings and returns, which ends the instance. Its readings count
// on from the last one /shm/history holds, so every reading of the run is distinct, and an
// instance that finds a reading there is a restart, which sleeps before its first receive.
//
// It prints with puts: the golden composition gives it a one-page stack.

#include <kickos/board_config.h> // KICKOS_KERNEL_CORES
#include <kickos/kos.h>
#include <kickos/sys.h>

#include "sample.h"

#include <stdint.h>
#include <stdio.h>

namespace
{
    constexpr uint32_t READINGS = 5u;
    constexpr int64_t RESTART_SLEEP_MS = 500;

    void probe_entry(void* arg)
    {
        (void)arg;
        kos_exit(0);
    }

    // Says how a thread asked for at <prio> on <cores> was answered: refused with -KOS_EPERM
    // is the narrowing the init applied, anything else is not.
    void ask(uint8_t prio, uint32_t cores, char const* refused, char const* admitted)
    {
        // Built from the installed package, whose interface is C++17.
        kos::thread::Options options;
        options.core_mask = cores;
        int const rc = kos::thread::create(probe_entry, nullptr, "probe", prio, options).error();
        if (rc == -KOS_EPERM)
        {
            puts(refused);
        }
        else
        {
            puts(admitted);
        }
    }
}

extern "C" void witness_own_claim(char const* task, uint32_t id);
extern "C" void witness_own_check(char const* task, uint32_t id);

int main(int, char**)
{
    kos_self_t const* const self = kos_self();
    witness_own_claim("sensor", 1u);
    struct kos_window shared;
    kos_cap_t served = KOS_CAP_NONE;
    if (kos_find_memory("/shm/history", &shared) != 0 or shared.size < sizeof(history)
        or kos_find_served("/svc/sensor", &served) != 0)
    {
        puts("sensor: no /shm/history window or no endpoint to serve");
        return 0;
    }
    auto const hist = static_cast<history*>(shared.address);

    ask(static_cast<uint8_t>(self->priority + 1u), self->core_mask,
        "sensor: a thread above its priority was refused",
        "sensor: a thread above its priority was not refused");
#if KICKOS_KERNEL_CORES > 1
    uint32_t other = 1u;
    if ((self->core_mask & other) != 0u)
    {
        other = 2u;
    }
    ask(self->priority, other, "sensor: a thread on another core was refused",
        "sensor: a thread on another core was not refused");
#endif

    uint32_t value = 0;
    if (history_latest(hist, &value))
    {
        kos_sleep_for(kos_ms(RESTART_SLEEP_MS));
    }

    struct kos_reply_recv_opts opts;
    kos_reply_t reply = KOS_REPLY_NONE;
    struct sample s = {};
    uint32_t count = 0;
    while (count < READINGS)
    {
        kos_reply_recv_opts_init(&opts, served, 0u, KOS_NEVER);
        int32_t const n = kos_reply_recv(reply, &s, kos_call_lens_pack(sizeof(s), 0u), &opts);
        reply = KOS_REPLY_NONE;
        if (n < 0)
        {
            continue;
        }
        reply = opts.info.reply_to;
        value++;
        s.value = value;
        history_append(hist, value);
        count++;
    }
    witness_own_check("sensor", 1u);
    kos_reply(reply, &s, sizeof(s));
}
