// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// See arm_regs_seam.h.

#include "arm_regs_seam.h"

#include "regs.h"

#include <unistd.h>

namespace kickos
{
    namespace testfix
    {
        FakeMpu g_mpu = {};

        namespace
        {
            kickos_arm_mpu_fixed_region const* g_fixed_rows = nullptr;
            size_t g_fixed_rows_n = 0;
            uint32_t g_type = 0;
            uint32_t g_sink = 0;
        }

        void mpu_reset(unsigned dregion, kickos_arm_mpu_fixed_region const* rows, size_t n)
        {
            g_mpu = FakeMpu{};
            g_mpu.dregion = dregion;
            g_type = static_cast<uint32_t>(dregion) << 8;
            for (FakeDescriptor& d : g_mpu.desc)
            {
                d.rasr = 0x0300002Bu;
            }
            g_fixed_rows = rows;
            g_fixed_rows_n = n;
        }

        void mpu_clear_trace()
        {
            for (FakeDescriptor& d : g_mpu.desc)
            {
                d.touches = 0;
            }
            g_mpu.ctrl_touches = 0;
            g_mpu.live_moves = 0;
            g_mpu.unknown = 0;
        }
    }

    namespace arm
    {
        volatile uint32_t& reg32(uintptr_t addr)
        {
            using namespace kickos::testfix;
            switch (addr)
            {
                case MPU_TYPE:
                {
                    return g_type;
                }
                case MPU_CTRL:
                {
                    g_mpu.ctrl_touches++;
                    return g_mpu.ctrl;
                }
                case MPU_RNR:
                {
                    return g_mpu.rnr;
                }
                case SCB_SHCSR:
                {
                    return g_mpu.shcsr;
                }
                case MPU_RBAR:
                case MPU_RASR:
                {
                    break;
                }
                default:
                {
                    g_mpu.unknown++;
                    return g_sink;
                }
            }
            if (g_mpu.rnr >= g_mpu.dregion)
            {
                g_mpu.unknown++;
                return g_sink;
            }
            FakeDescriptor& d = g_mpu.desc[g_mpu.rnr];
            d.touches++;
            g_mpu.in_force = false;
            g_mpu.dsb_since_write = false;
            if (addr == MPU_RASR)
            {
                return d.rasr;
            }
            if ((d.rasr & 1u) != 0u and (g_mpu.ctrl & MPU_CTRL_ENABLE) != 0u)
            {
                g_mpu.live_moves++;
            }
            return d.rbar;
        }

        void barrier_dsb(void)
        {
            kickos::testfix::g_mpu.dsb_since_write = true;
        }

        void barrier_isb(void)
        {
            kickos::testfix::g_mpu.in_force = kickos::testfix::g_mpu.dsb_since_write;
        }

        // The backend spins here on a part it refuses.
        void wait_for_interrupt(void)
        {
            _exit(kickos::testfix::SPIN_EXIT);
        }
    }
}

extern "C" size_t kickos_arm_mpu_fixed(struct kickos_arm_mpu_fixed_region const** out)
{
    *out = kickos::testfix::g_fixed_rows;
    return kickos::testfix::g_fixed_rows_n;
}
