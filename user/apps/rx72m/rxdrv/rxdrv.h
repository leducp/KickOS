// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What rxdrv's two programs share.

#ifndef KICKOS_USER_APPS_RX72M_RXDRV_RXDRV_H
#define KICKOS_USER_APPS_RX72M_RXDRV_RXDRV_H

#include <kickos/kos.h>
#include <kickos/libc/fmt.h>

#include <stdint.h>

namespace rxdrv
{
    constexpr uint32_t PFS_PSEL_HIZ = 0x00u; // general I/O

    inline void verdict(char const* what, int rc, int want)
    {
        char const* v = "FAIL";
        if (rc == want)
        {
            v = "PASS";
        }
        char m[80];
        ksnprintf(m, sizeof(m), "[rxdrv] %s %s rc %d (want %d)\n", v, what, rc, want);
        kos::print(m);
    }
}

#endif
