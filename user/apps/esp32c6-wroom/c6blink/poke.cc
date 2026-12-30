// SPDX-License-Identifier: CECILL-C
// Copyright (c) 2026 Philippe Leduc
//
// c6blink's poker, a program of its own whose task holds no window: argv names the address it must
// not write and the place where main's task holds its window.

#include "c6blink.h"

#include <kickos/apps/peer_run.h>
#include <kickos/sys/errno.h>

int main(int argc, char** argv)
{
    if (argc < 3)
    {
        kos::print("[c6blink] ERROR: the poker got no address and place\n");
        return 1;
    }
    uintptr_t const out_sel = kickos::apps::hex_arg(argv[1]);
    uint32_t const place = static_cast<uint32_t>(kickos::apps::hex_arg(argv[2]));
    // The refusal contract: the call never reaches the chip for a place that holds no device
    // window in the calling task.
    c6blink::verdict("periph_enable non-holder", kos_periph_enable(place), -KOS_EBADF);

    char m[80];
    ksnprintf(m, sizeof(m), "[c6blink] poking UNGRANTED out-sel @ 0x%lx (expect MPU FAULT)\n",
              static_cast<unsigned long>(out_sel));
    kos::print(m);
    *reinterpret_cast<volatile uint32_t*>(out_sel) = c6blink::OUT_SEL_SIMPLE;

    kos::print("[c6blink] UNGRANTED ACCESS DID NOT FAULT (PMP not enforcing)\n");
    return 0;
}
