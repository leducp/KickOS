// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc

#include <kickos/config/system.h>
#include <kickos/reent.h>
#include <kickos/sys/image.h>

#include "kseam_test.h"

#include <stdint.h>

#if not KICKOS_LIBC_REENT or KICKOS_REENT_CARVE != 160 or KICKOS_REENT_CARVE_MAX != 160
#error "this gate's posture is a 160-byte libc state carve, the build's largest"
#endif

namespace
{
    constexpr size_t CELL = KICKOS_REENT_CELL_WORDS * sizeof(void*);
    unsigned char g_shared[KICKOS_REENT_CARVE];

    kos_image_header header_with_seam()
    {
        kos_image_header h{};
        h.reent_template = reinterpret_cast<uintptr_t>(g_shared);
        h.reent_width = KICKOS_REENT_CARVE - CELL;
        h.reent_carve = KICKOS_REENT_CARVE;
        return h;
    }
}

namespace kickos
{
    kos_image_header const& image_record(size_t)
    {
        static kos_image_header const h = header_with_seam();
        return h;
    }
}

namespace
{
    constexpr uintptr_t UNWRITTEN = 0xA5A5A5A5u;

    TEST(ReentCell, the_cell_ends_the_carve_with_zeroed_words_then_the_state_then_the_id)
    {
        alignas(16) uintptr_t block[KICKOS_REENT_CARVE / sizeof(uintptr_t) + 1];
        for (uintptr_t& w : block)
        {
            w = UNWRITTEN;
        }
        unsigned char state[8];
        uint32_t const id = 0x12345u;
        kickos::reent_cell_seat(block, state, id, KICKOS_REENT_CARVE);
        size_t const cell = (KICKOS_REENT_CARVE - CELL) / sizeof(uintptr_t);
        size_t const seat = cell + KICKOS_REENT_CELL_WORDS - 2;
        for (size_t i = cell; i < seat; i++)
        {
            EXPECT_EQ(block[i], 0u) << "the runtime's word " << i - cell << " left unzeroed";
        }
        EXPECT_EQ(block[seat], reinterpret_cast<uintptr_t>(state));
        EXPECT_EQ(block[seat + 1], id);
        for (size_t i = 0; i < sizeof(block) / sizeof(block[0]); i++)
        {
            if (i >= cell and i <= seat + 1)
            {
                continue;
            }
            EXPECT_EQ(block[i], UNWRITTEN) << "word " << i << " is outside the cell";
        }
    }
}
