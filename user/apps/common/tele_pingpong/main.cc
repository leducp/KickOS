// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Telemetry structural gate workload. Exercises every telemetry hook: real ping-pong
// (context switches + semaphore syscalls), a multi-wake-in-one-ISR (several
// periodic sleepers whose deadlines coalesce, so one timer ISR wakes them together
// -> many reschedules collapse to a SINGLE physical switch), and short calls between equal
// priorities, which an IPC fast path switches to the server itself. The workers are DAEMONS
// (they never return); only main ends, by returning, which ends its task, the workers with
// it, and the system through the init. arch_shutdown flushes the ch1 ring (sim: to a file;
// qemu: via semihosting) for the decoder to assert.

#include <kickos/kos.h>

namespace
{
    constexpr int SLEEPERS = 3;
    constexpr uint64_t BEAT_NS = 1000000ull; // 1 ms
    constexpr uint64_t RUN_NS = 40000000ull; // main lets the workers run ~40 ms

    kos::Semaphore g_ping(1); // ping serves first
    kos::Semaphore g_pong;

    void ping(void*)
    {
        while (true)
        {
            g_ping.wait();
            kos::sleep_for(std::chrono::nanoseconds{BEAT_NS});
            g_pong.post();
        }
    }
    void pong(void*)
    {
        while (true)
        {
            g_pong.wait();
            kos::sleep_for(std::chrono::nanoseconds{BEAT_NS});
            g_ping.post();
        }
    }
    // Periodic sleeper: fixed-duration sleeps whose deadlines coalesce with the
    // peers' (especially under QEMU's coarse trace clock) -> timer multi-wake.
    void sleeper(void*)
    {
        while (true)
        {
            kos::sleep_for(std::chrono::milliseconds{2});
        }
    }

    void server(void*) // caps: the endpoint, to receive on
    {
        uint32_t word = 0;
        kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, KOS_SPAWN_DELEGATED_CAP0, 0, KOS_NEVER);
        while (true)
        {
            (void)kos_reply_recv(opts.info.reply_to, &word,
                                 kos_call_lens_pack(sizeof(word), sizeof(word)), &opts);
        }
    }
    // KOS_NEVER and one word: the shape a fast path takes.
    void caller(void*) // caps: the endpoint, to call
    {
        uint32_t word = 0;
        while (true)
        {
            kos::sleep_for(std::chrono::nanoseconds{BEAT_NS});
            (void)kos_call(KOS_SPAWN_DELEGATED_CAP0, &word, sizeof(word), sizeof(word), KOS_NEVER);
        }
    }
}

int main(int, char**)
{
    kos::print("tele_pingpong: bounded telemetry workload\n");

    kos_cap_t ep = KOS_CAP_NONE;
    bool ready = kos_endpoint_create(&ep) == 0;
    kos_cap_grant const receives[] = {{ep, KOS_CAP_WAIT}};
    kos_cap_grant const calls[] = {{ep, KOS_CAP_SIGNAL}};
    ready = kos::thread::create(ping, nullptr, "ping", 10).valid() and ready;
    ready = kos::thread::create(pong, nullptr, "pong", 10).valid() and ready;
    for (int i = 0; i < SLEEPERS; i++)
    {
        ready = kos::thread::create(sleeper, nullptr, "sleeper", 5).valid() and ready;
    }
    ready = kos::thread::create(server, nullptr, "server", 7,
                                {.caps = receives, .cap_count = 1}).valid() and ready;
    ready = kos::thread::create(caller, nullptr, "caller", 7,
                                {.caps = calls, .cap_count = 1}).valid() and ready;
    if (not ready)
    {
        kos::print("tele_pingpong: a worker was refused\n");
        return 1;
    }

    // Let the daemons run for a bounded time (main runs at prio 2, below the workers,
    // so it runs only while they are all blocked; then this sleep expires and we
    // return, ending the run cleanly through the boot path's arch_shutdown).
    kos::sleep_for(std::chrono::nanoseconds{RUN_NS});
    kos::print("tele_pingpong: done\n");
    return 0;
}
