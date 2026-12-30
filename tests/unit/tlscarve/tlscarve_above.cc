// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The carve of an arch whose thread_locals lie below the thread pointer, the x86-64 one: the libc
// state, the image's span, then what the arch keeps at the pointer. The image's offset is the
// negative of its span on 16 bytes.

#include <gtest/gtest.h>

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <kickos/config/system.h>
#include <kickos/image.h>
#include <kickos/instance.h>
#include <kickos/tls.h>

#include "kseam_test.h"
#include "tlscarve_config.h"

static_assert(TLSCARVE_ABOVE == 32u and TLSCARVE_TCB == 0u, "the x86-64 layout");

namespace
{
    using kickos::kernel;
    using kickos::Thread;
    using kickos::ThreadPool;

    constexpr unsigned char STACK_FILL = 0xAA;
    constexpr size_t STACK = 512u;
    constexpr size_t SPAN = 20u;
    constexpr size_t SPAN_ROUNDED = 32u;

    alignas(16) unsigned char const g_template[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    alignas(16) unsigned char g_stack[STACK];
    kos_image_header g_header;

    void seat_image(size_t span, size_t initialised)
    {
        g_header.reent_carve = TLSCARVE_REENT_CARVE;
        g_header.tls_template = reinterpret_cast<uintptr_t>(g_template);
        g_header.tls_init = initialised;
        g_header.tls_total = span;
        g_header.tls_offset = 0u - ((span + 15u) & ~static_cast<uintptr_t>(15u));
        memset(g_stack, STACK_FILL, sizeof(g_stack));
    }

    uintptr_t carve()
    {
        Thread* const t = &kernel().threads.slots()[ThreadPool::ROOT_INDEX + 1];
        t->base_prio = KICKOS_PRIO_MIN;
        EXPECT_EQ(kickos::tls_carve(t, g_stack, sizeof(g_stack)), g_stack);
        return kickos::tls_thread_pointer(
            0, reinterpret_cast<uintptr_t>(g_stack) + TLSCARVE_REENT_CARVE);
    }
}

namespace kickos
{
    kos_image_header const& image_record(size_t)
    {
        return g_header;
    }
}

TEST(TlsCarveAbove, the_span_ends_at_the_thread_pointer)
{
    seat_image(SPAN, sizeof(g_template));
    uintptr_t const tp = carve();
    size_t const at = tp - reinterpret_cast<uintptr_t>(g_stack);
    ASSERT_EQ(at, TLSCARVE_REENT_CARVE + SPAN_ROUNDED);
    EXPECT_EQ(kickos::tls_pool_carve_size(0), at + TLSCARVE_ABOVE);
    EXPECT_EQ(memcmp(g_stack + TLSCARVE_REENT_CARVE, g_template, sizeof(g_template)), 0);
    for (size_t i = sizeof(g_template); i < SPAN; i++)
    {
        EXPECT_EQ(g_stack[TLSCARVE_REENT_CARVE + i], 0u) << "span byte " << i;
    }
    EXPECT_EQ(g_stack[TLSCARVE_REENT_CARVE - 1u], STACK_FILL) << "the libc state";
    EXPECT_EQ(g_stack[at + TLSCARVE_ABOVE], STACK_FILL) << "the thread's own stack";
}

TEST(TlsCarveAbove, an_image_without_a_thread_local_still_gets_the_words_above)
{
    seat_image(0, 0);
    uintptr_t const tp = carve();
    size_t const at = tp - reinterpret_cast<uintptr_t>(g_stack);
    ASSERT_EQ(at, TLSCARVE_REENT_CARVE);
    EXPECT_EQ(kickos::tls_block_size(0), TLSCARVE_ABOVE);
}
