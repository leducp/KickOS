// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// k64drv's slot reader, a program of its own whose task holds no window.

#include <kickos/chip_mmap.h>
#include <kickos/kos.h>
#include <kickos/libc/fmt.h>

#include <stdint.h>

int main(int, char**)
{
    constexpr uintptr_t CNR = kickos::mk64f::mmap::LPTMR0_BASE + 0x0Cu; // K64 RM 42.3
    volatile uint32_t& cnr = *reinterpret_cast<volatile uint32_t*>(CNR);
    // RM 42.4.5: a write latches the counter into the register the next read returns.
    cnr = 0u;
    uint32_t const count = cnr;
    char s[96];
    ksnprintf(s, sizeof(s), "[k64drv] a task holding no window read CNR=%u through the open slot\n",
              static_cast<unsigned>(count));
    kos::print(s);
    return 0;
}
