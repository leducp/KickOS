// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// rxdrv's poker, a program of its own whose task holds no window: argv names the place where main's
// task holds its window.

#include "rxdrv.h"

#include <kickos/apps/peer_run.h>
#include <kickos/chip_limits.h>
#include <kickos/chip_mmap.h>
#include <kickos/sys/errno.h>

namespace
{
    // PB1PFS (UM sec.23.2): PFS block at MPC + 0x40, one byte per pin, eight per port, which is
    // how the chip file numbers a pin.
    constexpr uintptr_t PB1PFS = kickos::rx::mmap::MPC + 0x40u + KICKOS_PIN_PB1;
}

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        kos::print("[rxdrv] ERROR: the poker got no place\n");
        return 1;
    }
    uint32_t const place = static_cast<uint32_t>(kickos::apps::hex_arg(argv[1]));
    // The refusal contract: the call never reaches the chip for a place that holds no device
    // window in the calling task.
    rxdrv::verdict("periph_enable non-holder", kos_periph_enable(place), -KOS_EBADF);

    // A plain store, so the report names the escalating write: an RMW would fault on its read.
    kos::print("[rxdrv] poking UNGRANTED MPC PB1PFS @ 0x0008C199 (expect MPU FAULT)\n");
    *reinterpret_cast<volatile uint8_t*>(PB1PFS) = rxdrv::PFS_PSEL_HIZ;

    kos::print("[rxdrv] UNGRANTED ACCESS DID NOT FAULT (MPU not enforcing)\n");
    return 0;
}
