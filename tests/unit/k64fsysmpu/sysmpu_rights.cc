// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// A thread's SYSMPU descriptor grants the core's user mode its region's rights and no other
// master anything: logical master 1 is the debugger (K64 RM 3.3.7.2, Table 3-20). The ENET's grants
// the ENET alone.

#include KICKOS_K64F_SYSMPU_RIGHTS_H

#include <gtest/gtest.h>

namespace
{
    constexpr uint32_t M0UM = 0x7u;

    TEST(K64fSysmpuRights, TheCoreUserModeGetsTheRegionsRights)
    {
        EXPECT_EQ(sysmpu_word2(ARCH_MPU_R) & M0UM, SYSMPU_WORD2_M0UM_R);
        EXPECT_EQ(sysmpu_word2(ARCH_MPU_R | ARCH_MPU_W) & M0UM,
                  SYSMPU_WORD2_M0UM_R | SYSMPU_WORD2_M0UM_W);
        EXPECT_EQ(sysmpu_word2(ARCH_MPU_R | ARCH_MPU_X) & M0UM,
                  SYSMPU_WORD2_M0UM_R | SYSMPU_WORD2_M0UM_X);
    }

    TEST(K64fSysmpuRights, NoOtherFieldIsEverGranted)
    {
        uint32_t const all =
            ARCH_MPU_R | ARCH_MPU_W | ARCH_MPU_X | ARCH_MPU_DEV | ARCH_MPU_NOCACHE;
        for (uint32_t attr = 0; attr <= all; attr++)
        {
            // RM 19.3.6: M2SM 16:15 and M3SM 22:21, 3 for "as user", whose fields are 0.
            EXPECT_EQ(sysmpu_word2(attr) & ~M0UM, 3u << 15 | 3u << 21) << "attr " << attr;
        }
    }

    TEST(K64fSysmpuRights, TheEnetsDescriptorGrantsMasterThreeReadAndWriteAlone)
    {
        // RM 19.3.6: M3PE 23, M3SM 22:21 (3: as in user mode), M3UM 20:18 (r, w, x).
        EXPECT_EQ(SYSMPU_WORD2_ENET_RW, 3u << 21 | 6u << 18);
    }
}
