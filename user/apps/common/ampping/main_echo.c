// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// Echo calls on the crossing this node's composition serves, the first partition port named
// for it; a call may ask for more by its first byte (<kickos/apps/amp_echo.h>).
// Port 4 is served by a task that never receives, for amp_far_share, and port 7 by main_mortal.c.

#include <iso646.h> // and / or / not are macros in C, not keywords
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "book.h"

#include <kickos/amp.h>
#include <kickos/apps/amp_echo.h>
#include <kickos/sys.h>

#define AMP_HOLD_POLL_NS (1000ull * 1000ull)
#define AMP_WALL_DAY_NS (86400ull * 1000000000ull)
#define AMP_WORKER_PRIO 4
#define AMP_POOL_LEN 16u

// True once node 0 stored `seq`, false after AMP_HOLD_NS of the monotonic clock without it. The
// clock and not a count of polls: on a loaded host each poll's sleep overruns, and a hold counted
// in polls outlasts the caller's own deadline.
static bool ampecho_hold(unsigned char const* view, unsigned char seq)
{
    int64_t const until = kos_monotonic_now().ns + (int64_t)AMP_HOLD_NS;
    while (view != NULL and kos_monotonic_now().ns < until)
    {
        if (__atomic_load_n((uint32_t const*)(view + AMP_HOLD_WORD), __ATOMIC_ACQUIRE) == seq)
        {
            return true;
        }
        kos_sleep_for(kos_ns(AMP_HOLD_POLL_NS));
    }
    return false;
}

#if defined(__riscv) and __riscv_xlen == 32
// Covers the ecall frame a trap entry that kept the interrupted sp would leave on this stack.
#define AMP_BAND_WORDS 64u
#define AMP_BAND_POISON 0x5AFEBA5Eu
#define AMP_BAND_SLEEP_NS (1000ull * 1000ull)

// A sleep made with sp parked on top of a poisoned band, then the band read back: a syscall
// writes nothing on its caller's stack. Nothing may touch memory between the sp move and the trap.
// Not inlined, so what a descent writes below the band is free stack and not the caller's frame.
__attribute__((noinline)) static bool ampecho_band_intact(void)
{
    __attribute__((aligned(16))) volatile uint32_t band[AMP_BAND_WORDS];
    for (uint32_t i = 0; i < AMP_BAND_WORDS; i++)
    {
        band[i] = AMP_BAND_POISON;
    }
    uintptr_t const low = (uintptr_t)&band[AMP_BAND_WORDS];
    uint32_t saved = 0;
    __asm volatile("mv   %[sv], sp   \n\t"
                   "mv   sp, %[low]  \n\t"
                   "mv   a0, %[nr]   \n\t"
                   "mv   a1, %[lo]   \n\t"
                   "mv   a2, zero    \n\t"
                   "mv   a3, %[kind] \n\t"
                   "mv   a4, zero    \n\t"
                   "mv   a5, zero    \n\t"
                   "ecall            \n\t"
                   "mv   sp, %[sv]   \n\t"
                   : [sv] "=&r"(saved)
                   : [low] "r"(low), [nr] "r"((uint32_t)KOS_SYS_SLEEP),
                     [lo] "r"((uint32_t)AMP_BAND_SLEEP_NS), [kind] "r"((uint32_t)KOS_LIMIT_RELATIVE)
                   : "a0", "a1", "a2", "a3", "a4", "a5", "a6", "a7",
                     "t0", "t1", "t2", "t3", "t4", "t5", "t6", "memory");
    (void)saved;
    for (uint32_t i = 0; i < AMP_BAND_WORDS; i++)
    {
        if (band[i] != AMP_BAND_POISON)
        {
            return false;
        }
    }
    return true;
}
#else
static bool ampecho_band_intact(void)
{
    return true;
}
#endif

// The worker's call and its answer. On a region board neither thread reaches the other's stack.
struct ampecho_job
{
    kos_reply_t reply_to;
    unsigned char msg[AMP_POOL_LEN];
    size_t len;
    int rc;
};

static void ampecho_worker(void* arg)
{
    struct ampecho_job* const job = arg;
    job->msg[2] = AMP_POOL_MARK;
    job->rc = kos_reply(job->reply_to, job->msg, job->len);
}

// True once a second thread of this task answered the call.
static bool ampecho_pool(kos_reply_t reply_to, unsigned char const* msg, size_t len)
{
    static struct ampecho_job job;
    if (len < 3u or len > sizeof(job.msg))
    {
        return false;
    }
    job.reply_to = reply_to;
    memcpy(job.msg, msg, len);
    job.len = len;
    job.rc = -KOS_EAGAIN;
    struct kos_thread_params p = {0};
    kos_thread_t h = KOS_THREAD_NONE;
    int status = 0;
    p.entry = ampecho_worker;
    p.arg = &job;
    p.name = "worker";
    p.prio = AMP_WORKER_PRIO;
    if (kos_thread_create(&p, &h) != 0 or kos_thread_join(h, &status, KOS_NEVER) != 0)
    {
        return false;
    }
    return job.rc == 0;
}

int main(void)
{
    kos_cap_t ep = KOS_CAP_NONE;
    uint32_t const port = ampping_crossing(KOS_CAP_WAIT, KOS_AMP_NO_ENTRY, &ep);
    if (port == KOS_AMP_NO_ENTRY or ep == KOS_CAP_NONE)
    {
        printf("ampecho: node %u serves no port\n", (unsigned)KOS_AMP_SELF_NODE);
        exit(1);
    }
    struct kos_window share;
    (void)kos_find_memory("/shm/share", &share); // all zero where the node maps none
    unsigned char* const view = share.address;
    if (view != NULL and share.size >= (KOS_AMP_SELF_NODE + 1u) * AMP_SHARE_LINE)
    {
        uint32_t mark = AMP_SHARE_MARK(KOS_AMP_SELF_NODE);
        if (not ampecho_band_intact())
        {
            mark = AMP_SHARE_DIRTY(KOS_AMP_SELF_NODE);
        }
        __atomic_store_n((uint32_t*)(view + KOS_AMP_SELF_NODE * AMP_SHARE_LINE), mark,
                         __ATOMIC_RELAXED);
    }
    printf("ampecho: node %u echoing on port %u\n", (unsigned)KOS_AMP_SELF_NODE,
           (unsigned)port);

    while (true)
    {
        unsigned char msg[KOS_EP_MSG_MAX];
        struct kos_recv_info info;
        int32_t got;
        struct kos_reply_recv_opts opts;
        kos_reply_recv_opts_init(&opts, ep, 0, KOS_NEVER);
        got = kos_reply_recv(KOS_REPLY_NONE, msg, kos_call_lens_pack(0, sizeof(msg)), &opts);
        info = opts.info;
        if (got < 0)
        {
            continue;
        }
        uint32_t word = AMP_SEEN_WORD;
        if (info.reply_to == KOS_REPLY_NONE)
        {
            word = AMP_SENT_WORD;
        }
        if (view != NULL and share.size >= (KOS_AMP_SELF_NODE + 1u) * AMP_SHARE_LINE)
        {
            uint32_t* const seen = (uint32_t*)(view + KOS_AMP_SELF_NODE * AMP_SHARE_LINE + word);
            __atomic_store_n(seen, __atomic_load_n(seen, __ATOMIC_RELAXED) + 1u, __ATOMIC_RELEASE);
        }
        if (info.reply_to == KOS_REPLY_NONE)
        {
            continue; // a send and not a call: there is nothing to answer
        }
        if (got >= 2 and msg[0] == AMP_HOLD_MARK)
        {
            (void)ampecho_hold(view, msg[1]);
        }
        if (got >= 4 and msg[0] == AMP_WALL_MARK)
        {
            kos_realtime_t later = kos_realtime_now();
            later.ns += (int64_t)AMP_WALL_DAY_NS;
            msg[2] = (unsigned char)kos_realtime_set(later);
            msg[3] = (unsigned char)ampecho_hold(view, msg[1]);
        }
        if (msg[0] == AMP_STOP_MARK and got >= 1)
        {
            (void)kos_shutdown(0, KOS_SHUTDOWN_HALT);
        }
        if (got >= 1 and msg[0] == AMP_POOL_MARK)
        {
            if (ampecho_pool(info.reply_to, msg, (size_t)got))
            {
                continue;
            }
            msg[0] = 0;
        }
        // The caller's own bytes, unchanged: the far-call arms check the payload.
        (void)kos_reply(info.reply_to, msg, (size_t)got);
        if (got >= 2 and msg[0] == AMP_BUSY_MARK)
        {
            (void)ampecho_hold(view, msg[1]);
        }
    }
}
