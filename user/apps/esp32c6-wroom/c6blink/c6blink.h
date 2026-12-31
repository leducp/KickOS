// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// What c6blink's two programs share.

#ifndef KICKOS_USER_APPS_ESP32C6_WROOM_C6BLINK_C6BLINK_H
#define KICKOS_USER_APPS_ESP32C6_WROOM_C6BLINK_C6BLINK_H

#include <kickos/kos.h>
#include <kickos/libc/fmt.h>

#include <stdint.h>

namespace c6blink
{
    constexpr uint32_t OUT_SEL_SIMPLE = 128u; // bit n of GPIO_OUT drives the pad (TRM 7.4.1)

    inline void verdict(char const* what, int rc, int want)
    {
        char const* v = "FAIL";
        if (rc == want)
        {
            v = "PASS";
        }
        char m[80];
        ksnprintf(m, sizeof(m), "[c6blink] %s %s rc %d (want %d)\n", v, what, rc, want);
        kos::print(m);
    }
}

#endif
