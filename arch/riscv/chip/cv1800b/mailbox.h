// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// The mailbox of the CV1800B as the doorbell of its two C906: eight channels of one bit, each an
// interrupt of every core that enabled it. Offsets: Sophgo's SDK header
// freertos/cvitek/common/include/riscv64/cvi_mailbox.h; no manual describes the block. Its cores are
// numbered from 1, the main C906 first. What follows is measured on the part.

#ifndef KICKOS_ARCH_RISCV_CHIP_CV1800B_MAILBOX_H
#define KICKOS_ARCH_RISCV_CHIP_CV1800B_MAILBOX_H

#include <kickos/io/mmio.h>

#include <stdint.h>

#include "boot_layout.ld.h"

namespace kickos::cv1800b::mailbox
{
    constexpr uintptr_t RING = KICKOS_CV1800B_MAILBOX_RING;

    constexpr uintptr_t enable(uint32_t core)
    {
        return 0x04u + 0x04u * core;
    }
    constexpr uintptr_t clear(uint32_t core)
    {
        return 0x20u + 0x10u * core;
    }
    constexpr uintptr_t state(uint32_t core)
    {
        return 0x28u + 0x10u * core;
    }

    // Channel n rings core n. Channel 2 rings the main core too: the second one's boot was refused before
    // its kernel ran (rv64_start.inc).
    constexpr uint32_t bell(uint32_t core)
    {
        return 1u << core;
    }
    constexpr uint32_t REFUSED = 1u << KICKOS_CV1800B_MAILBOX_REFUSED;

    constexpr uint32_t channels(uint32_t core)
    {
        if (core == 0u)
        {
            return bell(0u) | REFUSED;
        }
        return bell(core);
    }

    // The channels that rang `core`, cleared. THE STATE IS READ BACK: the clear reaches the interrupt
    // controller late, and a claim completed ahead of it takes one ring twice. `at` is the mailbox.
    inline uint32_t take(uintptr_t at, uint32_t core)
    {
        uint32_t const rung = r32(at + state(core));
        r32(at + clear(core)) = rung;
        uint32_t const left = r32(at + state(core));
        (void)left;
        return rung;
    }

    // What an earlier image left ringing is dropped before the channels of `core` are opened.
    inline void open(uintptr_t at, uint32_t core)
    {
        r32(at + enable(core)) = 0u;
        r32(at + clear(core)) = 0xFFu;
        uint32_t const left = r32(at + state(core));
        (void)left;
        r32(at + enable(core)) = channels(core);
        uint32_t const opened = r32(at + enable(core));
        (void)opened;
    }
}

#endif
