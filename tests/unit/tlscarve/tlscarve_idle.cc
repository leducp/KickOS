// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// thread_create's carve where the thread pointer is no register, a thread_local is declared and
// two kernel cores run: every core's idle takes its stack uncarved, a pool thread is carved.

#include <gtest/gtest.h>

#include <stddef.h>
#include <stdint.h>

#include <kickos/config/system.h>
#include <kickos/instance.h>
#include <kickos/tls.h>

#include "kseam_test.h"
#include "tlscarve_config.h"

asm(".pushsection .data.kickos_tlscarve,\"aw\",@progbits\n"
    ".balign 16\n"
    ".globl __kickos_tdata_start\n"
    "__kickos_tdata_start:\n"
    ".byte 0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88\n"
    ".globl __kickos_tdata_end\n"
    ".globl __kickos_tbss_start\n"
    "__kickos_tdata_end:\n"
    "__kickos_tbss_start:\n"
    ".zero 8\n"
    ".globl __kickos_tbss_end\n"
    "__kickos_tbss_end:\n"
    ".popsection\n");

static_assert(TLSCARVE_REGISTER == 0, "a register arch carves idle");
static_assert(KICKOS_KERNEL_CORES > 1, "a peer core's idle is a TCB under test");

namespace
{
    using kickos::kernel;
    using kickos::Thread;
    using kickos::ThreadPool;

    constexpr size_t IDLE_BYTES = 896;

    alignas(KICKOS_STACK_ALIGN) unsigned char g_stack[TLSCARVE_STACK];

    Thread const* pool_thread(int slot)
    {
        Thread* const t = &kernel().threads.slots()[slot];
        t->base_prio = KICKOS_PRIO_MIN;
        return t;
    }

    void expect_uncarved(Thread const* t)
    {
        EXPECT_EQ(kickos::tls_carve(t, g_stack, IDLE_BYTES), nullptr);
    }
}

TEST(TlsCarveIdle, the_carve_is_non_empty_here)
{
    ASSERT_NE(kickos::tls_block_size(0), 0u);
}

TEST(TlsCarveIdle, the_boot_core_idle_takes_its_stack_uncarved)
{
    expect_uncarved(&kernel().idle_tcb);
}

TEST(TlsCarveIdle, every_peer_core_idle_takes_its_stack_uncarved)
{
    for (Thread const& peer : kernel().idle_tcb_peer)
    {
        expect_uncarved(&peer);
    }
}

TEST(TlsCarveIdle, a_pool_thread_is_carved_at_its_stack_s_base)
{
    EXPECT_EQ(kickos::tls_carve(pool_thread(ThreadPool::ROOT_INDEX), g_stack, sizeof(g_stack)),
              g_stack);
}
